#!/usr/bin/env bash
# =====================================================================
# 题目3 基准测试: 内核管道驱动 vs Linux 原生 pipe()
#   - 1 字节消息的往返延迟 (RTT)
#   - 批量传输的吞吐量
# 用法: sudo bash run_bench.sh
# =====================================================================
set -u

OUT=results
mkdir -p "$OUT"

if [ "$(id -u)" != "0" ]; then
    echo "[错误] 需要 root 权限"
    exit 1
fi

if [ ! -x ./bench ]; then
    echo "[错误] 请先执行 make"
    exit 1
fi

RTT_ITERS=${RTT_ITERS:-100000}
TOTAL=${TOTAL:-268435456}     # 256 MB
PIPE_SZ=${PIPE_SZ:-65536}

cleanup() {
    if lsmod | grep -q '^kpipe '; then
        rmmod kpipe 2>/dev/null || true
    fi
}
trap cleanup EXIT

echo "==================================================================="
echo " 题目3 基准测试: kpipe 驱动 vs 原生 pipe()"
echo " RTT 迭代=$RTT_ITERS   吞吐总量=$TOTAL 字节   管道容量=$PIPE_SZ"
echo "==================================================================="

# ---------------- 原生 pipe 基准 ----------------
echo
echo "---- [1/2] Linux 原生 pipe() ----"
{
    echo "### RTT"
    ./bench -t pipe -n "$RTT_ITERS" -s "$PIPE_SZ"
    echo
    for c in 1 64 4096 65536; do
        echo "### 吞吐量 chunk=$c"
        ./bench -t pipe -T "$TOTAL" -c "$c" -s "$PIPE_SZ"
    done
} 2>&1 | tee "$OUT/bench_pipe.txt"

# ---------------- kpipe 基准 ----------------
echo
echo "---- [2/2] 内核管道驱动 kpipe ----"
rmmod kpipe 2>/dev/null || true
insmod kpipe.ko buf_size="$PIPE_SZ" nr_devs=2 || {
    echo "[失败] insmod 失败"
    exit 1
}
sleep 1

{
    echo "### RTT"
    ./bench -t kpipe -n "$RTT_ITERS" -a /dev/kpipe0 -b /dev/kpipe1
    echo
    for c in 1 64 4096 65536; do
        echo "### 吞吐量 chunk=$c"
        ./bench -t kpipe -T "$TOTAL" -c "$c"
    done
} 2>&1 | tee "$OUT/bench_kpipe.txt"

rmmod kpipe 2>/dev/null || true

# ---------------- 汇总对比 ----------------
echo
echo "==================================================================="
echo " 汇总对比"
echo "==================================================================="

printf "%-12s %-8s %14s %14s %10s\n" "指标" "通道" "原生pipe" "kpipe驱动" "差距"

# RTT
rtt_pipe=$(grep 'RESULT type=rtt' "$OUT/bench_pipe.txt" | head -1 | sed 's/.*rtt_us=\([0-9.]*\).*/\1/')
rtt_kpipe=$(grep 'RESULT type=rtt' "$OUT/bench_kpipe.txt" | head -1 | sed 's/.*rtt_us=\([0-9.]*\).*/\1/')
if [ -n "$rtt_pipe" ] && [ -n "$rtt_kpipe" ]; then
    ratio=$(awk -v a="$rtt_kpipe" -v b="$rtt_pipe" 'BEGIN{ if(b>0) printf "%.2fx", a/b; else print "-" }')
    printf "%-12s %-8s %14s %14s %10s\n" "RTT(us)" "-" "$rtt_pipe" "$rtt_kpipe" "$ratio"
fi

# 吞吐量 (各 chunk)
for c in 1 64 4096 65536; do
    tp=$(grep "RESULT type=throughput" "$OUT/bench_pipe.txt" | grep "chunk=$c " | head -1 | sed 's/.*mbps=\([0-9.]*\).*/\1/')
    tk=$(grep "RESULT type=throughput" "$OUT/bench_kpipe.txt" | grep "chunk=$c " | head -1 | sed 's/.*mbps=\([0-9.]*\).*/\1/')
    if [ -n "$tp" ] && [ -n "$tk" ]; then
        ratio=$(awk -v a="$tk" -v b="$tp" 'BEGIN{ if(b>0) printf "%.2fx", b/a; else print "-" }')
        printf "%-12s %-8s %14s %14s %10s\n" "吞吐(MB/s)" "chunk=$c" "$tp" "$tk" "$ratio"
    fi
done

echo
echo "==================================================================="
echo " 结果文件: $OUT/bench_pipe.txt  $OUT/bench_kpipe.txt"
echo
echo " 报告分析要点 (差距原因):"
echo "   1. 原生 pipe 缓冲区由内核 pipe_inode_info 管理, 读写路径高度优化,"
echo "      无需经过 字符设备层 (file_operations 分发)"
echo "   2. kpipe 每次读写都要: 设备文件 open 引用 -> VFS 分发 -> "
echo "      驱动 read/write 回调 -> mutex 加解锁 -> copy_to/from_user"
echo "   3. kpipe 每次读写都要加解锁 mutex, 原生 pipe 用更轻量的机制"
echo "   4. 小消息 (1 字节) 时, 固定开销占主导, 差距最明显;"
echo "      大块传输时, copy 开销占主导, 两者吞吐差距缩小"
echo "==================================================================="
