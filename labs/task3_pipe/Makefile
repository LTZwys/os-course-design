# 题目3: 基于字符设备的内核管道通信
# -------------------------------------------------------------------
# make          编译内核模块 + 用户态程序
# make kmod     只编译内核模块
# make test     功能测试 + 阻塞 I/O 验证 (需要 root)
# make bench-run RTT / 吞吐量基准测试 (需要 root, 需先加载模块)
# make clean
#
# 指定内核树:  make kmod KDIR=/path/to/已prepare的内核树

ccflags-y += -I$(src)/include
obj-m += kpipe.o
kpipe-y := kernel/kpipe.o

KDIR   ?= /lib/modules/$(shell uname -r)/build
PWD    := $(shell pwd)
CC     ?= gcc
CFLAGS ?= -O2 -Wall -Wextra

USER_BINS := writer reader bench kpipe_ext

.PHONY: all user kmod test bench bench-run ext clean help check-kdir

# -------------------------------------------------------------------
# 重要: all 必须是本文件里第一个 target。
#   - make 的默认目标是"第一个定义的 target", check-kdir 若写在 all 之前,
#     裸跑 make 只会做自检而不编译;
#   - 也不能用 .DEFAULT_GOAL := all —— Kbuild 构建外部模块时会再次读取
#     本 Makefile, 会被带进递归。
# -------------------------------------------------------------------
all: user kmod

user: $(USER_BINS)

writer: user/writer.c include/kpipe.h
	$(CC) $(CFLAGS) -Iinclude -o $@ $<

reader: user/reader.c include/kpipe.h
	$(CC) $(CFLAGS) -Iinclude -o $@ $<

bench: benchmarks/bench.c include/kpipe.h
	$(CC) $(CFLAGS) -Iinclude -o $@ $<

# ---- 扩展功能验证程序: 运行时扩容 + 唤醒水位线 (题目3 扩展) ----
# 依赖 include/kpipe.h 里新增的 KPIPE_IOC_SET_SIZE / SET_WMARK / GET_WMARK,
# 因此必须与本目录的 include/kpipe.h 一起编译。
kpipe_ext: tests/kpipe_ext.c include/kpipe.h
	$(CC) $(CFLAGS) -Iinclude -o $@ $<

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
	bash run_test.sh

# ---- 扩展功能验证: 运行时扩容 + 水位线 (需 root 与已加载的模块) ----
# 独立目标, 不加入默认 all, 也不影响 test / bench-run 流程。
ext: kpipe_ext
	sudo ./kpipe_ext

clean:
	rm -f $(USER_BINS)
	-$(MAKE) -C $(KDIR) M=$(PWD) clean

help:
	@echo "make           编译全部"
	@echo "make test      功能测试 + 阻塞 I/O 验证 (需 root)"
	@echo "make bench-run RTT / 吞吐量基准测试 (需 root)"
	@echo "make ext       扩容 + 水位线验证 (扩展, 需 root)"
	@echo "make clean     清理"
