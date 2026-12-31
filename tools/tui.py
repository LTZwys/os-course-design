"""One experiment per terminal screen. Parse only the selected run's evidence."""
import argparse
import csv
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import select
from contextlib import contextmanager
import unicodedata
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# key, title, shared run, evidence path
VIEWS = {
    '1': ('内存使用信息统计', '1', 'task1.log'),
    '2': ('进程调度', '2', 'scheduler/median.csv'),
    '3': ('管道通信', '3', 'task3.log'),
    '4': ('临界区管理', '4', 'task4.log'),
    '5': ('简易文件系统', '5', 'task5.log'),
    '6': ('新增Linux驱动程序', '6', 'task6.log'),
    'w': ('管道通知阈值对读进程唤醒次数的影响', 'extensions', 'extensions.log'),
    '7': ('优先级反转与优先级继承', 'pi', 'summary.csv'),
    '8': ('多级锁依赖感知调度', 'chain', 'samples.csv'),
}
TASKS = '12345678'
POLICY = {'default': '默认调度', 'fixed': '固定时间片', 'adaptive': '自适应时间片'}


def width(s):
    return sum(2 if unicodedata.east_asian_width(c) in 'WF' else 1 for c in s)


def table(rows):
    cols = [max(width(str(v)) for v in col) for col in zip(*rows)]
    lines = []
    for row in rows:
        cells = []
        for i, (n, val) in enumerate(zip(cols, row)):
            val = str(val)
            pad = ' ' * (n - width(val))
            cells.append(val + pad if not i or rows[0][i] == '说明' else pad + val)
        lines.append('    '.join(cells))
    return '\n'.join(lines)


def memory_rows(text):
    rows = [('项目', '读数', '说明')]
    for name, unit, note in [
        ('MemTotal', 'kB', '物理内存总量'),
        ('MemFree', 'kB', '完全空闲的内存'),
        ('MemAvailable', 'kB', '可用内存(内核估算)'),
        ('pgfault', '次', '缺页异常总次数(次缺页+主缺页)'),
    ]:
        sample = re.search(rf'^\s*{name}:?\s+(\d+)(?:\s|$)', text, re.M)
        if not sample:
            raise ValueError(f'缺少记录 {name}')
        rows.append((name, f'{sample[1]} {unit}', note))
    return rows


def pages(key, path):
    text = path.read_text(encoding='utf8')
    def find(pattern, n=None):
        matches = re.findall(pattern, text, re.M)
        if not matches or (n is not None and len(matches) != n):
            raise ValueError('缺少记录或条数异常')
        return matches

    def one(pattern):
        return find(pattern, 1)[0]

    def require(token):
        if token not in text:
            raise ValueError('缺少记录 ' + token)

    def data():
        return list(csv.DictReader(text.splitlines()))

    if key == '1':
        baseline = re.search(r'内存统计 \[baseline\](.*?)(?=内存统计 \[|\Z)', text, re.S)
        if not baseline:
            raise ValueError('缺少内存基线记录')
        yield '系统内存与缺页统计 · 实验前', memory_rows(baseline[1])
        size, page_bytes = one(r'memtest 启动: 申请 (\d+) MB .*页大小 (\d+) B')
        header = one(r'^tag,timestamp,.*$')
        system = list(csv.DictReader([header, *find(r'^[0-4]-[^,\n]+,.*$',5)]))
        points = find(r'^>>> \[([0-4]-[^\]]+)\] (.*)$',5)
        rows = [('阶段','MemFree','MemAvailable','VmSize','VmRSS','新增次缺页')]
        names = ('申请前','申请未访问','逐页写入后','逐页读取后','释放后')
        prev = None
        for i, ((tag, line), rec) in enumerate(zip(points,system)):
            if rec['tag'] != tag or not tag.startswith(f'{i}-'):
                raise ValueError('系统与进程的采样阶段不匹配')
            fields = dict(re.findall(r'(VmSize|VmRSS|minflt)=(\d+)',line))
            faults = int(fields['minflt'])
            if prev is not None and faults < prev:
                raise ValueError('进程累计次缺页计数回退')
            vm = f"{int(fields['VmSize'])/1024:.2f}" if 'VmSize' in fields else '—'
            rows.append((names[i], f"{int(rec['MemFree_kB'])/1024:.2f}",
                         f"{int(rec['MemAvailable_kB'])/1024:.2f}",vm,
                         f"{int(fields['VmRSS'])/1024:.2f}",'—' if prev is None else faults-prev))
            prev = faults
        yield f'申请 {size} MiB    页大小 {int(page_bytes)/1024:g} KiB    内存单位 MiB', rows
    elif key == '2':
        cpu = {r['mode']: r for r in data() if r['scene']=='cpu'}
        with (path.parent/'summary.csv').open(encoding='utf8') as f:
            mixed = [r for r in csv.DictReader(f) if r['scene']=='mixed']
        rounds = len({r['round'] for r in mixed})
        rows = [('调度策略','完成时间（秒）','上下文切换次数')]
        for mode, name in POLICY.items():
            rows.append((name, cpu[mode]['wall_s'], cpu[mode]['switches']))
        label = f'（{rounds} 轮中位数）' if rounds > 1 else ''
        yield '8 个计算进程完成相同工作量，使用 2 个虚拟 CPU'+label, rows

        rows = [('调度策略','计划次数','实际执行','跳过次数','平均唤醒延迟（毫秒）')]
        for mode, name in POLICY.items():
            delays = []
            planned = 0
            runs = [r for r in mixed if r['mode']==mode]
            if not rounds or len(runs)!=rounds:
                raise ValueError('周期任务记录不完整')
            for rec in runs:
                raw = path.parent/f"mixed-{rec['round']}-{mode}.json"
                sample = json.loads(raw.read_text(encoding='utf8'))
                values = sample['delay_ns']
                total = sample.get('planned_releases')
                if total is None:
                    # Older logs record the skip percentage, rounded to two decimals.
                    # Two workers each have 100 releases/s for 1–300 whole seconds.
                    total, = [n for n in range(200,60001,200)
                              if round(100*(1-len(values)/n),2)==float(rec['missed_pct'])]
                if not 0 < len(values) <= total:
                    raise ValueError('周期任务执行次数异常')
                planned += total
                delays.extend(values)
            rows.append((name,planned,len(delays),planned-len(delays),
                         f'{statistics.mean(delays)/1e6:.3f}'))
        label = f'（{rounds} 轮合计）' if rounds > 1 else ''
        yield '6 个计算进程，2 个周期进程（周期 10 毫秒）'+label, rows

        log = path.parent/'mixed-1-adaptive.log'
        if log.exists():
            counts = re.findall(r'(\d+)ms=(\d+)',log.read_text())
            total = sum(int(n) for _,n in counts)
            if not total:
                raise ValueError('缺少时间片分配记录')
            yield '混合负载下的自适应时间片分配（第 1 轮）', [
                ('时间片长度','分配次数','分配占比'),
                *((ms+' 毫秒',n,f'{int(n)/total:.1%}') for ms,n in counts)]
    elif key == '3':
        readers = find(r'^(reader|writer) blocked (\S+) (.+)$', 2)
        sizes = find(r'PASS \w+ first, wraparound (\d+) bytes', 2)
        yield f'缓冲区 64 KiB  ·  每组比对 {sizes[0]} B', [
            ('先启动', '状态', '等待位置'), *readers]
        rows = [('通道', 'RTT (μs)', '吞吐 (MiB/s)')]
        for kind in ('pipe', 'kpipe'):
            iters, delay = one(fr'type=rtt transport={kind} iters=(\d+).*rtt_us=([\d.]+)')
            size, rate = one(fr'type=throughput transport={kind} .*bytes=(\d+).*mbps=([\d.]+)')
            rows.append((kind, delay, rate))
        yield f'1 B 往返 × {iters}  ·  批量 {int(size)//1048576} MiB', rows
    elif key == '4':
        rows = [('模式', '预期', '实测', '丢失更新')]
        for i, mode in enumerate(('无锁', '自旋锁')):
            actual, target = one(fr'mode={i} final=(\d+) expected=(\d+)')
            rows.append((mode, target, actual, int(target)-int(actual)))
        yield '4 线程 × 200000 次递增', rows
        chunks = text.split('mode=0 final=')
        snaps = [dict(re.findall(r'oslocks (\d+) done snapshot=(\d+)',x))
                 for x in (chunks[0],chunks[1].split('mode=1 final=')[0])]
        yield '线程结束时的共享计数', [('线程','无锁','自旋锁')] + [
            (i,snaps[0][str(i)],snaps[1][str(i)]) for i in range(4)]
        starts = find(r'\[\s*([\d.]+)\] oslocks (\d+) 已获取锁', 4)
        stops = find(r'\[\s*([\d.]+)\] oslocks (\d+) 即将释放锁 count=(\d+)', 4)
        base = float(starts[0][0])
        rows = [('线程', '获取 (s)', '释放前 (s)', '计数')]
        for (start, tid), (end, owner, count) in zip(starts, stops):
            if tid != owner:
                raise ValueError('锁事件不配对')
            rows.append((tid, f'{float(start)-base:.6f}', f'{float(end)-base:.6f}', count))
        yield '互斥锁  ·  持锁睡眠 1 s  ·  相对时间', rows
        yield '持锁期间  ·  首次线程采样', [('线程', '状态', '等待位置'), *workers(text)]
        events = find(r'\[\s*([\d.]+)\] oslocks (\d+) (尝试获取锁|已获取锁|即将释放锁)',12)
        yield 'dmesg  ·  互斥锁', [('时间 (s)','线程','事件'), *events]
    elif key == '5':
        passed, failed = one(r'测试汇总: 通过 (\d+) 项, 失败 (\d+) 项')
        before, after = one(r'删除后空闲块数增加 \((\d+) -> (\d+)\)')
        results = [('操作', '输出')]
        for token, name in [('读取内容正确','创建 / 读取'), ('追加写入正确','追加'), ('覆盖写入正确','覆盖'), ('2MB 文件内容一致','2 MiB 文件比对')]:
            require('[通过] '+token)
            results.append((name, '一致'))
        yield f'SFS 镜像  ·  通过 {passed}  失败 {failed}', results
        yield '空间回收  ·  空闲块', [('删除前', '删除后', '回收'), (before, after, int(after)-int(before))]
    elif key == '6':
        values = find(r'^VmallocUsed:\s+(\d+)',4)
        yield '/dev/osram0  ·  320 MiB', [('阶段','VmallocUsed (MiB)')] + [
            (name,f'{int(v)/1024:.2f}') for name,v in zip(('装入前','装入后','读写后','卸载后'),values)]
        a, b = one(r'^source ([0-9a-f]{64})$'), one(r'^device ([0-9a-f]{64})$')
        require('PASS 256 MiB, last sector, EOF')
        yield '/dev/osram0  ·  写入并读回 256 MiB', [
            ('检查', '输出'), ('SHA-256', '一致' if a == b else '不一致'),
            ('末扇区', '可读写'), ('容量边界', 'EOF')]
    elif key == 'w':
        require('PASS extensions')
        yield '512 次写入 × 64 B', [('通知阈值 (B)','驱动通知次数','读进程唤醒次数','读进程调入次数')] + find(
            r'low=(\d+) calls=(\d+) reader_wakeups=(\d+) reader_switch_ins=(\d+)',2)
    elif key == '7':
        rows = [('中优先级线程干扰时长 (ms)','普通互斥锁','优先级继承锁')]
        for rec in data():
            rows.append((rec['load_ms'], *(f"{float(rec[k+'_median_ms']):.3f}" for k in ('plain','pi'))))
        yield '高优先级线程等待锁的时间中位数 (ms)', rows
    elif key == '8':
        records = data()
        cycles = [r for r in records if r['mode']=='cycle']
        if not cycles:
            raise ValueError('缺少闭环记录')
        for modes, names in [(('fifo','aware'),('FIFO','依赖感知')), (('plain','pi'),('普通互斥锁','优先级继承锁'))]:
            rows = [('依赖深度', *names)]
            for depth in sorted({r['depth'] for r in records if r['mode'] in modes},key=int):
                values = [statistics.median(float(r['wait_ms']) for r in records
                                            if r['depth']==depth and r['mode']==m) for m in modes]
                rows.append((depth, *(f'{v:.3f}' for v in values)))
            title = '调度策略对比' if modes[0]=='fifo' else '互斥锁对比'
            yield title+' · 等待时间中位数 (ms)', rows
        yield '循环等待检测', [('闭环请求次数','拒绝次数'), (len(cycles),sum(int(r['rejected']) for r in cycles))]


def workers(text):
    items = re.findall(r'^\s*\d+\s+(\S+)\s+(\S+)\s+(oslock\d+)', text, re.M)
    if len(items) < 4:
        raise ValueError('缺少线程快照')
    return [(name,state,where) for state,where,name in items[:4]]


def evidence(folder, key):
    _, group, name = VIEWS[key]
    if not (folder / name).exists():
        prefix = {'extensions': 'extensions-', 'pi': 'pi-', 'chain': 'chain-'}.get(group, '*-full-')
        matches = list(folder.glob(prefix + '*/' + name))
        if len(matches) != 1:
            raise ValueError('没有唯一记录，请指定单次实验目录')
        folder = matches[0].parents[len(Path(name).parts)-1]
    if group not in ('pi','chain','extensions'):
        if '已完成' not in (folder/'status.txt').read_text(encoding='utf8').splitlines():
            raise ValueError('本轮未完成')
    return folder / name


def run(group, mode):
    results = ROOT/'results'
    results.mkdir(exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix='tui-', dir=results))
    log = folder/('extensions.log' if group == 'extensions' else 'run.log')
    cmd = ['bash','oslab.sh',group,mode]
    if group == 'extensions':
        cmd = ['bash','tests/extensions.sh']
    with log.open('wb') as output:
        proc = subprocess.run(cmd, cwd=ROOT, env=dict(os.environ, OSLAB_TUI=mode),
                              stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT)
    text = log.read_text(encoding='utf8',errors='replace')
    if proc.returncode:
        raise ValueError('\n'.join(text.splitlines()[-3:]) or f'实验失败 {log}')
    if group == 'extensions':
        return folder
    match = re.search(r'^(?:OSLAB_RUN=|本轮目录 )(.+)$', text, re.M)
    if not match:
        raise ValueError(f'无法定位结果  {log}')
    return Path(match[1])


def clear():
    if sys.stdout.isatty() and os.environ.get('TERM') != 'dumb':
        print('\033[2J\033[H', end='')


def menu():
    clear()
    for key in TASKS:
        if key == '7':
            print()
        print(f'  {key}  {VIEWS[key][0]}')


# A menu is useful only when the actions differ.
MODULES = {
    '3': [('终端收发','text'),('空缓冲区读阻塞','empty'),('满缓冲区写阻塞','full'),
          ('读写校验与管道性能对比','3'),('通知阈值与读进程唤醒次数','w')],
    '4': [('自旋锁','short'),('互斥锁','long')],
    '5': [('文件命令交互','sfs'),('文件读写与空间回收测试','5')],
}


def interactive(action):
    import fcntl
    pipe = action != 'sfs'
    lab = ROOT/('labs/task3_pipe' if pipe else 'labs/task5_filesystem')
    if not lab.is_dir():
        lab = ROOT/('task3' if pipe else 'task5')
    (ROOT/'results').mkdir(exist_ok=True)
    with (ROOT/'results/.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX | fcntl.LOCK_NB)
        if action in ('short','long','disk'):
            disk = action == 'disk'
            lab = ROOT/('labs/task6_ramdisk' if disk else 'labs/task4_locks')
            if not lab.is_dir():
                lab = ROOT/('task6' if disk else 'task4')
            build = subprocess.run(['make','-s','-C',f'/lib/modules/{os.uname().release}/build',
                                    f'M={lab}','modules'],capture_output=True,text=True)
            if build.returncode:
                raise ValueError('\n'.join((build.stdout+build.stderr).splitlines()[-4:]))
            if disk:
                subprocess.run(['sudo','python3','-I',str(ROOT/'tools/ram_demo.py')],cwd=lab,check=True)
                return
            subprocess.run(['sudo','python3','-I',str(ROOT/'tools/lock_demo.py'),action],cwd=lab)
            input('  回车返回 ')
            return
        if pipe:
            subprocess.run(['sudo','-v'],check=True)
        make = subprocess.run(['make','-s'],cwd=lab,capture_output=True,text=True)
        if make.returncode:
            raise ValueError('\n'.join((make.stdout+make.stderr).splitlines()[-4:]))
        if pipe:
            print('  /dev/kpipe0    '+{'text':'空行返回','empty':'空读','full':'满写'}[action])
            child = subprocess.run(['sudo','-n','python3','-I',str(ROOT/'tools/pipe_demo.py'),action],cwd=lab)
            if action != 'text' or child.returncode:
                input('\n  回车返回 ')
        else:
            with tempfile.TemporaryDirectory() as tmp:
                img = str(Path(tmp)/'demo.img')
                subprocess.run(['./sfs','format',img],cwd=lab,stdout=subprocess.DEVNULL,check=True)
                print('  临时镜像   touch / write / append / cat / stat / ls / rm / df / fsck / q')
                while True:
                    line = input('  sfs > ').split(maxsplit=2)
                    if not line:
                        continue
                    cmd, *args = line
                    if cmd in ('q','quit','exit'):
                        break
                    if cmd not in ('touch','write','append','cat','stat','ls','rm','df','fsck'):
                        continue
                    count = 0 if cmd in ('ls','df','fsck') else 2 if cmd in ('write','append') else 1
                    if len(args) != count:
                        print('  '+cmd+['',' 文件名',' 文件名 文本'][count])
                        continue
                    data = args.pop() if count == 2 else ''
                    if cmd == 'append':
                        cmd = 'write'
                        args.append('-a')
                    result = subprocess.run(['./sfs',cmd,img,*args],cwd=lab,input=data,
                                            text=True,capture_output=True)
                    print((result.stdout+result.stderr).rstrip())


class Session:
    """One owner of the prefetch queue. Publish only completed runs."""
    def __init__(self, mode):
        self.mode = mode
        self.ready = {}
        self.pending = []
        self.stopping = False
        self.cv = threading.Condition()
        self.active = None
        self.paused = False
        self.owner = None
        self.thread = None

    def start(self):
        import fcntl
        (ROOT/'results').mkdir(exist_ok=True)
        self.owner = (ROOT/'results/.tui-session').open('a')
        try:
            fcntl.flock(self.owner,fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            self.pending.clear()
            return  # A second terminal may be observing the mutex test.
        if subprocess.run(['sudo','-v']).returncode:
            self.owner.close()
            self.pending.clear()
            return
        self.launch()

    def launch(self):
        self.thread = threading.Thread(target=self.worker)
        self.thread.start()

    def worker(self):
        while True:
            with self.cv:
                self.cv.wait_for(lambda: self.stopping or (self.pending and not self.paused))
                if self.stopping:
                    return
                self.active = key = self.pending.pop(0)
            try:
                result = run(VIEWS[key][1],self.mode)
            except Exception as exc:
                result = exc
            with self.cv:
                self.ready[key] = result
                self.active = None
                self.cv.notify_all()

    def wait(self, predicate, key, title):
        previous = object()
        while not predicate():
            state = self.active
            if state != previous:
                previous = state
                blocks = []
                if key == '1':
                    text = Path('/proc/meminfo').read_text() + '\n' + Path('/proc/vmstat').read_text()
                    blocks = [('系统内存与缺页统计 · 当前', memory_rows(text))]
                render(title,blocks)
                if self.active != key:
                    status = '当前实验结束后自动开始'
                else:
                    status = {'1':'采集申请、读写和释放阶段的内存变化',
                              '2':'比较三种调度策略',
                              '3':'测试管道阻塞、往返延迟和吞吐量',
                              '5':'验证文件读写与空间回收',
                              '6':'验证内存盘读写与容量边界',
                              '7':'比较普通互斥锁和优先级继承锁的等待时间',
                              '8':'测量多级锁等待时间并检测循环依赖',
                              'w':'采集不同通知阈值下的唤醒次数'}[key]
                print('\n  '+status+'…    回车返回 ',end='',flush=True)
            if select.select([sys.stdin],[],[],0)[0]:
                sys.stdin.readline()
                return False
            self.cv.wait(.1)
        return True

    def get(self,key):
        if not sys.stdin.isatty():
            if key != '5':
                subprocess.run(['sudo','-v'],check=True)
            return run(VIEWS[key][1],self.mode)
        if not self.thread:
            self.launch()
        with self.cv:
            if key not in self.ready and key != self.active:
                if key in self.pending:
                    self.pending.remove(key)
                elif key != '5':
                    subprocess.run(['sudo','-v'],check=True)
                self.pending.insert(0,key)
                self.cv.notify_all()
            if not self.wait(lambda: key in self.ready,key,heading(key)):
                return None
            result = self.ready[key]
            if isinstance(result,Exception):
                raise ValueError(str(result))
            return result

    @contextmanager
    def foreground(self,key,title):
        if not self.thread:
            yield True
            return
        try:
            with self.cv:
                self.paused = True
                available = self.wait(lambda: self.active is None,key,title)
            yield available
        finally:
            with self.cv:
                self.paused = False
                self.cv.notify_all()

    def close(self):
        if self.thread:
            with self.cv:
                self.stopping = True
                self.pending.clear()
                self.cv.notify_all()
            self.thread.join()
        if self.owner:
            self.owner.close()


def render(title, blocks):
    clear()
    print('  '+title)
    for heading, rows in blocks:
        if not rows or any(str(v)=='' for row in rows for v in row):
            raise ValueError('记录不完整')
        print('\n  '+heading)
        print('  '+table(rows).replace('\n','\n  '))


def heading(key):
    return '3  管道通知阈值与读进程唤醒次数' if key == 'w' else f'{key}  {VIEWS[key][0]}'


def show_events(logs, raw=False):
    size = max(1,shutil.get_terminal_size().lines-6)
    pages = [(title,items[i:i+size]) for title,items in logs
             for i in range(0,len(items),size)]
    pos = 0
    while True:
        clear()
        heading = '原始记录（纳秒）  event 类型  0 切换  1 唤醒  2 优先级' if raw else '相对时间（毫秒）   来源与事件'
        print(f'  {heading}    {pos+1}/{len(pages)} 页')
        title,lines = pages[pos]
        print('── '+title+' ──')
        print('\n'.join(lines))
        answer = input('\n  回车下一页    b 上一页    q 返回 > ').strip().lower()
        if answer == 'q':
            return
        if answer == 'b':
            pos = max(0,pos-1)
        elif pos+1<len(pages):
            pos += 1
        else:
            return


def event_line(row):
    stamp,src,op,desc = row
    tag = f'{src}  {op:<16}'
    if sys.stdout.isatty() and os.environ.get('TERM')!='dumb' and 'NO_COLOR' not in os.environ:
        code = 36 if src=='内核' else 33
        tag = f'\033[{code}m{tag}\033[0m'
    return f'{stamp}  {tag}  {desc}'


def chain_screen(title, blocks, logs, retry):
    labels = ['1 普通队列','2 依赖感知','3 循环检测']
    group = page = 0
    while True:
        header,note,rows = blocks[group]
        size = max(1,shutil.get_terminal_size().lines-4)
        last = (len(rows)-1)//size
        page = min(page,last)
        clear()
        tabs = '  '.join(f'[{name}]' if i==group else name for i,name in enumerate(labels))
        print(f'  {title}  {tabs}')
        print(f'  {header}')
        print(f'  毫秒  {note}    {page+1}/{last+1} 页')
        for row in rows[page*size:(page+1)*size]:
            print('  '+event_line(row))
        key = input('  n 下页  b 上页  l 原始记录  s 汇总'+retry+'  回车返回 > ').strip().lower()
        if key in ('1','2','3'):
            group,page = int(key)-1,0
        elif key=='n':
            page = min(page+1,last)
        elif key=='b':
            page = max(0,page-1)
        elif key=='l':
            show_events([logs[group]],raw=True)
        elif key in ('','q','s') or (key=='r' and retry):
            return key


def lock_timelines(title, blocks):
    lines = []
    for name,items in blocks:
        lines.append(name)
        lines.extend(event_line(row) for row in items)
    pos = 0
    while True:
        clear()
        print(f'  {title}   第 1 轮   L 持锁计算 20 ms   M 计算 100 ms')
        print('  相对时间（毫秒）  各组以 H 请求锁为 0')
        size = max(1,shutil.get_terminal_size().lines-3)
        for line in lines[pos:pos+size]:
            print('  '+line)
        if pos+size>=len(lines):
            return
        if input('  回车继续    q 跳过 > ').strip().lower()=='q':
            return
        pos += size


def show_comparison(key, session, replay, path):
    if __package__:
        from .trace_view import comparison
    else:
        from trace_view import comparison
    while True:
        blocks,logs = comparison(path.parent,key)
        title = heading(key) + ('  记录回放' if replay else '')
        retry = '' if replay else '    r 重测'
        if key=='7':
            lock_timelines(title,blocks)
            action = input('  回车返回    l 原始记录    s 汇总'+retry+' > ').strip().lower()
        else:
            action = chain_screen(title,blocks,logs,retry)
        if action=='l':
            show_events(logs,raw=key=='7')
        elif action=='s':
            render(title,list(pages(key,path)))
            input('\n  回车返回 ')
        elif action=='r' and not replay:
            with session.cv:
                session.ready.pop(key,None)
            folder = session.get(key)
            if folder is None:
                return
            path = evidence(folder,key)
        else:
            return


def display(key, session, replay):
    folder = replay.resolve() if replay else session.get(key)
    if folder is None:
        return
    path = evidence(folder,key)
    if key in ('7','8'):
        return show_comparison(key,session,replay,path)
    blocks = list(pages(key,path))
    while True:
        suffix = '  记录回放' if replay else ''
        render(heading(key)+suffix,blocks)
        if input('\n  回车返回    l 日志 > ').strip().lower() != 'l':
            return
        if shutil.which('less') and sys.stdin.isatty():
            subprocess.run(['less','-S',str(path)],env=dict(os.environ,LESSSECURE='1'))
        else:
            print(path)
            input('  回车返回 ')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--replay',type=Path,help='只读查看指定结果目录')
    parser.add_argument('--task',choices=list(TASKS))
    parser.add_argument('--full',action='store_true',help='完整规模')
    args = parser.parse_args()
    session = Session('full' if args.full else 'quick')
    try:
        if not args.replay and sys.stdin.isatty() and args.task in (None,'1','2','7','8'):
            session.pending = [args.task] if args.task else list('1235w78')
            session.start()
        navigate(args,session)
    finally:
        session.close()


def navigate(args,session):
    while True:
        section = args.task
        if not section:
            menu()
            section = input('\n  q 退出 > ').strip().lower()
            if section in ('q','0'):
                return
            if section not in list(TASKS):
                continue
        actions = MODULES.get(section,[])
        if args.replay:
            actions = [('管道测试','3'),('通知阈值与读进程唤醒次数','w')] if section=='3' else []
        while True:
            key = section
            if actions:
                clear()
                print(f'  {section}  {VIEWS[section][0]}\n')
                options = {}
                for i,(name,target) in enumerate(actions,1):
                    options[str(i)] = target
                    print(f'  {i}  {name}')
                choice = input('\n  q '+('退出' if args.task else '返回')+' > ').strip().lower()
                if choice in ('q','0'):
                    break
                if choice not in options:
                    continue
                key = options[choice]
            try:
                if key == '6' and not args.replay:
                    with session.foreground('disk',heading(key)) as available:
                        if available:
                            clear()
                            interactive('disk')
                elif key in VIEWS:
                    display(key,session,args.replay)
                else:
                    with session.foreground(key,actions[int(choice)-1][0]) as available:
                        if available:
                            clear()
                            interactive(key)
            except (ValueError,IndexError,KeyError,OSError,subprocess.CalledProcessError,
                    TypeError,csv.Error) as exc:
                print(f'\n  {exc}')
                input('  回车返回 ')
            if not actions:
                break
        if args.task:
            return


if __name__ == '__main__':
    try:
        main()
    except (KeyboardInterrupt,EOFError):
        print()
