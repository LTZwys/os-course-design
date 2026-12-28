all: experiment
vmlinux.h:
	bpftool btf dump file /sys/kernel/btf/vmlinux format c > $@.tmp && mv $@.tmp $@

watch.bpf.o: ../pi/watch.bpf.c ../pi/event.h vmlinux.h
	clang -O2 -g -target bpf -D__TARGET_ARCH_x86 -DWATCH_COUNT=7 -Wno-missing-declarations -I. -c $< -o $@

policy.bpf.o: policy.bpf.c vmlinux.h
	clang -O2 -g -target bpf -D__TARGET_ARCH_x86 -Wno-missing-declarations -c $< -o $@

%.skel.h: %.bpf.o
	bpftool gen skeleton $< > $@.tmp && mv $@.tmp $@

experiment: experiment.c watch.skel.h policy.skel.h
	gcc -O2 -Wall -Wextra -pthread $< -lbpf -lelf -lz -o $@

clean:
	rm -f experiment vmlinux.h watch.bpf.o policy.bpf.o watch.skel.h policy.skel.h
.PHONY: all clean
