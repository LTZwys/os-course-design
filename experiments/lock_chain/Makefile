all: experiment
WATCH_COUNT := 7
include ../../common/bpf/watch.mk

policy.bpf.o: bpf/policy.bpf.c vmlinux.h
	clang -I. -O2 -g -target bpf -D__TARGET_ARCH_x86 -Wno-missing-declarations -c $< -o $@

policy.skel.h: policy.bpf.o
	bpftool gen skeleton $< > $@.tmp && mv $@.tmp $@

experiment: user/experiment.c watch.skel.h policy.skel.h ../../common/bpf/event.h
	gcc -I. -I../../common/bpf -O2 -Wall -Wextra -pthread $< -lbpf -lelf -lz -o $@

clean:
	rm -f experiment vmlinux.h watch.bpf.o policy.bpf.o watch.skel.h policy.skel.h
.PHONY: all clean
