# Each consumer builds its own skeleton with the required thread count.
WATCH_DIR := $(dir $(lastword $(MAKEFILE_LIST)))
WATCH_COUNT ?= 3

vmlinux.h:
	bpftool btf dump file /sys/kernel/btf/vmlinux format c > $@.tmp && mv $@.tmp $@

watch.bpf.o: $(WATCH_DIR)watch.bpf.c $(WATCH_DIR)event.h vmlinux.h $(WATCH_DIR)watch.mk Makefile
	clang -I. -O2 -g -target bpf -D__TARGET_ARCH_x86 -DWATCH_COUNT=$(WATCH_COUNT) -Wno-missing-declarations -c $< -o $@

watch.skel.h: watch.bpf.o
	bpftool gen skeleton $< > $@.tmp && mv $@.tmp $@
