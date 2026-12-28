CFLAGS := -O2 -Wall -Wextra
all: loader bench

vmlinux.h:
	bpftool btf dump file /sys/kernel/btf/vmlinux format c > $@.tmp && mv $@.tmp $@

slice.bpf.o: slice.bpf.c vmlinux.h
	clang -g -O2 -target bpf -D__TARGET_ARCH_x86 -c $< -o $@

slice.skel.h: slice.bpf.o
	bpftool gen skeleton $< > $@.tmp && mv $@.tmp $@

loader: loader.c slice.skel.h
	$(CC) $(CFLAGS) $< -lbpf -lelf -lz -o $@

bench: bench.c
	$(CC) $(CFLAGS) $< -o $@

clean:
	rm -f loader bench vmlinux.h slice.bpf.o slice.skel.h
.PHONY: all clean
