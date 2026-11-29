# Makefile - run inside DDK container: make / make -j
# container provides KERNEL_SRC / ARCH / CROSS_COMPILE / LLVM=1
#
# local (non-DDK): make KERNEL_SRC=/path/to/gki-tree

KERNEL_SRC ?= /opt/ddk/kdir/android16-6.12
ARCH       ?= arm64
MODULE_NAME := gki_memdrv

PWD := $(shell pwd)

all:
	@echo "[*] KERNEL_SRC=$(KERNEL_SRC)"
	@test -d "$(KERNEL_SRC)" || (echo "!! KERNEL_SRC not found"; exit 1)
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) ARCH=$(ARCH) LLVM=1 LLVM_IAS=1 modules

clean:
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) clean 2>/dev/null || rm -f *.o *.ko *.mod *.mod.c modules.order Module.symvers

.PHONY: all clean
