#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
dev=/dev/osram0
[[ $EUID == 0 && ! -e /sys/module/osram && ! -e $dev && ! -e /sys/block/osram0 ]]
cleanup() {
    if [[ $loaded == yes ]]; then rmmod osram; fi
}
loaded=no
trap cleanup EXIT
grep -E '^(MemAvailable|VmallocUsed):' /proc/meminfo
insmod ./osram.ko
loaded=yes
udevadm settle
[[ -b $dev && $(blockdev --getsize64 "$dev") == 335544320 ]]
[[ $(lsblk -dnro MAJ:MIN "$dev") == "$(cat /sys/block/osram0/dev)" ]]
[[ $(awk '$2=="osram" {print $1":0"}' /proc/devices) == "$(cat /sys/block/osram0/dev)" ]]
[[ -z $(lsblk -nro MOUNTPOINTS "$dev" | tr -d '[:space:]') ]]
grep -E '^(MemAvailable|VmallocUsed):' /proc/meminfo
python3 - <<'PY'
import hashlib, mmap, os
size = 1 << 20
seed = os.urandom(32)
def pattern(i):
    return hashlib.shake_256(seed + i.to_bytes(4,'little')).digest(size)
fd = os.open('/dev/osram0', os.O_RDWR | os.O_DIRECT | os.O_EXCL)
def check(ok):
    if not ok:
        raise IOError('short I/O or data mismatch')
with mmap.mmap(-1, size) as buf:
    source, dest = hashlib.sha256(), hashlib.sha256()
    for i in range(256):
        buf[:] = pattern(i)
        source.update(buf)
        check(os.pwrite(fd,buf,i*size)==size)
    os.fsync(fd)
    for i in range(256):
        buf[:] = bytes(size)
        check(os.preadv(fd,[buf],i*size)==size)
        check(buf[:] == pattern(i))
        dest.update(buf)
    print('source',source.hexdigest())
    print('device',dest.hexdigest())
    check(source.digest()==dest.digest())
    last = 320*size-512
    with memoryview(buf)[:512] as sector:
        sector[:] = seed*16
        check(os.pwrite(fd,sector,last)==512)
        sector[:] = bytes(512)
        check(os.preadv(fd,[sector],last)==512 and sector==seed*16)
        check(os.preadv(fd,[sector],last+512)==0)
os.close(fd)
PY
echo 'PASS 256 MiB, last sector, EOF'
grep -E '^(MemAvailable|VmallocUsed):' /proc/meminfo
rmmod osram
loaded=no
grep -E '^(MemAvailable|VmallocUsed):' /proc/meminfo
[[ ! -e /sys/block/osram0 ]]
