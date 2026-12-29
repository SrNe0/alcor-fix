# Compilacion manual (sin DKMS):  make   |   make clean
# DKMS no usa este Makefile: llama a kbuild con dkms.conf (MAKE[0]) y lee Kbuild.
KDIR ?= /usr/lib/modules/$(shell uname -r)/build

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
