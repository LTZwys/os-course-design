all: trial

include ../../common/bpf/watch.mk

trial: user/trial.c watch.skel.h ../../common/bpf/event.h
	gcc -I. -I../../common/bpf -O2 -Wall -Wextra -pthread $< -lbpf -lelf -lz -o $@

clean:
	rm -f watch.bpf.o watch.skel.h vmlinux.h trial
.PHONY: all clean
