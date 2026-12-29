#!/usr/bin/env bash
set -Eeuo pipefail
cd "$(dirname "$0")"
labs=([2]=labs/task2_scheduler [4]=labs/task4_locks [6]=labs/task6_ramdisk)
if (( EUID == 0 )); then echo '请用普通用户启动，脚本按需调用 sudo。'; exit 2; fi
mode=${1:-menu}
if [[ $mode == menu ]]; then
    printf '%s\n' 'OS 课程设计  /  2 · 4 · 6' \
      '1  环境检查' '2  调度对照' '4  锁竞争' '6  内存盘校验' \
      '7  三题快速演示' '8  三题完整测试' '0  退出'
    read -rp '选择 > ' mode
fi
case "$mode" in
    0) exit 0 ;;
    check|1) tasks="2 4 6"; mode=check ;;
    2|4|6) tasks=$mode ;;
    quick|7) tasks="2 4 6"; mode=quick ;;
    full|8) tasks="2 4 6"; mode=full ;;
    *) echo '用法：bash os246.sh [check|2|4|6|quick|full]'; exit 2 ;;
esac

mkdir -p results
exec 9>results/.lock
flock -n 9 || { echo '已有整合实验正在运行'; exit 1; }
out=$(mktemp -d "results/$(date +%Y%m%d-%H%M%S)-$mode-XXXX")
kdir=/lib/modules/$(uname -r)/build
scx=/sys/kernel/sched_ext/state
stage=环境检查
fail() { echo "$*" >&2; exit 1; }
verify() {
    case "$1" in
        2) [[ $(cat "$scx") == disabled ]] || fail 'sched_ext 已启用，不能接管' ;;
        4) [[ ! -e /sys/module/oslocks ]] || fail 'oslocks 正在使用' ;;
        6) [[ ! -e /sys/module/osram && ! -e /dev/osram0 && ! -e /sys/block/osram0 ]] || fail '内存盘已存在，请先保存数据并手动释放设备' ;;
    esac
}
finish() {
    rc=$?
    if (( rc )); then
        echo "失败或中断：$stage（退出码 $rc），请检查对应日志和资源状态。" | tee -a "$out/status.txt"
    else
        echo '已完成' | tee -a "$out/status.txt"
    fi
    echo "结果目录：$PWD/$out"
    exit "$rc"
}
trap finish EXIT
echo "本次任务：$tasks  模式：$mode"
{
    uname -a
    grep PRETTY_NAME /etc/os-release
    nproc
    grep MemAvailable /proc/meminfo
    git describe --tags --always --dirty 2>/dev/null || echo '源码快照'
} | tee "$out/environment.txt"
for cmd in make gcc sudo; do command -v "$cmd" >/dev/null || fail "缺少 $cmd"; done
for n in $tasks; do
    verify "$n"
    if [[ $n == 2 ]]; then
        for cmd in clang bpftool python3; do command -v "$cmd" >/dev/null || fail "缺少 $cmd"; done
        [[ -r /sys/kernel/btf/vmlinux && -r /usr/include/bpf/libbpf.h && $(uname -m) == x86_64 && $(nproc) -ge 2 ]] || fail '检查 BTF、libbpf-dev 和 CPU'
    else
        [[ -f $kdir/Makefile && $(cat /proc/sys/kernel/modules_disabled) == 0 ]] || fail '检查内核头文件和模块加载权限'
        if [[ $n == 6 ]]; then
            for cmd in python3 udevadm lsblk blockdev; do command -v "$cmd" >/dev/null || fail "缺少 $cmd"; done
        fi
    fi
done
echo '环境检查通过' | tee "$out/status.txt"
if [[ $mode == check ]]; then exit 0; fi
stage=构建
for n in $tasks; do
    if [[ $n == 2 ]]; then
        make -C "${labs[$n]}" clean && make -C "${labs[$n]}" || fail '调度程序构建失败'
    else
        make -C "$kdir" M="$PWD/${labs[$n]}" modules || fail "第 $n 题模块构建失败"
    fi
done >"$out/build.log" 2>&1
sudo -v
for n in $tasks; do
    stage="第 $n 题"
    echo "—— $stage ——"
    verify "$n"
    if [[ $n == 2 ]]; then
        rounds=5; seconds=10
        if [[ $mode == quick ]]; then rounds=1; seconds=2; fi
        sudo python3 "${labs[$n]}/run.py" --rounds "$rounds" --seconds "$seconds" --out "$out/scheduler" | tee "$out/task2.log"
        sudo chown -R --no-dereference "$(id -u):$(id -g)" "$out/scheduler"
        python3 "${labs[$n]}/report.py" "$out/scheduler"
        cat "$out/scheduler/median.csv"
    else
        sudo bash "${labs[$n]}/test.sh" 2>&1 | tee "$out/task$n.log"
    fi
    verify "$n"
    echo "$stage 通过，已释放实验资源" | tee -a "$out/status.txt"
done
stage=生成汇总
python3 tools/overview.py "$out" "$mode"
echo "浏览器打开 $PWD/$out/index.html"
