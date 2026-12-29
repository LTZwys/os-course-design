"""Verify both sleep paths and end-to-end bytes, including multiple wraps."""
import os, subprocess, tempfile, time, re
from pathlib import Path

for first in ('reader','writer'):
    data=os.urandom(196615)
    with tempfile.TemporaryFile() as src, tempfile.TemporaryFile() as out:
        src.write(data)
        src.seek(0)
        procs={}
        try:
            for name in (first, 'writer' if first=='reader' else 'reader'):
                cmd=['./'+name, '-d','/dev/kpipe0']
                if name=='reader':
                    cmd+=['-n',str(len(data)),'-t','8']
                p=subprocess.Popen(cmd,stdin=src if name=='writer' else subprocess.DEVNULL,
                    stdout=out if name=='reader' else subprocess.DEVNULL,stderr=subprocess.PIPE)
                procs[name]=p
                if name==first:
                    time.sleep(.25)
                    state=Path(f'/proc/{p.pid}/stat').read_text().split()[2]
                    if state not in ('S','D'): raise RuntimeError('not sleeping: '+state)
                    print(name,'blocked',state,Path(f'/proc/{p.pid}/wchan').read_text())
            for name,p in procs.items():
                log=p.communicate(timeout=10)[1].decode()
                if p.returncode: raise RuntimeError(log)
                if name=='reader':
                    print(log)
                    stats=re.search(r'读睡眠=(\d+) 次 写睡眠=(\d+)',log)
                    if not stats or int(stats[1 if first=='reader' else 2])==0:
                        raise RuntimeError('sleep counter missing')
            out.seek(0)
            if out.read()!=data: raise RuntimeError('byte mismatch')
            print('PASS',first,'first, wraparound',len(data),'bytes')
        finally:
            for p in procs.values():
                if p.poll() is None: p.kill()
                p.wait()
