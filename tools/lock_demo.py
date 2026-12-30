"""Command-driven oslocks experiments, run under the TUI's project lock."""
import os
import re
import select
import signal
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


def events(fd):
    deadline = time.monotonic() + 40
    while time.monotonic() < deadline:
        try:
            record = os.read(fd, 65536)
        except BlockingIOError:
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


def observe(fd, mode, n, loops, trace=None):
    owner = start = None
    waiting, finished = set(), set()
    messages = []
    sleeping = {}
    transitions = completed = 0
    for stamp, msg in events(fd):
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
                print(f'\n  计数 {actual}/{expected}    日志区间重叠 0 次    睡眠后唤醒并获锁 {transitions if trace else "—"}/{n-1}')
            else:
                name = '无锁  ' if mode == 0 else '自旋锁'
                print(f'  {name}    {expected:>9}    {actual:>9}    {expected-actual:>9}')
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
            print(f'  {stamp-start:5.2f} s    T{tid}    {event}',flush=True)
        elif event.startswith('已获取锁'):
            if owner is not None:
                raise RuntimeError(f'临界区重叠：T{owner} 尚未释放，T{tid} 已进入')
            if tid not in waiting:
                raise RuntimeError('缺少尝试获取锁事件')
            waiting.remove(tid)
            if start is None:
                start = stamp
            owner = tid
            entered = stamp
            status = ''
            if tid in sleeping:
                pid, state = sleeping[tid]
                status = f'睡眠({state}) → '
                if trace and re.search(fr'sched_wakeup:\s+comm=oslock{tid} pid={pid}\b', trace.read_text()):
                    transitions += 1
                    status = f'睡眠({state}) → 唤醒 → '
            print(f'  {stamp-start:5.2f} s    T{tid}    {status}{event}',flush=True)
        elif event.startswith('即将释放锁'):
            if owner != tid:
                raise RuntimeError('释放事件不匹配')
            completed += 1
            if event.split()[-1] != f'count={completed}':
                raise RuntimeError('临界区计数异常')
            print(f'  {stamp-start:5.2f} s    T{tid}    {event}    持锁 {stamp-entered:.2f} s',flush=True)
            owner = None
        if owner is not None and len(waiting) == n-1 and not completed:
            time.sleep(.12)
            if trace:
                trace.write_text('\n')
            sleeping = sleepers(waiting)
            names = ' '.join('T'+tid for tid in sorted(sleeping)) or '未采到'
            print(f'             T{owner} 持锁    等锁睡眠  {names}',flush=True)


def run(mode, n, loops):
    if Path('/sys/module/oslocks').exists():
        raise RuntimeError('oslocks 正在使用')
    fd = os.open('/dev/kmsg', os.O_RDONLY | os.O_NONBLOCK)
    try:
        os.lseek(fd, 0, os.SEEK_END)
        sp.run(['insmod','./oslocks.ko',f'mode={mode}',f'threads={n}',f'loops={loops}'],check=True)
        try:
            if mode == 2:
                with wake_trace() as trace:
                    return observe(fd, mode, n, loops, trace)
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
    print(f'  短临界区    count++    {n} 线程 × {loops} 次    初值 0\n')
    print('  模式           预期         实测         丢失')
    by_mode = {}
    for mode in {'none':[0], 'spin':[1], 'compare':[0,1]}[name]:
        snapshots, actual = run(mode,n,loops)
        if mode == 0:
            lost = n*loops - actual
        by_mode[mode] = snapshots
    print('\n  dmesg · 各线程结束时的共享计数快照')
    print('  线程     '+ '       '.join('无锁' if m == 0 else '自旋锁' for m in by_mode))
    for tid in range(n):
        print(f'  T{tid:<3}'+''.join(f'{values[tid]:>12}' for values in by_mode.values()))
    if name == 'compare':
        print(f'\n  无锁丢失 {lost} 次    自旋锁计数与预期一致' if lost else
              '\n  本轮两组计数均符合预期，未观察到丢失更新')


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
            command(['compare' if sys.argv[1] == 'short' else 'mutex'])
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
