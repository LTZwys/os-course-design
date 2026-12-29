"""Collect a gated memtest trace without running the workload as root."""
import os
from pathlib import Path
import subprocess as sp
import sys

os.chdir(Path(__file__).resolve().parent)
# The child waits on stdin before exec. Its PID is preserved across exec.
with sp.Popen([sys.executable, '-c',
               'import os,sys; sys.stdin.read(1) and os.execl("./memtest","memtest","-m","512","-p","./memstat")'],
              stdin=sp.PIPE) as child:
    with sp.Popen(['sudo', '-n', 'timeout', '15', './pfhist', '-p',
                   str(child.pid), '-d', '5'], stdout=sp.PIPE, text=True) as probe:
        ready = False
        counts = None
        for line in probe.stdout:
            print(line, end='', flush=True)
            if line.strip() == 'PFHIST_READY':
                ready = True
                child.stdin.write(b'1')
                child.stdin.flush()
                if child.wait(timeout=4):
                    raise SystemExit('memtest failed')
            if line.startswith('PFHIST_COUNTS '):
                counts = list(map(int, line.split()[1:]))
        if probe.wait() or not ready or not counts:
            raise SystemExit('probe failed')
        minor, major, total, dropped = counts
        if not total or minor + major != total or dropped:
            raise SystemExit('invalid counters')
print('PASS gated memtest')
