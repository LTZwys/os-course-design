#!/usr/bin/env bash
# Run as the ordinary VM user after building. Do not use an existing device.
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
owned=0
cleanup() {
    if (( owned )); then sudo rmmod osram; fi
    rm -f "$work/image" "$work/link" "$work/rejected"
    rmdir "$work"
}
trap cleanup EXIT
reject() {
    if "$@" >"$work/rejected" 2>&1; then
        echo "unexpected success: $*"
        exit 1
    fi
}
printf 'original' > "$work/image"
ln -s "$work/image" "$work/link"
reject labs/task5_filesystem/sfs format "$work/image"
reject labs/task5_filesystem/sfs format "$work/link"
reject labs/task5_filesystem/sfs ls "$work/image"
[[ $(cat "$work/image") == original ]]
echo "PASS existing image, symlink and invalid length rejected"
reject labs/task3_pipe/bench -t pipe -n 0
reject labs/task3_pipe/bench -t pipe -T 0
echo "PASS invalid benchmarks rejected"
mkdir -p results
(
    flock -n 8
    reject bash oslab.sh check
    grep -q '已有整合实验' "$work/rejected"
) 8>results/.lock
echo "PASS parallel invocation rejected"
[[ ! -e /sys/module/osram && ! -e /dev/osram0 ]]
sudo insmod labs/task6_ramdisk/osram.ko
owned=1
sudo udevadm settle
reject bash oslab.sh 6
grep -q '内存盘已存在' "$work/rejected"
[[ -b /dev/osram0 && -e /sys/module/osram ]]
echo "PASS existing osram untouched"
sudo rmmod osram
owned=0
sudo udevadm settle
[[ $(cat /sys/kernel/sched_ext/state) == disabled ]]
for mod in osram memstat_kmod kpipe oslocks; do [[ ! -e /sys/module/$mod ]]; done
for dev in /dev/kpipe0 /dev/kpipe1 /dev/osram0 /proc/memstat_kmod; do [[ ! -e $dev ]]; done
echo "PASS scheduler disabled, modules and devices released"
