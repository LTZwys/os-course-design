#!/usr/bin/env bash
# Run as a normal user, against freshly built binaries on an idle VM.
set -euo pipefail
cd "$(dirname "$0")/.."
[[ $EUID != 0 ]] || exit 2
mkdir -p results
exec 9>results/.lock
flock -n 9 || exit 1
[[ ! -e /sys/module/kpipe && ! -e /dev/kpipe0 && ! -e /dev/kpipe1 ]]
[[ $(cat /sys/kernel/sched_ext/state) == disabled ]]
sudo -v
make -s -C labs/task1_memory user bpf
make -s -C labs/task3_pipe
make -s -C common/bpf watch.skel.h
gcc -O2 -Wall -Wextra tests/pipe_events.c -lbpf -lelf -lz -o results/pipe_events
labs/task1_memory/procstat -a -c | python3 -c 'import csv,sys
rows=list(csv.reader(sys.stdin))
assert len(rows)>1 and all(len(r)==10 for r in rows)'
gcc -O2 -Wall -Wextra -Ilabs/task1_memory tests/percentile.c -lbpf -lelf -lz -o results/percentile
[[ $(results/percentile) == '[0, 2) ns[2048, 4096) ns[9223372036854775808, 2^64) ns' ]]
python3 labs/task1_memory/profile.py
sudo -n insmod labs/task3_pipe/kpipe.ko nr_devs=2 buf_size=65536
trap 'sudo -n rmmod kpipe' EXIT
sudo -n timeout -k 2 25 labs/task3_pipe/kpipe_ext
sudo -n timeout -k 2 22 results/pipe_events
sudo -n rmmod kpipe
trap - EXIT
[[ ! -e /sys/module/kpipe ]]
echo "PASS extensions"
