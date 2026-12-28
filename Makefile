KDIR ?= /lib/modules/$(shell uname -r)/build
.PHONY: all modules clean
all: modules
	$(MAKE) -C task1 user
	$(MAKE) -C task3 user
	$(MAKE) -C task5
	$(MAKE) -C task2
modules:
	$(MAKE) -C task1 kmod KDIR=$(KDIR)
	$(MAKE) -C task3 kmod KDIR=$(KDIR)
	$(MAKE) -C $(KDIR) M=$(CURDIR)/task4 modules
	$(MAKE) -C $(KDIR) M=$(CURDIR)/task6 modules
clean:
	$(MAKE) -C chain clean
	$(MAKE) -C pi clean
	$(MAKE) -C task1 clean
	$(MAKE) -C task3 clean
	$(MAKE) -C task5 clean
	$(MAKE) -C task2 clean
	$(MAKE) -C $(KDIR) M=$(CURDIR)/task4 clean
	$(MAKE) -C $(KDIR) M=$(CURDIR)/task6 clean
