#!/usr/bin/env bash
# =====================================================================
# 题目3 测试脚本: 功能验证 + 阻塞 I/O 验证
# 用法: sudo bash run_test.sh
# =====================================================================
set -u

OUT=results
mkdir -p "$OUT"

if [ "$(id -u)" != "0" ]; then
    echo "[错误] 需要 root 权限 (insmod/rmmod)"
    exit 1
fi

for b in writer reader; do
    if [ ! -x "./$b" ]; then
        echo "[错误] 请先执行 make"
        exit 1
    fi
done

cleanup() {
    # 结束后台进程与模块
    jobs -p 2>/dev/null | xargs -r kill 2>/dev/null || true
    if lsmod | grep -q '^kpipe '; then
        rmmod kpipe 2>/dev/null || true
    fi
}
trap cleanup EXIT

echo "==================================================================="
echo " 题目3 测试: 内核管道字符设备驱动"
echo "==================================================================="

# ---------------- 加载模块 ----------------
echo
echo "---- [步骤1] 加载驱动模块 ----"
rmmod kpipe 2>/dev/null || true
insmod kpipe.ko buf_size=65536 nr_devs=2 || {
    echo "[失败] insmod 失败, dmesg:"
    dmesg | tail -10
    exit 1
}
sleep 1
ls -l /dev/kpipe* 2>/dev/null || echo "[警告] 未找到 /dev/kpipe* 设备节点"
echo "dmesg 中的加载日志:"
dmesg | grep kpipe | tail -5 | sed 's/^/  /'

DEV=/dev/kpipe0

# ---------------- 测试1: 基本读写 ----------------
echo
echo "---- [测试1] 基本读写功能 ----"
TESTDATA="Hello from kernel pipe! 你好, 内核管道! 12345"
echo "$TESTDATA" > "$OUT/in.txt"

# 先启动 reader (阻塞等待), 再启动 writer
./reader -d "$DEV" -t 10 > "$OUT/out.txt" 2> "$OUT/reader_err.txt" &
RPID=$!
sleep 1

echo "$TESTDATA" | ./writer -d "$DEV" > "$OUT/writer.txt" 2>&1
sleep 1

# 让 reader 退出: 它会一直等, 这里用 kill 结束 (EOF 语义需要写者关闭后缓冲读空)
kill -TERM $RPID 2>/dev/null || true
wait $RPID 2>/dev/null || true

if grep -q "Hello from kernel pipe" "$OUT/out.txt" 2>/dev/null; then
    echo "  [通过] 数据正确传输"
    echo "  写入内容: $TESTDATA"
    echo "  读出内容: $(head -1 "$OUT/out.txt")"
else
    echo "  [失败] 数据未正确传输"
    echo "  reader 输出:"; cat "$OUT/out.txt" 2>/dev/null | head -20
    echo "  reader stderr:"; cat "$OUT/reader_err.txt" 2>/dev/null | head -20
fi

# ---------------- 测试2: 读阻塞验证 ----------------
echo
echo "---- [测试2] 阻塞 I/O 验证 (缓冲区为空时读进程睡眠) ----"
./reader -d "$DEV" -t 8 > "$OUT/block_read.txt" 2>&1 &
RPID=$!
sleep 2

if [ -d "/proc/$RPID" ]; then
    STATE=$(awk '{print $3}' "/proc/$RPID/stat" 2>/dev/null || echo "?")
    echo "  reader pid=$RPID 进程状态 = $STATE"
    if [ "$STATE" = "S" ]; then
        echo "  [通过] 读进程处于 S (睡眠) 状态 —— 缓冲区为空时阻塞, 未占用 CPU"
    elif [ "$STATE" = "R" ]; then
        echo "  [失败] 读进程处于 R (运行) 状态 —— 阻塞未生效"
    else
        echo "  [提示] 进程状态为 $STATE, 请手动确认"
    fi
    # 顺便看 CPU 占用, 空转的进程会接近 100%
    echo "  CPU 占用 (应接近 0%):"
    ps -o pid,stat,pcpu,comm -p "$RPID" 2>/dev/null | sed 's/^/    /'
else
    echo "  [提示] reader 进程已退出, 无法检查状态"
fi

echo "  现在写入数据, 观察 reader 被唤醒:"
echo "wake up!" | ./writer -d "$DEV" > /dev/null 2>&1
sleep 1
if [ -d "/proc/$RPID" ]; then
    echo "  唤醒后 reader 输出:"
    cat "$OUT/block_read.txt" | sed 's/^/    /'
fi
kill -TERM $RPID 2>/dev/null || true
wait $RPID 2>/dev/null || true

# ---------------- 测试3: 写阻塞验证 ----------------
echo
echo "---- [测试3] 阻塞 I/O 验证 (缓冲区满时写进程睡眠) ----"
echo "  重新加载模块, 使用小缓冲区 (4096 字节) 以便快速写满"
rmmod kpipe 2>/dev/null || true
sleep 1
insmod kpipe.ko buf_size=4096 nr_devs=2 || {
    echo "  [失败] 重新加载模块失败"
    exit 1
}
sleep 1

# 没有读者, 连续写入远超缓冲区容量的数据 -> 写进程应阻塞
./writer -d "$DEV" -b 4096 -n 1 < /dev/zero > "$OUT/block_write.txt" 2>&1 &
WPID=$!
sleep 2

if [ -d "/proc/$WPID" ]; then
    STATE=$(awk '{print $3}' "/proc/$WPID/stat" 2>/dev/null || echo "?")
    echo "  writer pid=$WPID 进程状态 = $STATE"
    if [ "$STATE" = "S" ]; then
        echo "  [通过] 写进程处于 S (睡眠) 状态 —— 缓冲区满时阻塞, 未占用 CPU"
    elif [ "$STATE" = "R" ]; then
        echo "  [失败] 写进程处于 R (运行) 状态 —— 阻塞未生效"
    else
        echo "  [提示] 进程状态为 $STATE, 请手动确认"
    fi
    ps -o pid,stat,pcpu,comm -p "$WPID" 2>/dev/null | sed 's/^/    /'
    echo "  驱动统计 (写睡眠次数应 > 0):"
    cat "$OUT/block_write.txt" 2>/dev/null | tail -3 | sed 's/^/    /'
else
    echo "  [提示] writer 进程已结束 (可能 /dev/zero 数据量不足), 请加大 -n"
fi

# 启动读者把数据读走, 写进程应被唤醒并继续
echo "  启动 reader 读走数据, 观察写进程被唤醒:"
./reader -d "$DEV" -t 3 -q > "$OUT/drain.txt" 2>&1 &
DPID=$!
sleep 4
kill -TERM $WPID 2>/dev/null || true
kill -TERM $DPID 2>/dev/null || true
wait 2>/dev/null || true

# ---------------- 测试4: 环形缓冲区回绕 ----------------
echo
echo "---- [测试4] 环形缓冲区回绕 (写入量超过缓冲区容量) ----"
rmmod kpipe 2>/dev/null || true
sleep 1
insmod kpipe.ko buf_size=4096 nr_devs=2 || exit 1
sleep 1

# 写入 100KB 数据, 同时读走, 验证无数据丢失
./reader -d "$DEV" -t 6 -n 102400 -q > "$OUT/wrap_read.txt" 2>&1 &
RPID=$!
sleep 1
dd if=/dev/urandom of="$OUT/rand.bin" bs=1024 count=100 status=none
./writer -d "$DEV" < "$OUT/rand.bin" > "$OUT/wrap_write.txt" 2>&1
sleep 2
wait $RPID 2>/dev/null || true

echo "  写入 102400 字节, 读端统计:"
grep -E "共读取|驱动统计" "$OUT/wrap_read.txt" 2>/dev/null | sed 's/^/    /'

# ---------------- 结束 ----------------
echo
echo "---- [步骤5] 卸载模块 ----"
rmmod kpipe 2>/dev/null && echo "  [通过] 模块已卸载" || echo "  [失败] 卸载失败"
dmesg | grep kpipe | tail -6 | sed 's/^/  /'

echo
echo "==================================================================="
echo " 测试完成。结果文件在 $OUT/"
echo
echo " 报告分析要点:"
echo "   1. 读阻塞: 缓冲区空时 reader 状态为 S (睡眠), CPU 占用接近 0"
echo "   2. 写阻塞: 缓冲区满时 writer 状态为 S (睡眠), 而非忙等"
echo "   3. 唤醒  : 写入/读走后对方进程被唤醒, 数据无丢失"
echo "   4. 回绕  : 写入量超过缓冲区容量时, 环形缓冲区正确回绕"
echo "==================================================================="
