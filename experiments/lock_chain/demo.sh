#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
[[ $EUID != 0 ]] || { echo '请以普通用户运行'; exit 2; }
case ${1:-quick} in
    quick) options=(--quick) ;;
    full) options=() ;;
    *) echo 'bash oslab.sh chain [quick|full]'; exit 2 ;;
esac
mkdir -p results
exec 9>results/.lock
flock -n 9 || { echo '已有实验运行'; exit 1; }
[[ $(nproc) -ge 2 && -r /sys/kernel/btf/vmlinux && -r /sys/kernel/sched_ext/state ]] || { echo '需要两个可用 CPU 、BTF 和 sched_ext'; exit 1; }
if [[ -e /sys/kernel/sched_ext/state && $(cat /sys/kernel/sched_ext/state) != disabled ]]; then
    echo '已有 sched_ext 策略运行，请勿与基准混跑'; exit 1
fi
make -s -C experiments/lock_chain clean all
sudo -v
for e in sched_switch sched_wakeup sched_pi_setprio; do
    sudo -n test -r "/sys/kernel/tracing/events/sched/$e/format" || { echo "缺少事件 $e"; exit 1; }
done
out="results/chain-$(date +%Y%m%d-%H%M%S)-$$"
echo "本轮目录 $PWD/$out"
python3 experiments/lock_chain/run.py "$out" "${options[@]}"
uname -a > "$out/environment.txt"
echo "报告 $PWD/$out/index.html"
