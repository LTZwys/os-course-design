# 题目3: 基于字符设备的内核管道通信
# -------------------------------------------------------------------
# make          编译内核模块 + 用户态程序
# make kmod     只编译内核模块
# make test     功能测试 + 阻塞 I/O 验证 (需要 root)
# make bench-run RTT / 吞吐量基准测试 (需要 root, 需先加载模块)
# make clean
#
# 指定内核树:  make kmod KDIR=/path/to/已prepare的内核树

obj-m += kpipe.o

KDIR   ?= /lib/modules/$(shell uname -r)/build
PWD    := $(shell pwd)
CC     ?= gcc
CFLAGS ?= -O2 -Wall -Wextra

USER_BINS := writer reader bench

.PHONY: all user kmod test bench bench-run clean help check-kdir

# -------------------------------------------------------------------
# 重要: all 必须是本文件里第一个 target。
#   - make 的默认目标是"第一个定义的 target", check-kdir 若写在 all 之前,
#     裸跑 make 只会做自检而不编译;
#   - 也不能用 .DEFAULT_GOAL := all —— Kbuild 构建外部模块时会再次读取
#     本 Makefile, 会被带进递归。
# -------------------------------------------------------------------
all: user kmod

user: $(USER_BINS)

writer: writer.c kpipe.h
	$(CC) $(CFLAGS) -o $@ $<

reader: reader.c kpipe.h
	$(CC) $(CFLAGS) -o $@ $<

bench: bench.c kpipe.h
	$(CC) $(CFLAGS) -o $@ $<

kmod: check-kdir
	$(MAKE) -C $(KDIR) M=$(PWD) modules

# ---- 构建前自检: KDIR 必须是"已 prepare"的内核构建树 ----
check-kdir:
	@if [ ! -d "$(KDIR)" ]; then \
		echo "[错误] 内核构建目录不存在: $(KDIR)"; \
		echo "       当前内核 : $$(uname -r)"; \
		echo "       解决 1   : sudo apt install linux-headers-$$(uname -r)"; \
		echo "       解决 2   : make kmod KDIR=/path/to/已prepare的内核树"; \
		exit 1; \
	fi
	@if [ ! -f "$(KDIR)/include/config/auto.conf" ]; then \
		echo "[错误] $(KDIR) 不是已准备好的内核构建树"; \
		echo "       实际路径 : $$(readlink -f $(KDIR))"; \
		echo "       缺少文件 : include/config/auto.conf (内核配置)"; \
		echo "       这会导致 make 报 '没有规则可制作目标 modules'"; \
		echo "       解决 1   : cd $$(readlink -f $(KDIR)) && make olddefconfig && make modules_prepare"; \
		echo "       解决 2   : make kmod KDIR=/path/to/已prepare的内核树"; \
		exit 1; \
	fi
	@echo "[自检通过] 内核构建树: $$(readlink -f $(KDIR))"

test: all
	bash run_test.sh

bench-run: all
	bash run_bench.sh

clean:
	rm -f $(USER_BINS)
	-$(MAKE) -C $(KDIR) M=$(PWD) clean

help:
	@echo "make           编译全部"
	@echo "make test      功能测试 + 阻塞 I/O 验证 (需 root)"
	@echo "make bench-run RTT / 吞吐量基准测试 (需 root)"
	@echo "make clean     清理"
