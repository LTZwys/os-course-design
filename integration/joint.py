"""Cross-task checks for one VM. Run under sudo via oslab.sh."""
import os
import signal
import subprocess as sp
import sys
import tempfile
import time
from contextlib import contextmanager
from pathlib import Path

from labs.task2_scheduler.run import scheduler

def run(*args, **kwargs):
    return sp.run(args, check=True, timeout=60, **kwargs)

def check(ok, message):
    if not ok:
        raise RuntimeError(message)

@contextmanager
def module(name, obj, *params):
    check(not Path('/sys/module', name).exists(), name+' already loaded')
    run('insmod', obj, *params)
    try:
        run('udevadm','settle')
        yield
    finally:
        run('rmmod', name)
        run('udevadm','settle')

def sample(tag):
    print('MEMORY', tag, flush=True)
    run('labs/task1_memory/memstat','-c','-t',tag)
    for line in Path('/proc/meminfo').read_text().splitlines():
        if line.startswith(('MemAvailable:', 'VmallocUsed:')):
            print(line)

def storage():
    dev='/dev/osram0'
    check(not os.path.lexists(dev), 'device in use')
    sample('before')
    with module('osram','labs/task6_ramdisk/osram.ko'):
        sample('loaded')
        check(Path(dev).is_block_device(), 'missing osram0')
        def sfs(cmd,*args,**kw):
            return run('labs/task5_filesystem/sfs',cmd,dev,*args,**kw)
        sfs('format')
        sfs('touch','report.bin')
        data=os.urandom(2*1024*1024+11)
        sfs('write','report.bin',input=data)
        sfs('write','report.bin','-a',input=b'end')
        sfs('stat','report.bin')
        sfs('fsck')
        check(sp.run(['labs/task5_filesystem/sfs','format',dev],timeout=10).returncode == 1,
              'refused to protect an existing filesystem')
        check(sfs('cat','report.bin',stdout=sp.PIPE).stdout==data+b'end','readback')
        sample('written')
        sfs('rm','report.bin')
        sfs('fsck')
        check(sp.run(['labs/task5_filesystem/sfs','cat',dev,'report.bin'],timeout=10).returncode==1,'delete')
        print('PASS 5+6 SFS direct + indirect blocks, append, reopen, overwrite guard, delete')
    sample('released')
    print('PASS 1+6 four memory snapshots')

def waiters():
    with module('oslocks','labs/task4_locks/oslocks.ko','mode=2','threads=4'):
        child=sp.Popen(['labs/task3_pipe/reader','-n','1','-t','6'],stdout=sp.PIPE)
        try:
            time.sleep(.3)
            stat=Path(f'/proc/{child.pid}/stat').read_text().split()[2]
            rows=run('ps','-eLo','pid,stat,wchan:32,comm',stdout=sp.PIPE,text=True).stdout
            workers=[x for x in rows.splitlines() if x.split()[-1].startswith('oslock')]
            print('empty pipe reader',child.pid,stat)
            print(*workers,sep='\n')
            check(stat in ('S','D') and sum(x.split()[1][0] in 'SD' for x in workers)>=2,
                  'did not observe both wait paths')
            run('labs/task3_pipe/writer',input=b'K')
            check(child.communicate(timeout=6)[0]==b'K' and child.returncode==0,'writer wakeup')
        finally:
            if child.poll() is None: child.kill()
            child.wait()
    print('PASS 3+4 independent pipe and mutex waits, pipe wakeup')

def ipc(quick):
    check(not any(os.path.lexists('/dev/kpipe'+str(i)) for i in range(2)), 'pipe busy')
    with module('kpipe','labs/task3_pipe/kpipe.ko','nr_devs=2','buf_size=65536'):
        waiters()
        with tempfile.TemporaryDirectory() as tmp:
            for mode in ['default','fixed','adaptive']:
                log=Path(tmp)/mode
                print('POLICY',mode)
                with scheduler(mode,log):
                    for kind in ('pipe','kpipe'):
                        env=os.environ.copy()
                        env.pop('OS246_EXT',None)
                        if mode!='default': env['OS246_EXT']='1'
                        run('timeout','-k','2','45','labs/task3_pipe/bench','-t',kind,
                            '-n','3000' if quick else '30000','-T','4194304' if quick else '67108864',
                            '-s','65536',env=env)
                if log.exists(): print(log.read_text())
    print('PASS 2+3 default/fixed/adaptive x pipe/kpipe')

if __name__=='__main__':
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    storage()
    ipc(sys.argv[1]=='quick')
