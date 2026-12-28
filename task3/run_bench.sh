#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
[[ -c /dev/kpipe0 && -c /dev/kpipe1 ]]
iters=30000
bytes=67108864
if [[ ${1:-full} == quick ]]; then iters=3000; bytes=4194304; fi
for transport in pipe kpipe; do
    timeout -k 3 60 ./bench -t "$transport" -n "$iters" -T "$bytes" -c 65536 -s 65536
done
