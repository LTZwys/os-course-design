#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
[[ $EUID == 0 && ! -e /sys/module/oslocks ]]
for mode in 0 1 2; do
    before=$(dmesg --color=never | grep -c 'oslocks ' || true)
    insmod ./oslocks.ko mode="$mode" threads=4 loops=200000
    trap 'rmmod oslocks' EXIT
    if [[ $mode == 2 ]]; then
        for i in 1 2 3; do
            sleep 0.25
            ps -eLo pid,stat,wchan:32,comm | awk '$NF ~ /^oslock[0-9]+$/'
        done
    fi
    for i in {1..100}; do
        lines=$(dmesg --color=never | grep 'oslocks ' | tail -n "+$((before+1))" || true)
        if grep -q "mode=$mode final=" <<<"$lines"; then break; fi
        sleep 0.1
    done
    echo "$lines"
    grep -q "mode=$mode final=" <<<"$lines"
    if [[ $mode == 1 ]]; then grep -q 'final=800000 expected=800000' <<<"$lines"; fi
    if [[ $mode == 2 ]]; then
        grep -q 'final=4 expected=4' <<<"$lines"
        awk '/已获取锁/ {if (held) bad=1; owner=$0; sub(/^.*oslocks /,"",owner); sub(/ .*/,"",owner); held=1}
             /即将释放锁/ {if (!held || !index($0,"oslocks "owner" ")) bad=1; held=0; n++}
             END {exit (bad || held || n!=4)}' <<<"$lines"
    fi
    rmmod oslocks
    trap - EXIT
done
