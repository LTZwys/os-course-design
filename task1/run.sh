#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
[[ $EUID == 0 && ! -e /sys/module/memstat_kmod && ! -e /proc/memstat_kmod ]]
insmod ./memstat_kmod.ko
trap 'rmmod memstat_kmod' EXIT
./memstat -t baseline
cat /proc/memstat_kmod
python3 - <<'PY'
from pathlib import Path
def slab(path):
    return int(next(x.split(':')[1].split()[0] for x in Path(path).read_text().splitlines()
                    if x.split(':')[0].strip()=='Slab'))
s=slab('/proc/meminfo')
v=slab('/proc/memstat_kmod')
if abs(s-v)>max(4096,s//10): raise SystemExit('Slab mismatch')
print('PASS Slab kB',s,v)
PY
./memstat -c -H -t baseline
stdbuf -oL ./memtest -m "${1:-512}" -p ./memstat -c
./memstat -c -t series -w 1 -n "${2:-3}"
