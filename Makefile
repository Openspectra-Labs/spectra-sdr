# Spectra SDR — Build & test targets

PYTHON   ?= python3
TARGET   ?= spectra_target_v2.py
DEVICE   ?= xc7a50t
# The 50T builds in build/spectra_platform, other devices in build/spectra_platform_<device>.
BUILD_DIR = build/spectra_platform$(if $(filter-out xc7a50t,$(DEVICE)),_$(DEVICE))
BIT_FILE  = $(BUILD_DIR)/gateware/spectra_platform.bit
BIN_FILE  = $(BUILD_DIR)/gateware/spectra_platform.bin
CSR_CSV   = $(BUILD_DIR)/csr.csv

.PHONY: build headers load validate validate-jtag usb-verilog driver driver-install soapysdr soapysdr-install deps clean help

help:
	@echo "Spectra SDR build targets (add DEVICE=xc7a25t or xc7a35t for a smaller FPGA):"
	@echo ""
	@echo "  Gateware:"
	@echo "    make build         — synthesize bitstream (requires Vivado)"
	@echo "    make headers       — generate driver source + CSR headers (no Vivado)"
	@echo "    make load          — load bitstream via JTAG"
	@echo "    make usb-verilog   — regenerate usb_iq_device.v (requires amaranth+luna)"
	@echo ""
	@echo "  Validation:"
	@echo "    make validate      — run hardware validation (finds PCIe/USB, no driver needed)"
	@echo "    make validate-jtag — run hardware validation (JTAG)"
	@echo ""
	@echo "  Host software:"
	@echo "    make driver        — build kernel module in build/driver/"
	@echo "    make driver-install — build + install kernel module"
	@echo "    make soapysdr      — build + install SoapySDR plugin"
	@echo ""
	@echo "  Setup:"
	@echo "    make deps          — clone external dependencies"
	@echo "    make clean         — remove build artifacts"

build:
	$(PYTHON) $(TARGET) --device $(DEVICE) --build

headers:
	$(PYTHON) $(TARGET) --device $(DEVICE)

load:
	$(PYTHON) $(TARGET) --device $(DEVICE) --load

validate:
	sudo $(PYTHON) validate_sdr.py

validate-jtag:
	$(PYTHON) validate_sdr.py --transport jtag --csr-csv $(CSR_CSV)

usb-verilog:
	$(PYTHON) usb_iq_device.py

driver:
	$(MAKE) -C software/kernel BUILD_SW_DIR=$(abspath $(BUILD_DIR))/software

driver-install: driver
	sudo $(MAKE) -C software/kernel install

soapysdr:
	cmake -S software/soapysdr -B build/soapysdr
	$(MAKE) -C build/soapysdr

soapysdr-install: soapysdr
	sudo $(MAKE) -C build/soapysdr install
	sudo udevadm control --reload-rules && sudo udevadm trigger

deps:
	bash setup_deps.sh

clean:
	rm -rf build/
	$(MAKE) -C software/kernel clean 2>/dev/null || true
