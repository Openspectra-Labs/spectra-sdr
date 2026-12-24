# Spectra SDR — Host Software Stack

The host software provides everything needed to use the Spectra SDR with standard
SDR applications (GQRX, SDRangel, CubicSDR, GNU Radio).

> The kernel module builds, and the SoapySDR plugin works with GNU Radio against a
> simulated board. Neither has been tested on real hardware yet.

## Architecture

```
SDR Applications (GQRX, SDRangel, GNU Radio)
       |
  SoapySDR API
       |
  SoapySpectra plugin          (software/soapysdr/)
  |-- AD9361 no-OS driver      (Analog Devices, from LiteX-M2SDR)
  |
  |-- PCIe: spectra.ko         (software/kernel/)
  '-- USB:  libusb             (no kernel module)
       |
  FPGA
```

## Prerequisites

```bash
sudo apt install build-essential linux-headers-$(uname -r) \
    cmake libsoapysdr-dev soapysdr-tools libusb-1.0-0-dev
```

## Build order

### 1. Generate the headers

The LiteX build generates CSR headers needed by the kernel module and libraries:

```bash
# From repo root (add DEVICE=xc7a25t for a 25T board). Vivado not needed.
make headers
```

This produces `build/spectra_platform/software/` with generated headers (`csr.h`,
`config.h`, `soc.h`, `mem.h`) and kernel module source.

### 2. Kernel module

```bash
# From repo root. Builds build/driver/spectra.ko
make driver

# Install, load now, and load on every boot
make driver-install

# Verify
ls /dev/spectra0
```

### 3. SoapySDR plugin

```bash
# From repo root. Doesn't need steps 1 and 2 if you only use USB.
make deps
make soapysdr-install

# Verify SoapySDR sees the device
SoapySDRUtil --find
SoapySDRUtil --probe="driver=spectra"
```

On ARM, run the same commands on the board itself.

## Quick test with GQRX

After installing the SoapySDR plugin (and, for PCIe, the kernel module):

```bash
gqrx
# Select device: "Spectra SDR" from the device list
# Set frequency to 100 MHz (FM broadcast)
# Set sample rate to 30.72 MSPS (PCIe) or 5 MSPS (USB)
# Set gain to 40 dB
# Click play
```

## Dependencies

The SoapySDR plugin needs libsoapysdr, libusb and the Analog Devices AD9361 no-OS
driver. `setup_deps.sh` fetches the last one with LiteX-M2SDR.
