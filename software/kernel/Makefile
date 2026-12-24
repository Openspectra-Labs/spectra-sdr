# Spectra SDR — Linux kernel module
#
# LiteX generates the driver source and register headers in
# build/spectra_platform*/software/kernel/ ("make headers" from the repo root).
# This Makefile copies them to build/driver/, renames the device from litepcie
# to spectra, and builds spectra.ko there. build/ is not tracked by git.
#
# A module only loads on the kernel version it was built for. To build for
# another one: make KERNEL_PATH=/path/to/linux-headers
#
# ARM boards: easiest is to run this on the board itself. To cross-compile for
# one from a PC (output goes to build/driver-arm64/ or build/driver-arm/):
#   make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-   KERNEL_PATH=/path/to/headers
#   make ARCH=arm   CROSS_COMPILE=arm-linux-gnueabihf- KERNEL_PATH=/path/to/headers
# If it can't find a compiler such as aarch64-linux-gnu-gcc-12, name yours:
#   CC=aarch64-linux-gnu-gcc

KERNEL_PATH ?= /lib/modules/$(shell uname -r)/build

ROOT         := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../..)
BUILD_SW_DIR ?= $(ROOT)/build/spectra_platform/software
DRIVER_DIR   ?= $(ROOT)/build/driver$(if $(ARCH),-$(ARCH))
SRC_DIR       = $(BUILD_SW_DIR)/kernel

all: prepare
	$(MAKE) -C $(KERNEL_PATH) M=$(DRIVER_DIR) modules
	@echo "Built $(DRIVER_DIR)/spectra.ko"

prepare:
	@grep -qs DMA_CHANNELS $(SRC_DIR)/soc.h || { \
		echo "ERROR: no up-to-date driver source in $(SRC_DIR)"; \
		echo "Run 'make headers' from the repo root first (Vivado not needed)."; \
		exit 1; }
	@test -d $(KERNEL_PATH) || { \
		echo "ERROR: kernel headers not found at $(KERNEL_PATH)"; \
		echo "On Ubuntu/Debian: sudo apt install linux-headers-\$$(uname -r)"; \
		exit 1; }
	mkdir -p $(DRIVER_DIR)
	cp $(SRC_DIR)/*.h $(DRIVER_DIR)/
# Changes made to the generated main.c:
#  - device node renamed to spectra%d
#  - ARM: map DMA buffers with dma_mmap_coherent() like on x86. The generated ARM
#    code maps them cached, which returns stale samples on boards whose PCIe is
#    not cache coherent (e.g. Raspberry Pi CM4).
#  - "addr >> 32" is undefined where DMA addresses are 32 bits (32-bit ARM)
	sed -e 's/#define LITEPCIE_NAME.*/#define LITEPCIE_NAME "spectra"/' \
	    -e 's/"litepcie%d"/"spectra%d"/' \
	    -e '/^static int litepcie_mmap/,/^}/s/#if defined(__arm__) || defined(__aarch64__)/#if 0/' \
	    -e 's/(\(dmachan->[a-z]*_handle\[i\]\) >> 32) & 0xffffffff/upper_32_bits(\1)/' \
	    $(SRC_DIR)/main.c > $(DRIVER_DIR)/main.c
	@grep -q '"spectra%d"' $(DRIVER_DIR)/main.c && \
	 test $$(grep -c '^#if 0$$' $(DRIVER_DIR)/main.c) -eq 2 && \
	 test $$(grep -c upper_32_bits $(DRIVER_DIR)/main.c) -eq 2 || { \
		echo "ERROR: LiteX's main.c has changed, update the edits in this Makefile"; exit 1; }
	printf 'obj-m = spectra.o\nspectra-objs = main.o\n' > $(DRIVER_DIR)/Makefile

install:
	$(MAKE) -C $(KERNEL_PATH) M=$(DRIVER_DIR) modules_install
	echo spectra > /etc/modules-load.d/spectra.conf
	echo 'KERNEL=="spectra*", MODE="0666"' > /etc/udev/rules.d/99-spectra.rules
	depmod -a
	udevadm control --reload-rules
	modprobe spectra

uninstall:
	rmmod spectra || true
	rm -f /lib/modules/$(shell uname -r)/updates/spectra.ko*
	rm -f /etc/modules-load.d/spectra.conf
	rm -f /etc/udev/rules.d/99-spectra.rules
	depmod -a

clean:
	rm -rf $(DRIVER_DIR)

.PHONY: all prepare clean install uninstall
