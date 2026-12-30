"""Command-driven oslocks experiments, run under the TUI's project lock."""
import os
import re
import select
import signal
import shutil
import sys
import tempfile
from contextlib import contextmanager
import subprocess as sp
import time
from pathlib import Path

HELP = """  compare 4 200000    无锁 / 自旋锁对照
  none 4 200000       无锁递增
  spin 4 200000       自旋锁递增
  mutex 4             持锁睡眠 1 s
  线程 2–16    每线程递增 1–5000000    h 帮助    q 返回"""


def events(fd, refresh=None):
    deadline = time.monotonic() + 40
    while time.monotonic() < deadline:
        try:
            record = os.read(fd, 65536)
        except BlockingIOError:
            if refresh:
                refresh()
            time.sleep(.03)
            continue
        header, _, body = record.partition(b';')
        if body.startswith(b'oslocks '):
            # /dev/kmsg escapes non-ASCII bytes, including the Chinese lock messages.
            msg = re.sub(rb'\\x([0-9a-fA-F]{2})', lambda m: bytes.fromhex(m[1].decode()),
                         body.splitlines()[0][8:])
            yield int(header.split(b',')[2]) / 1e6, msg.decode('utf8', 'replace')
    raise RuntimeError('未收到本轮结束记录')


@contextmanager
def wake_trace():
    # Use a private instance so existing system tracing remains untouched.
    instance = None
    trace = None
    try:
        try:
            instance = Path(tempfile.mkdtemp(prefix='oslocks-', dir='/sys/kernel/tracing/instances'))
            event = instance/'events/sched/sched_wakeup'
            (event/'filter').write_text('comm ~ "oslock*"')
            (event/'enable').write_text('1')
            trace = instance/'trace'
        except OSError:
            print('  sched_wakeup 不可用，仅显示睡眠采样与锁事件')
        yield trace
    finally:
        if instance:
            instance.rmdir()


def sleepers(waiting):
    output = sp.check_output(['ps','-e','-o','pid=,comm=,stat='], text=True)
    result = {}
    for line in output.splitlines():
        match = re.fullmatch(r'\s*(\d+)\s+oslock(\d+)\s+([DS])\S*\s*', line)
        if match and match[2] in waiting:
            result[match[2]] = (match[1], match[3])
    return result


def monitor():
    print('  等待终端 A 启动 mutex    回车停止观察', flush=True)
    active = False
    last = None
    mode = Path('/sys/module/oslocks/parameters/mode')
    while True:
        if select.select([sys.stdin], [], [], .15)[0]:
            sys.stdin.readline()
            return
        try:
            running = mode.read_text().strip() == '2'
        except FileNotFoundError:
            running = False
        if not running:
            if active:
                return
            continue
        table = sp.check_output(['ps','-e','-o','pid=,comm=,stat=,wchan:32='], text=True)
        rows = []
        for line in table.splitlines():
            match = re.fullmatch(r'\s*(\d+)\s+oslock(\d+)\s+(\S+)\s+(\S+)\s*', line)
            if match:
                pid, tid, state, channel = match.groups()
                rows.append(f'  T{tid:<3}  {pid:>7}    {state:<5}  {channel}')
        if rows and rows != last:
            active = True
            last = rows
            print('\033[2J\033[H  mutex    ps    每 150 ms 采样    回车停止观察\n')
            print('  线程      PID     STAT   WCHAN')
            print('\n'.join(rows), flush=True)
            print('\n  D 不可中断睡眠    S 可中断睡眠    R 运行或就绪',flush=True)


def kernel_log(messages):
    # Match only this invocation, without clearing the global kernel log.
    output = sp.check_output(['dmesg','--color=never','--notime'],text=True,errors='replace')
    records = [line[8:] for line in output.splitlines() if line.startswith('oslocks ')]
    if records[-len(messages):] != messages:
        raise RuntimeError('dmesg 与本轮内核事件不一致')
    return records[-len(messages):]


class MutexScreen:
    """Combine task samples and kernel messages in one terminal frame."""
    def __init__(self, n):
        self.n = n
        self.lines = []
        self.previous = []
        self.next_sample = 0
        self.tty = sys.stdout.isatty() and os.getenv('TERM') != 'dumb'

    def draw(self, owner, waiting, finished, final=False):
        now = time.monotonic()
        if not final and now < self.next_sample:
            return
        self.next_sample = now + .15
        output = sp.check_output(['ps','-e','-o','pid=,comm=,stat='],text=True)
        states = {tid:(pid,state) for pid,tid,state in
                  re.findall(r'^\s*(\d+)\s+oslock(\d+)\s+(\S)',output,re.M)}
        top = ['  互斥锁    持锁睡眠 1 秒', '', '  线程    进程号    状态    当前操作']
        for i in range(self.n):
            tid = str(i)
            pid, state = states.get(tid,('—','—'))
            if tid in finished:
                role = '已完成'
            elif tid == owner:
                role = '持锁睡眠' if state in ('D','S') else '持有互斥锁'
            elif tid in waiting:
                role = '等待互斥锁' if state in ('D','S') else '尝试获取锁'
            else:
                role = '—'
            top.append(f'  T{i:<3}  {pid:>8}      {state}     {role}')
        top += ['', '  时间       线程    内核日志']
        room = max(1,shutil.get_terminal_size().lines-len(top)-2)
        frame = top + self.lines[-room:]
        if frame == self.previous:
            return
        if self.tty:
            changes = [f'\033[{i+1};1H\033[2K{line}' for i,line in enumerate(frame)
                       if i >= len(self.previous) or self.previous[i] != line]
            print(''.join(changes)+f'\033[{len(frame)+1};1H\033[J',end='',flush=True)
        elif final:
            print('\n'.join(top+self.lines),flush=True)
        self.previous = frame


def observe(fd, mode, n, loops, trace=None, screen=None):
    owner = start = None
    waiting, finished = set(), set()
    messages = []
    sleeping = {}
    completed = 0
    def refresh():
        screen.draw(owner,waiting,finished)

    def log_event(text):
        line = f'  {stamp-start:5.2f} 秒   T{tid}      {text}'
        if screen:
            screen.lines.append(line)
        else:
            print(line,flush=True)

    for stamp, msg in events(fd,refresh if screen else None):
        messages.append(msg)
        final = re.fullmatch(fr'mode={mode} final=(\d+) expected=(\d+)', msg)
        if final:
            actual, expected = map(int, final.groups())
            records = kernel_log(messages)
            snapshots = {int(t):int(c) for t,c in re.findall(r'(\d+) done snapshot=(\d+)', '\n'.join(records))}
            if finished != set(map(str,range(n))) or owner is not None or expected != n*loops:
                raise RuntimeError('线程记录不完整')
            if mode == 2:
                if waiting or completed != n:
                    raise RuntimeError('临界区记录不完整')
                if screen:
                    screen.draw(owner,waiting,finished,final=True)
                else:
                    print(f'  最终计数 {actual}/{expected}')
            if mode and actual != expected:
                raise RuntimeError('加锁计数与预期不符')
            return snapshots, actual
        tid, _, event = msg.partition(' ')
        if event.startswith('done snapshot='):
            finished.add(tid)

        elif event.startswith('尝试获取锁'):
            waiting.add(tid)
            if start is None:
                start = stamp
            log_event(event)
        elif event.startswith('已获取锁'):
            if owner is not None:
                raise RuntimeError(f'临界区重叠：T{owner} 尚未释放，T{tid} 已进入')
            if tid not in waiting:
                raise RuntimeError('缺少尝试获取锁事件')
            waiting.remove(tid)
            if start is None:
                start = stamp
            owner = tid
            status = ''
            if tid in sleeping:
                pid, _ = sleeping[tid]
                if trace and re.search(fr'sched_wakeup:\s+comm=oslock{tid} pid={pid}\b', trace.read_text()):
                    status = '唤醒后'
            log_event(status+event)
        elif event.startswith('即将释放锁'):
            if owner != tid:
                raise RuntimeError('释放事件不匹配')
            completed += 1
            if event.split()[-1] != f'count={completed}':
                raise RuntimeError('临界区计数异常')
            log_event(event.replace('count=', '共享计数 '))
            owner = None
        if owner is not None and len(waiting) == n-1 and not completed:
            time.sleep(.12)
            if trace:
                trace.write_text('\n')
            sleeping = sleepers(waiting)
            if screen:
                refresh()


def run(mode, n, loops, screen=None):
    if Path('/sys/module/oslocks').exists():
        raise RuntimeError('oslocks 正在使用')
    fd = os.open('/dev/kmsg', os.O_RDONLY | os.O_NONBLOCK)
    try:
        os.lseek(fd, 0, os.SEEK_END)
        sp.run(['insmod','./oslocks.ko',f'mode={mode}',f'threads={n}',f'loops={loops}'],check=True)
        try:
            if mode == 2:
                with wake_trace() as trace:
                    return observe(fd, mode, n, loops, trace, screen)
            return observe(fd, mode, n, loops)
        finally:
            sp.run(['rmmod','oslocks'],check=True)
    finally:
        os.close(fd)


def command(args):
    name = args[0]
    if name not in ('none','spin','compare','mutex') or len(args) > (2 if name=='mutex' else 3):
        print(HELP)
        return
    n = int(args[1]) if len(args)>1 else 4
    loops = int(args[2]) if len(args)>2 else 200000
    if not 2 <= n <= 16 or not 1 <= loops <= 5000000:
        raise ValueError
    if name == 'mutex':
        print(f'  长临界区    {n} 线程    mutex_lock → msleep(1000) → count++ → unlock\n')
        run(2,n,1)
        return
    modes = {'none':[0], 'spin':[1], 'compare':[0,1]}[name]
    title = '无锁' if name == 'none' else '自旋锁'
    print(f'  {title}    {n} 个线程各加 {loops} 次    初始值 0\n',flush=True)
    results = [run(m,n,loops) for m in modes]
    print('  线程结束时的共享计数\n')
    print('  线程    '+''.join('        无锁' if m==0 else '      自旋锁' for m in modes))
    for tid in range(n):
        print(f'  T{tid:<6} '+''.join(f'{snapshots[tid]:>12}' for snapshots,_ in results))
    print('\n  预期值  '+''.join(f'{n*loops:>12}' for _ in results))
    print('  最终值  '+''.join(f'{value:>12}' for _,value in results)+'\n')


def interrupted(*_):
    raise KeyboardInterrupt


if __name__ == '__main__':
    signal.signal(signal.SIGHUP, interrupted)
    signal.signal(signal.SIGTERM, interrupted)
    if sys.argv[1:] == ['watch']:
        monitor()
        sys.exit(0)
    if sys.argv[1:] in (['short'], ['long']):
        try:
            if sys.argv[1] == 'long':
                run(2,4,1,MutexScreen(4))
            else:
                command(['compare'])
        except (OSError, RuntimeError, sp.SubprocessError) as exc:
            sys.exit(str(exc))
        sys.exit(0)
    print(HELP)
    try:
        while True:
            args = input('\n  lock > ').split()
            if not args:
                continue
            if args[0] in ('q','exit','quit'):
                break
            try:
                command(args)
            except ValueError:
                print('  线程 2–16    每线程递增 1–5000000')
            except (OSError,RuntimeError,sp.SubprocessError) as exc:
                print(' ',exc)
    except (EOFError,KeyboardInterrupt):
        print()
