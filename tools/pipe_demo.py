"""Interactive kpipe demonstrations. Called from the TUI under the project lock."""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time
from contextlib import contextmanager

DEV = '/dev/kpipe0'


@contextmanager
def worker(name, log, **options):
    proc = sp.Popen(['./'+name, '-d', DEV, *options.pop('args', [])],
                    stderr=log, **options)
    try:
        yield proc
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()


def sleeping(proc, where):
    path = Path('/proc', str(proc.pid))
    for _ in range(150):
        if proc.poll() is not None:
            break
        state = (path/'stat').read_text().split()[2]
        channel = (path/'wchan').read_text().strip()
        if state == 'S' and where in channel:
            print(f'  PID {proc.pid}    {state}    {channel}',flush=True)
            return
        time.sleep(.02)
    raise RuntimeError('未采集到 '+where+' 睡眠状态')


def receive(proc, expected):
    data, _ = proc.communicate(timeout=5)
    if proc.returncode or data != expected:
        raise RuntimeError('读回数据不一致')
    return data.decode('utf8')


def exchange(log, pause):
    while True:
        line = input('  writer > ')
        if not line:
            return
        data = line.encode('utf8')
        if len(data) > 4096 or not line.isprintable():
            print('  请输入 1–4096 字节可打印文本')
            continue
        with worker('reader', log, args=['-n',str(len(data))],
                    stdin=sp.DEVNULL, stdout=sp.PIPE) as reader:
            if pause:
                sleeping(reader,'kpipe_read')
                input('  空缓冲区    回车写入 ')
            sp.run(['./writer','-d',DEV],input=data,stdout=log,stderr=log,
                   timeout=5, check=True)
            print('  reader < '+receive(reader,data))
        if pause:
            return


def full(log):
    data = b'0123456789abcdef!'
    with tempfile.TemporaryFile() as src:
        src.write(data)
        src.seek(0)
        print('  容量 16 B    writer > '+data.decode())
        with worker('writer',log,stdin=src,stdout=log) as writer:
            sleeping(writer,'kpipe_write')
            input('  缓冲区满    回车读取 ')
            with worker('reader',log,args=['-n',str(len(data))],
                        stdin=sp.DEVNULL,stdout=sp.PIPE) as reader:
                print('  reader < '+receive(reader,data))
            if writer.wait(timeout=5):
                raise RuntimeError('写入失败')


def demo(action):
    if action not in ('text','empty','full'):
        raise ValueError('未知操作')
    if any(os.path.lexists(p) for p in ('/sys/module/kpipe',DEV,'/dev/kpipe1')):
        raise RuntimeError('kpipe 正在使用')
    size = 16 if action == 'full' else 65536
    with tempfile.TemporaryFile() as log:
        sp.run(['insmod','./kpipe.ko','nr_devs=1',f'buf_size={size}'],check=True)
        try:
            sp.run(['udevadm','settle','--timeout=8'],check=True)
            if not Path(DEV).is_char_device():
                raise RuntimeError('未发现 '+DEV)
            if action == 'full':
                full(log)
            else:
                exchange(log,action=='empty')
        finally:
            sp.run(['rmmod','kpipe'],check=True)


if __name__ == '__main__':
    try:
        demo(sys.argv[1])
    except (EOFError, KeyboardInterrupt):
        sys.exit(130)
    except (RuntimeError,OSError,sp.SubprocessError) as exc:
        sys.exit(str(exc))
