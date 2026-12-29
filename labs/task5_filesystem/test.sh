#!/usr/bin/env bash
# =====================================================================
# 题目5 测试脚本: 简易文件系统 正确性 + 异常处理 + 一致性检查
# 用法: bash test.sh
# =====================================================================
set -u

OUT=$(mktemp -d)
IMG=$OUT/fs.img
trap 'rm -rf -- "$OUT"' EXIT
mkdir -p "$OUT"

if [ ! -x ./sfs ]; then
    echo "[错误] 请先执行 make"
    exit 1
fi

PASS=0
FAIL=0

ok()   { echo "  [通过] $1"; PASS=$((PASS+1)); }
bad()  { echo "  [失败] $1"; FAIL=$((FAIL+1)); }

# 断言: 命令应当成功
expect_ok() {
    local desc="$1"; shift
    if "$@" > "$OUT/tmp.log" 2>&1; then
        ok "$desc"
    else
        bad "$desc"
        echo "     输出:"; sed 's/^/       /' "$OUT/tmp.log" | head -10
    fi
}

# 断言: 命令应当失败
expect_fail() {
    local desc="$1"; shift
    if "$@" > "$OUT/tmp.log" 2>&1; then
        bad "$desc (本应失败却成功了)"
        sed 's/^/       /' "$OUT/tmp.log" | head -5
    else
        ok "$desc"
    fi
}

# 断言: 两个字符串相等
expect_eq() {
    local desc="$1" a="$2" b="$3"
    if [ "$a" = "$b" ]; then
        ok "$desc"
    else
        bad "$desc"
        echo "     期望: $b"
        echo "     实际: $a"
    fi
}

echo "==================================================================="
echo " 题目5 测试: SFS 简易文件系统"
echo "==================================================================="

# ---------------- 1. 格式化 ----------------
echo
echo "---- [1] 格式化 ----"
rm -f "$IMG"
expect_ok "格式化镜像" ./sfs format "$IMG"
ls -l "$IMG" | sed 's/^/  /'
expect_ok "格式化后一致性检查" ./sfs fsck "$IMG"

# ---------------- 2. 基本操作 ----------------
echo
echo "---- [2] 基本文件操作 (创建/写入/读取/删除) ----"
expect_ok "创建空文件 hello.txt" ./sfs touch "$IMG" hello.txt
expect_eq "空文件大小为 0" \
    "$(./sfs stat "$IMG" hello.txt | grep '大小' | sed 's/.*: *//; s/ 字节//')" "0"

# 用 printf 而不是 echo: echo 会附加换行符, 导致内容比对不相等
printf '%s' "Hello SFS File System" | ./sfs write "$IMG" hello.txt > /dev/null 2>&1
CONTENT=$(./sfs cat "$IMG" hello.txt)
expect_eq "读取内容正确" "$CONTENT" "Hello SFS File System"

printf '%s' "追加第二行" | ./sfs write "$IMG" hello.txt -a > /dev/null 2>&1
CONTENT=$(./sfs cat "$IMG" hello.txt)
expect_eq "追加写入正确" "$CONTENT" "Hello SFS File System追加第二行"

printf '%s' "覆盖写入" | ./sfs write "$IMG" hello.txt > /dev/null 2>&1
CONTENT=$(./sfs cat "$IMG" hello.txt)
expect_eq "覆盖写入正确" "$CONTENT" "覆盖写入"

expect_ok "列目录" ./sfs ls "$IMG"
expect_ok "查看元数据" ./sfs stat "$IMG" hello.txt
expect_ok "空间使用情况" ./sfs df "$IMG"

# ---------------- 3. 多个文件 ----------------
echo
echo "---- [3] 多文件管理 ----"
for i in 1 2 3 4 5; do
    ./sfs touch "$IMG" "file$i.txt" > /dev/null 2>&1
    echo "content of file $i" | ./sfs write "$IMG" "file$i.txt" > /dev/null 2>&1
done
expect_eq "目录中有 6 个文件" \
    "$(./sfs ls "$IMG" | tail -1 | sed 's/[^0-9]*\([0-9]*\).*/\1/')" "6"
expect_ok "多文件一致性检查" ./sfs fsck "$IMG"

# ---------------- 4. 大文件 (跨直接块 + 间接块) ----------------
echo
echo "---- [4] 大文件读写 (测试直接块与一级间接块) ----"
# 100KB 数据: 超过 10 个直接块 (40KB), 需要用到间接块
dd if=/dev/urandom of="$OUT/big.bin" bs=1024 count=100 status=none
expect_ok "写入 100KB 文件" ./sfs write "$IMG" big.bin "$OUT/big.bin"
./sfs cat "$IMG" big.bin > "$OUT/big_out.bin" 2>/dev/null
MD5_IN=$(md5sum "$OUT/big.bin" | awk '{print $1}')
MD5_OUT=$(md5sum "$OUT/big_out.bin" | awk '{print $1}')
expect_eq "大文件内容一致 (md5=$MD5_IN)" "$MD5_OUT" "$MD5_IN"
expect_ok "大文件一致性检查" ./sfs fsck "$IMG"

# 更大: 2MB
dd if=/dev/urandom of="$OUT/huge.bin" bs=1024 count=2048 status=none
./sfs write "$IMG" huge.bin "$OUT/huge.bin" > /dev/null 2>&1
./sfs cat "$IMG" huge.bin > "$OUT/huge_out.bin" 2>/dev/null
expect_eq "2MB 文件内容一致" \
    "$(md5sum "$OUT/huge_out.bin" | awk '{print $1}')" \
    "$(md5sum "$OUT/huge.bin" | awk '{print $1}')"
expect_ok "2MB 文件一致性检查" ./sfs fsck "$IMG"

# ---------------- 5. 删除与空间回收 ----------------
echo
echo "---- [5] 删除文件与空间回收 ----"
BEFORE=$(./sfs df "$IMG" | grep '空闲块数' | sed 's/.*: *//')
./sfs rm "$IMG" huge.bin > /dev/null 2>&1
AFTER=$(./sfs df "$IMG" | grep '空闲块数' | sed 's/.*: *//')
if [ "$AFTER" -gt "$BEFORE" ]; then
    ok "删除后空闲块数增加 ($BEFORE -> $AFTER), 数据块已回收"
else
    bad "删除后空闲块数未增加 ($BEFORE -> $AFTER)"
fi
expect_ok "删除后一致性检查" ./sfs fsck "$IMG"

# ---------------- 6. 异常情况处理 ----------------
echo
echo "---- [6] 异常情况处理 ----"
expect_fail "创建已存在的文件应失败 (EEXIST)" \
    ./sfs touch "$IMG" hello.txt
expect_fail "读取不存在的文件应失败 (ENOENT)" \
    ./sfs cat "$IMG" no_such_file.txt
expect_fail "删除不存在的文件应失败 (ENOENT)" \
    ./sfs rm "$IMG" no_such_file.txt
expect_fail "查看不存在文件的元数据应失败" \
    ./sfs stat "$IMG" no_such_file.txt
expect_fail "文件名含 '/' 应失败 (EINVAL)" \
    ./sfs touch "$IMG" "a/b.txt"
expect_fail "文件名过长应失败 (EINVAL)" \
    ./sfs touch "$IMG" "this_is_a_very_very_long_file_name_exceeding_limit"
expect_fail "文件名为 . 应失败" \
    ./sfs touch "$IMG" "."
touch "$OUT/not_formatted.img"
expect_fail "打开未格式化镜像应失败" ./sfs ls "$OUT/not_formatted.img"

# ---------------- 7. 目录项写满 ----------------
echo
echo "---- [7] 目录项容量上限 (根目录最多 128 项) ----"
rm -f "$OUT/full.img"
./sfs format "$OUT/full.img" > /dev/null 2>&1
CREATED=0
for i in $(seq 1 130); do
    if ./sfs touch "$OUT/full.img" "f$i" > /dev/null 2>&1; then
        CREATED=$((CREATED+1))
    else
        break
    fi
done
echo "  实际创建 $CREATED 个文件 (上限应为 127，根目录占用 inode 0)"
if [ "$CREATED" -eq 127 ]; then
    ok "目录项上限正确 (创建到 $CREATED 个后拒绝)"
else
    bad "目录项上限异常 (创建了 $CREATED 个)"
fi

# ---------------- 8. 磁盘写满 ----------------
echo
echo "---- [8] 磁盘空间耗尽处理 ----"
rm -f "$OUT/full2.img"
./sfs format "$OUT/full2.img" > /dev/null 2>&1
# 16MB 镜像, 数据区约 4090 块 = 15.9MB, 单文件上限约 4.1MB
# 连续写入多个大文件直到空间不足
i=0
while [ $i -lt 10 ]; do
    if dd if=/dev/urandom of="$OUT/fill.bin" bs=1024 count=4000 status=none 2>/dev/null && \
       ./sfs write "$OUT/full2.img" "big$i" "$OUT/fill.bin" > /dev/null 2>&1; then
        i=$((i+1))
    else
        echo "  第 $i 个大文件写入失败 (预期: 空间不足)"
        break
    fi
done
if [ $i -eq 4 ]; then
    ok "空间耗尽时正确报错 (成功写入 $i 个 4MB 文件后拒绝)"
else
    bad "写满结果不符合预期"
fi
./sfs fsck "$OUT/full2.img" > "$OUT/fsck_full.log" 2>&1
if grep -q "文件系统一致" "$OUT/fsck_full.log"; then
    ok "空间耗尽后文件系统仍保持一致"
else
    bad "空间耗尽后文件系统不一致"
    sed 's/^/     /' "$OUT/fsck_full.log" | head -15
fi

# ---------------- 9. 最终一致性 ----------------
echo
echo "---- [9] 最终一致性检查 ----"
expect_ok "主镜像 fsck" ./sfs fsck "$IMG"

# ---------------- 汇总 ----------------
echo
echo "==================================================================="
echo " 测试汇总: 通过 $PASS 项, 失败 $FAIL 项"
echo " 临时镜像将在退出时清理"
echo
echo " 报告要点 (题目要求 4): 文件操作与底层存储结构的关系"
echo "   创建: inode位图分配 + inode表初始化 + 目录块追加目录项"
echo "   写入: 数据块位图分配 + 直接块/间接块索引 + inode.size 更新"
echo "   读取: 目录块查inode号 -> inode表取块列表 -> 读数据块"
echo "   删除: 释放数据块与间接块 + 清inode位图 + 清目录项"
echo "   fsck: 校验 位图 <-> inode引用 <-> 目录项 三者一致性"
echo "==================================================================="

[ "$FAIL" -eq 0 ] || exit 1
