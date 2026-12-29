# 题目1: Linux 内存使用信息统计
# -------------------------------------------------------------------
# make          编译用户态程序 (memstat / memtest) + 内核模块
# make user     只编译用户态
# make kmod     只编译内核模块 (需要 linux-headers-$(uname -r))
# make run      一键跑分阶段实验
# make clean
#
# 指定内核树:  make kmod KDIR=/path/to/已prepare的内核树

obj-m += memstat_kmod.o
memstat_kmod-y := kernel/memstat_kmod.o

KDIR   ?= /lib/modules/$(shell uname -r)/build
PWD    := $(shell pwd)
CC     ?= gcc
CFLAGS ?= -O2 -Wall -Wextra

USER_BINS := memstat memtest procstat

.PHONY: all user kmod run clean help check-kdir bpf top

# -------------------------------------------------------------------
# 重要: all 必须是本文件里第一个 target。
#   - make 的默认目标是"第一个定义的 target", check-kdir 若写在 all 之前,
#     裸跑 make 只会做自检而不编译;
#   - 也不能用 .DEFAULT_GOAL := all —— Kbuild 构建外部模块时会再次读取
#     本 Makefile, 会被带进递归。
# -------------------------------------------------------------------
all: user kmod

user: $(USER_BINS)

memstat: user/memstat.c
	$(CC) $(CFLAGS) -I. -o $@ $<

memtest: benchmarks/memtest.c
	$(CC) $(CFLAGS) -I. -o $@ $<

# ---- 进程内存归因 Top-N (题目1 扩展, 纯用户态, 无额外依赖) ----
procstat: user/procstat.c
	$(CC) $(CFLAGS) -I. -o $@ $<

# ---- eBPF 缺页延迟直方图 (题目1 扩展, 可选; 需 clang/bpftool/libbpf) ----
# 依赖链: vmlinux.h -> pfhist.bpf.o -> pfhist.bpf.skel.h -> pfhist
# 这些是生成物, 不纳入版本控制 (见 .gitignore), 首次构建自动生成。
CLANG   ?= clang
BPFTOOL ?= bpftool
BPF_CFLAGS := -g -O2 -target bpf -D__TARGET_ARCH_x86
PFHIST_BINS := pfhist

vmlinux.h:
	@echo "  BTF     $@"
	@$(BPFTOOL) btf dump file /sys/kernel/btf/vmlinux format c > $@ 2>/dev/null || \
		{ echo "[错误] 无法生成 vmlinux.h: 需要 root 且内核开启 CONFIG_DEBUG_INFO_BTF"; \
		  echo "       试: sudo make bpf"; exit 1; }

pfhist.bpf.o: bpf/pfhist.bpf.c vmlinux.h
	@echo "  CLANG   $@"
	@$(CLANG) -I. $(BPF_CFLAGS) -c $< -o $@

pfhist.bpf.skel.h: pfhist.bpf.o
	@echo "  GEN     $@"
	@$(BPFTOOL) gen skeleton $< > $@

pfhist: user/pfhist.c pfhist.bpf.skel.h
	@echo "  CC      $@"
	@$(CC) $(CFLAGS) -I. -o $@ user/pfhist.c -lbpf -lelf -lz

kmod: check-kdir
	$(MAKE) -C $(KDIR) M=$(PWD) modules

# ---- 构建前自检: KDIR 必须是"已 prepare"的内核构建树 ----
# 若树里没有 include/config/auto.conf, 内核 Makefile 读不到 CONFIG_MODULES,
# modules 目标压根不存在, 报错会是 "没有规则可制作目标 modules"。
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

run: user
	bash run.sh

# ---- 扩展功能入口 ----
# 进程内存归因: 扫描 /proc/<pid>/status, 按 VmRSS 降序输出 Top-N
top: procstat
	./procstat -n 10

# eBPF 缺页延迟直方图: 需 clang / bpftool / libbpf-dev, 部分步骤要 root
bpf: $(PFHIST_BINS)

clean:
	rm -f $(USER_BINS) $(PFHIST_BINS)
	rm -f pfhist.bpf.o pfhist.bpf.skel.h vmlinux.h
	-$(MAKE) -C $(KDIR) M=$(PWD) clean

help:
	@echo "make        编译全部"
	@echo "make user   只编译用户态程序"
	@echo "make kmod   只编译内核模块"
	@echo "make run    运行分阶段内存实验"
	@echo "make top    进程内存归因 Top 10 (扩展)"
	@echo "make bpf    eBPF 缺页延迟直方图 (扩展, 需 clang/bpftool/libbpf)"
	@echo "make clean  清理"
	@echo ""
	@echo "指定内核树: make kmod KDIR=/path/to/已prepare的内核树"
