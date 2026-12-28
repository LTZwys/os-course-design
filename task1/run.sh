#!/usr/bin/env bash
# =====================================================================
# 题目1 实验脚本: 分阶段记录内存申请 / 访问 / 释放对系统内存的影响
# 用法: sudo bash run.sh [申请大小MB]     默认 512 MB
# =====================================================================
set -u

SIZE_MB=${1:-512}
OUT_DIR=results
mkdir -p "$OUT_DIR"

echo "==================================================================="
echo " 题目1 实验: 内存使用信息统计"
echo " 申请大小: ${SIZE_MB} MB"
echo "==================================================================="

if [ ! -x ./memstat ] || [ ! -x ./memtest ]; then
    echo "[错误] 请先执行 make"
    exit 1
fi

echo
echo "---- [步骤1] 单次查看当前系统内存关键信息 ----"
./memstat -t "系统当前状态"

echo
echo "---- [步骤2] 分阶段实验 (申请 / 未访问 / 写访问 / 读访问 / 释放) ----"
echo "CSV 结果将写入 $OUT_DIR/memstat_stages.csv"
echo
./memtest -m "$SIZE_MB" -p ./memstat -c | tee "$OUT_DIR/memtest_output.txt"

echo
echo "---- [步骤3] 连续采样 10 次 (每秒一次), 观察系统背景波动 ----"
./memstat -c -H -t "连续采样" -w 1 -n 10 | tee "$OUT_DIR/memstat_series.csv"

echo
echo "---- [步骤4] (可选) 内核模块版本 ----"
if ls memstat_kmod.ko >/dev/null 2>&1; then
    if insmod memstat_kmod.ko 2>/dev/null; then
        echo "[已加载 memstat_kmod.ko]"
        cat /proc/memstat_kmod
        echo
        echo "dmesg 中的模块日志:"
        dmesg | grep memstat_kmod | tail -3
        rmmod memstat_kmod && echo "[已卸载 memstat_kmod.ko]"
    else
        echo "[跳过] insmod 失败, 可能需要签名或内核头文件不匹配"
        echo "       查看原因: dmesg | tail -5"
    fi
else
    echo "[跳过] 未编译 memstat_kmod.ko, 执行 make kmod 后重试"
fi

echo
echo "==================================================================="
echo " 实验完成。数据文件:"
echo "   $OUT_DIR/memtest_output.txt    分阶段详细输出"
echo "   $OUT_DIR/memstat_series.csv    连续采样 CSV (可导入表格做图)"
echo
echo " 报告分析要点 (对照实验现象填写):"
echo "   1. 申请未访问: MemFree 基本不变 —— 虚拟地址空间已分配,"
echo "      但物理页尚未分配 (Linux 延迟分配 / 按需分页)"
echo "   2. 写访问后  : MemFree 下降约 ${SIZE_MB} MB, pgfault 增加约"
echo "      $((SIZE_MB * 1024 / 4)) 次 (每页 4KB 触发一次缺页异常)"
echo "   3. 读访问后  : pgfault 不再明显增加 —— 页已在物理内存中"
echo "   4. 释放后    : MemFree 回升, 但 pgfault 是累计值不会回退"
echo "==================================================================="
