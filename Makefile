KDIR ?= /lib/modules/$(shell uname -r)/build
.PHONY: all modules clean
all: modules
	$(MAKE) -C task2
modules:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/task4 modules
	$(MAKE) -C $(KDIR) M=$(CURDIR)/task6 modules
clean:
	$(MAKE) -C task2 clean
	$(MAKE) -C $(KDIR) M=$(CURDIR)/task4 clean
	$(MAKE) -C $(KDIR) M=$(CURDIR)/task6 clean
