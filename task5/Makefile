# 题目5: Linux 简易文件系统功能实验
# -------------------------------------------------------------------
# make          编译 sfs
# make test     运行功能测试 + 异常测试 + 一致性检查
# make clean

CC     ?= gcc
CFLAGS ?= -O2 -Wall -Wextra

.PHONY: all test clean help

all: sfs

sfs: sfs.c
	$(CC) $(CFLAGS) -o $@ $<

test: sfs
	bash test.sh

clean:
	rm -f sfs
	rm -rf results

help:
	@echo "make        编译 sfs"
	@echo "make test   运行全部测试 (功能 + 异常 + 一致性)"
	@echo "make clean  清理"
	@echo ""
	@echo "手动使用:"
	@echo "  ./sfs format fs.img"
	@echo "  ./sfs touch  fs.img hello.txt"
	@echo "  echo 'hi' | ./sfs write fs.img hello.txt"
	@echo "  ./sfs cat    fs.img hello.txt"
	@echo "  ./sfs ls     fs.img"
	@echo "  ./sfs fsck   fs.img"
	@echo "  ./sfs shell  fs.img"
