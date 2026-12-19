# Build out-of-tree de alcor_pci.ko y alcor.ko (modificados, "alcor-fix").
# Uso: make   (usa los headers del kernel en ejecucion)
obj-m += alcor_pci.o alcor.o

KDIR ?= /usr/lib/modules/$(shell uname -r)/build

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
