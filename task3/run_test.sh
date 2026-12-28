#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
[[ $EUID == 0 && ! -e /sys/module/kpipe && ! -e /dev/kpipe0 && ! -e /dev/kpipe1 ]]
insmod ./kpipe.ko buf_size=65536 nr_devs=2
trap 'rmmod kpipe' EXIT
udevadm settle
[[ -c /dev/kpipe0 && -c /dev/kpipe1 ]]
python3 check.py
bash run_bench.sh "${1:-full}"
