# Makefile — 在 DDK 容器内：make / make -j
# 容器自带 KERNEL_SRC / ARCH / CROSS_COMPILE / LLVM=1
#
# 本地（非 DDK 环境）用法:
#   make KERNEL_SRC=/path/to/gki-tree

KERNEL_SRC ?= /opt/ddk/kdir/android16-6.12
ARCH       ?= arm64
MODULE_NAME := gki_memdrv

PWD := $(shell pwd)

all:
	@echo "[*] KERNEL_SRC=$(KERNEL_SRC)"
	@test -d "$(KERNEL_SRC)" || (echo "!! KERNEL_SRC 不存在"; exit 1)
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) ARCH=$(ARCH) LLVM=1 LLVM_IAS=1 \
		modules

clean:
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) clean 2>/dev/null || rm -f *.o *.ko *.mod *.mod.c modules.order Module.symvers

install_kmi:
	@echo "target KMI: $(shell cat $(KERNEL_SRC)/include/config/kernel.release 2>/dev/null)"

.PHONY: all clean install_kmi
