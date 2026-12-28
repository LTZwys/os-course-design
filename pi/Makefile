all: trial

vmlinux.h:
	bpftool btf dump file /sys/kernel/btf/vmlinux format c > $@.tmp && mv $@.tmp $@

watch.bpf.o: watch.bpf.c event.h vmlinux.h
	clang -g -O2 -Wno-missing-declarations -target bpf -D__TARGET_ARCH_x86 -c $< -o $@

watch.skel.h: watch.bpf.o
	bpftool gen skeleton $< > $@.tmp && mv $@.tmp $@

trial: trial.c watch.skel.h event.h
	gcc -O2 -Wall -Wextra -pthread $< -lbpf -lelf -lz -o $@

clean:
	rm -f watch.bpf.o watch.skel.h vmlinux.h trial
.PHONY: all clean
