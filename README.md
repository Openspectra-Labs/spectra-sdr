# Spectra SDR

A software defined radio on a small M.2 card: 2 receive and 2 transmit channels,
70 MHz to 6 GHz. Works with GNU Radio and other SoapySDR apps, over PCIe or USB.

<p align="center">
  <img src="docs/spectra-sdr.png" width="700" alt="Early Spectra SDR concept"/>
  <br/><em>Early concept. The current board is an M.2 3052 (30 x 52 mm).</em>
</p>

| | |
|---|---|
| **Radio** | AD9361, 2 RX + 2 TX, 70 MHz to 6 GHz, 12-bit |
| **Sample rate** | PCIe: up to 61.44 MSPS (30.72 with two channels). USB: about 5 MSPS |
| **FPGA** | Artix-7 50T |
| **Connection** | M.2 Key B slot (PCIe Gen2 x2 and USB 2.0) |
| **Antennas** | 4x U.FL |

> **Status:** the software is tested against a simulated board, not yet on real hardware.

## Getting started

You need Linux (Ubuntu or Debian, PC or ARM) and a board with the bitstream flashed.

**1. Plug in the board**, with the power off. It needs an M.2 **Key B** slot or
adapter; it doesn't fit NVMe (Key M) slots.

**2. Get the software**

```bash
sudo apt install git python3-venv python3-usb build-essential cmake \
    libsoapysdr-dev soapysdr-tools libusb-1.0-0-dev linux-headers-$(uname -r)
git clone https://github.com/iottrends/spectra-sdr.git
cd spectra-sdr
make deps
```

**3. Check the board**

```bash
sudo python3 validate_sdr.py
```

It finds the board on PCIe or USB, tests it, and blinks the LEDs.

**4. Install the PCIe driver** (skip this for USB)

```bash
python3 -m venv venv && source venv/bin/activate
pip install -r requirements.txt
make headers
make driver-install
```

**5. Install the SoapySDR plugin**

```bash
make soapysdr-install
SoapySDRUtil --find
```

Your board should be listed as `driver = spectra`.

## Using it

- **GNU Radio:** use the **Soapy Custom Source** and **Soapy Custom Sink** blocks with
  driver `spectra`.
- **Other SoapySDR apps** (GQRX, SDRangel, CubicSDR): pick **Spectra SDR** from the
  device list. Not tested yet.
- **PCIe or USB:** PCIe is used when its driver is loaded, USB otherwise.
- **Transmit** starts at the lowest power. Raise the TX gain to get a signal.

## Problems?

| Problem | Try |
|---|---|
| Board not found | Reseat the card. Check that the slot or adapter is Key B and connects PCIe or USB |
| No `/dev/spectra0` | `sudo modprobe spectra`, or repeat step 4 |
| USB doesn't work | Flash a bitstream built on or after 2026-12-24 |
| `SoapySDRUtil --find` shows nothing | Repeat step 5. For PCIe, check that `/dev/spectra0` exists |
| No signal | Raise the gain, check the antenna and the frequency |

## More

- [Developer guide](docs/developer_guide.md): build and flash the bitstream, how it works, all `make` commands
- [Design reference](docs/spectra_v2_design.md) and [pin map](docs/pinmap_reference.md)
- [Why Spectra exists](docs/story.md)

## License

BSD-2-Clause
