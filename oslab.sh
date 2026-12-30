#!/usr/bin/env bash
set -Eeuo pipefail
cd "$(dirname "$0")"
labs=([1]=labs/task1_memory [2]=labs/task2_scheduler [3]=labs/task3_pipe
      [4]=labs/task4_locks [5]=labs/task5_filesystem [6]=labs/task6_ramdisk)
if (( EUID == 0 )); then echo '请用普通用户启动，脚本按需调用 sudo。'; exit 2; fi
mode=${1:-tui}
if [[ -z ${OSLAB_TUI:-} && $mode =~ ^[1-8]$ && -t 0 && -t 1 ]]; then
    exec python3 tools/tui.py --task "$mode"
fi
if [[ $mode == tui ]]; then
    shift || true
    exec python3 tools/tui.py "$@"
fi
if [[ $mode == menu ]]; then
    printf '%s\n' 'OS 课程设计  /  六题整合版' \
      '1  内存统计    2  调度对照    3  阻塞管道' \
      '4  锁竞争      5  SFS 镜像    6  内存盘校验' \
      '7  快速演示    8  完整测试    9  联合实验' \
      'p  优先级反转与继承实验（快速）' \
      'd  多级锁依赖与调度实验（快速）' \
      'c  环境检查    0  退出'
    read -rp '选择 > ' mode
fi
case "$mode" in
    0) exit 0 ;;
    p|pi) exec bash experiments/priority_inheritance/demo.sh "${2:-quick}" ;;
    d|chain) exec bash experiments/lock_chain/demo.sh "${2:-quick}" ;;
    check|c) tasks="1 2 3 4 5 6"; mode=check ;;
    1|2|3|4|5|6) tasks=$mode ;;
    quick|7) tasks="1 2 3 4 5 6"; mode=quick ;;
    full|8) tasks="1 2 3 4 5 6"; mode=full ;;
    joint|9) tasks="1 2 3 4 5 6"; mode=joint ;;
    *) echo '用法：bash oslab.sh [check|1..6|quick|full|joint|pi|chain] [quick|full]'; exit 2 ;;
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
        1) [[ ! -e /sys/module/memstat_kmod && ! -e /proc/memstat_kmod ]] || fail "memstat_kmod 正在使用" ;;
        3) [[ ! -e /sys/module/kpipe && ! -e /dev/kpipe0 && ! -e /dev/kpipe1 ]] || fail "管道正在使用" ;;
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
        echo '已完成' >> "$out/status.txt"
    fi
    if [[ -n ${OSLAB_TUI:-} ]]; then printf 'OSLAB_RUN=%s\n' "$PWD/$out"; fi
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
for cmd in make gcc sudo python3; do command -v "$cmd" >/dev/null || fail "缺少 $cmd"; done
for n in $tasks; do
    verify "$n"
    if [[ $n == 2 ]]; then
        for cmd in clang bpftool python3; do command -v "$cmd" >/dev/null || fail "缺少 $cmd"; done
        [[ -r /sys/kernel/btf/vmlinux && -r /usr/include/bpf/libbpf.h && $(uname -m) == x86_64 && $(nproc) -ge 2 ]] || fail '检查 BTF、libbpf-dev 和 CPU'
    elif [[ $n != 5 ]]; then
        [[ -f $kdir/Makefile && $(cat /proc/sys/kernel/modules_disabled) == 0 ]] || fail '检查内核头文件和模块加载权限'
        if [[ $n == 6 || $n == 3 ]]; then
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
    elif [[ $n == 1 || $n == 3 || $n == 5 ]]; then
        make -C "${labs[$n]}" clean && make -C "${labs[$n]}" || fail "第 $n 题构建失败"
    else
        make -C "$kdir" M="$PWD/${labs[$n]}" modules || fail "第 $n 题模块构建失败"
    fi
done >"$out/build.log" 2>&1
if [[ $tasks != 5 ]]; then sudo -v; fi
for n in $tasks; do
    if [[ $mode == joint ]]; then break; fi
    stage="第 $n 题"
    echo "—— $stage ——"
    verify "$n"
    if [[ $n == 1 ]]; then
        size=512; samples=10
        if [[ $mode == quick || ${OSLAB_TUI:-} == quick ]]; then size=64; samples=2; fi
        sudo bash "${labs[$n]}/run.sh" "$size" "$samples" 2>&1 | tee "$out/task1.log"
        grep -E '^(tag,|[0-4]-|baseline,|series,)' "$out/task1.log" > "$out/memory.csv"
        [[ $(grep -c '^[0-4]-' "$out/memory.csv") -eq 5 ]]
    elif [[ $n == 3 ]]; then
        sudo bash "${labs[$n]}/run_test.sh" "${OSLAB_TUI:-$mode}" 2>&1 | tee "$out/task3.log"
    elif [[ $n == 5 ]]; then
        (cd "${labs[$n]}" && bash test.sh) 2>&1 | tee "$out/task5.log"
    elif [[ $n == 2 ]]; then
        rounds=5; seconds=10
        if [[ $mode == quick || ${OSLAB_TUI:-} == quick ]]; then rounds=1; seconds=2; fi
        sudo python3 "${labs[$n]}/run.py" --rounds "$rounds" --seconds "$seconds" --out "$out/scheduler" | tee "$out/task2.log"
        sudo chown -R --no-dereference "$(id -u):$(id -g)" "$out/scheduler"
        if [[ -z ${OSLAB_TUI:-} ]]; then python3 "${labs[$n]}/report.py" "$out/scheduler"; fi
        cat "$out/scheduler/median.csv"
    else
        sudo bash "${labs[$n]}/test.sh" 2>&1 | tee "$out/task$n.log"
    fi
    verify "$n"
    echo "$stage 通过，已释放实验资源" | tee -a "$out/status.txt"
done
if [[ $mode == quick || $mode == full || $mode == joint ]]; then
    stage=联合实验
    for n in $tasks; do verify "$n"; done
    sudo python3 -Bu -m integration.joint "${OSLAB_TUI:-$mode}" 2>&1 | tee "$out/joint.log"
    for n in $tasks; do verify "$n"; done
    echo "联合实验 1+6、5+6、3+4、2+3 通过" | tee -a "$out/status.txt"
fi
if [[ -n ${OSLAB_TUI:-} ]]; then exit 0; fi
stage=生成汇总
python3 tools/overview.py "$out" "$mode"
