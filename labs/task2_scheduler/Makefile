CFLAGS := -O2 -Wall -Wextra
all: loader bench

vmlinux.h:
	bpftool btf dump file /sys/kernel/btf/vmlinux format c > $@.tmp && mv $@.tmp $@

slice.bpf.o: bpf/slice.bpf.c vmlinux.h
	clang -I. -g -O2 -target bpf -D__TARGET_ARCH_x86 -c $< -o $@

slice.skel.h: slice.bpf.o
	bpftool gen skeleton $< > $@.tmp && mv $@.tmp $@

loader: user/loader.c slice.skel.h
	$(CC) $(CFLAGS) -I. $< -lbpf -lelf -lz -o $@

bench: benchmarks/bench.c
	$(CC) $(CFLAGS) -I. $< -o $@

clean:
	rm -f loader bench vmlinux.h slice.bpf.o slice.skel.h
.PHONY: all clean
