KDIR ?= /lib/modules/$(shell uname -r)/build
LAB1 := labs/task1_memory
LAB2 := labs/task2_scheduler
LAB3 := labs/task3_pipe
LAB4 := labs/task4_locks
LAB5 := labs/task5_filesystem
LAB6 := labs/task6_ramdisk
.PHONY: all modules clean
all: modules
	$(MAKE) -C $(LAB1) user
	$(MAKE) -C $(LAB3) user
	$(MAKE) -C $(LAB5)
	$(MAKE) -C $(LAB2)
modules:
	$(MAKE) -C $(LAB1) kmod KDIR=$(KDIR)
	$(MAKE) -C $(LAB3) kmod KDIR=$(KDIR)
	$(MAKE) -C $(KDIR) M=$(CURDIR)/$(LAB4) modules
	$(MAKE) -C $(KDIR) M=$(CURDIR)/$(LAB6) modules
clean:
	$(MAKE) -C experiments/lock_chain clean
	$(MAKE) -C experiments/priority_inheritance clean
	$(MAKE) -C common/bpf clean
	$(MAKE) -C $(LAB1) clean
	$(MAKE) -C $(LAB3) clean
	$(MAKE) -C $(LAB5) clean
	$(MAKE) -C $(LAB2) clean
	$(MAKE) -C $(KDIR) M=$(CURDIR)/$(LAB4) clean
	$(MAKE) -C $(KDIR) M=$(CURDIR)/$(LAB6) clean
