# Spectra SDR

A compact M.2 3052 Software Defined Radio with 2 TX and 2 RX channels.

<p align="center">
  <img src="docs/spectra-sdr.png" width="800" alt="Early Spectra SDR M.2 2280 concept"/>
  <br/><em>Early M.2 2280 concept. The current board is an M.2 3052 (30 x 52 mm).</em>
</p>

|  |  |
|--|--|
| **FPGA** | Xilinx Artix-7 XC7A50T-2CSG325I (gateware also builds for the pin-compatible XC7A25T / XC7A35T) |
| **RFIC** | Analog Devices AD9361 (2T2R, 70 MHz -- 6 GHz, 12-bit ADC/DAC) |
| **RF connectors** | 4x U.FL (2 TX, 2 RX) |
| **Host interfaces** | PCIe Gen2 x2, USB 2.0 High-Speed (USB3317 ULPI), both on the M.2 connector |
| **Memory** | 8 MB HyperRAM, 16 MB QSPI Flash |
| **Clock** | 40 MHz TCXO (2.5 ppm) |
| **JTAG** | 2x3 header, 1.27 mm pitch |
| **Form factor** | M.2 3052 (Key B) |

---

## The story behind Spectra

This project started with a simple problem: **I needed a 10 Mbps data link
for a UAV, over 1 km, and nothing off the shelf worked.**

I started where most people start — looking for a single chip that could
solve it. The NRF24L01 tops out at 2 Mbps. TI's CC1200 and CC2652 are
great for IoT but nowhere near 10 Mbps range. SX1280 gives you LoRa at
long range, but the throughput isn't there. Every chip I found was either
fast-but-short-range or long-range-but-slow.

So I looked at what the industry actually uses on drones. Herelink — 
proprietary, expensive, locked down. Doodle Labs — military-grade mesh
radios, way out of hobbyist budget. Then I found the open-source side:
OpenHD, OpenIPC — clever projects, but when you dig into their RF layer,
most of them are running hacked Wi-Fi chipsets with privileged register
access, operating outside their intended bands. Fragile, legally grey,
and fundamentally limited by what the Wi-Fi firmware allows.

That sent me down a different rabbit hole. I started reading about OFDM
waveform design, studied the PlutoSDR and Analog Devices' ADALM-PLUTO
implementation, went through the Charon SDR architecture, and found
research papers from projects like Neptune and TruFlight on custom UAV
data links. The conclusion was clear: **if you want a reliable, high-
throughput wireless link with custom waveforms, you need an SDR.** Not
a Wi-Fi chip. Not a LoRa module. A real software-defined radio with an
FPGA and a wideband transceiver.

### The problem with existing SDRs

Once I knew I needed an SDR, I tried to fit one into a UAV stack. It
didn't go well.

**PlutoSDR** — great for learning, but USB-only, limited bandwidth, and
the Zynq 7010 doesn't leave much room for custom DSP after the AD9361
driver takes its share.

**USRP B210** — fantastic radio, but it's the size of a paperback book,
draws 6W, and costs \$1,500. Not something you strap to a 250mm quad.

**LimeSDR Mini** — closer, but the LMS7002M has different trade-offs
than the AD936x family, and the USB 3.0 interface was flaky in my tests.

**BladeRF** — solid board, but again, too large, and I wanted PCIe.

Every board I looked at had the same problem: **they were designed as
bench-top development tools, not as embedded subsystems.** I didn't
need BNC connectors, metal enclosures, and bench power supplies. I needed
something that fits inside a UAV frame, draws minimal power, and connects
directly to a companion computer over PCIe.

And then there was the PCB design problem. I'm not an RF engineer. I
didn't want to route a 6-layer board with impedance-controlled LVDS
pairs and a Zynq BGA from scratch. I needed a simpler path.

### The M.2 idea

The breakthrough was realizing that the M.2 form factor solves almost
every problem at once:

- **30 x 52 mm** — small enough for a drone or an embedded system
- **PCIe built in** — Gen2 x2 gives 8 Gbps, enough for full-rate 2x2 MIMO
- **Power from the slot** — 3.3V from the connector, no external supply
- **PCIe and USB on one connector** — Key B carries both, in the same slot
  type used for cellular modem cards

Pair that with the AD9361 (same transceiver family as the PlutoSDR and USRP,
2x2, 70 MHz to 6 GHz, 56 MHz bandwidth, full duplex) on an Artix-7 FPGA,
and you have a serious SDR in the footprint of a modem card.

### Design philosophy

**Small FPGA, on purpose.** The Artix-7 50T has 32,600 LUTs. That's
enough for PCIe DMA, USB streaming, the AD9361 LVDS PHY, 8 MB HyperRAM,
and still leaves about 80% of the LUTs, half the block RAM and every DSP
slice free for custom DSP — OFDM modulators,
FEC encoders, whatever your application needs. A bigger FPGA means more
cost, more power, and more heat. For a UAV, watts matter. Future variants
(Spectra 100T, Spectra 200T) will scale up the FPGA while keeping the
same pinout, software, and ecosystem.

**Dual interface: PCIe + USB.** Not everyone has an M.2 PCIe slot
available. USB 2.0 HS gives you ~5 MSPS — enough for FM, ADS-B, LoRa,
and narrowband telemetry. PCIe gives you the full 61.44 MSPS. The
SoapySDR plugin detects which is available. Same board, same
bitstream, works everywhere. IQ selection between the two is automatic
in hardware: the FPGA watches the PCIe link's own status and routes
AD9361's IQ stream to PCIe whenever it's trained and up, USB otherwise
— no driver-side coordination needed. USB also carries a dedicated
register-access endpoint (EP3), so AD9361 SPI, HyperRAM, XADC, DNA, and
every other on-chip register are reachable over USB alone, the same as
over PCIe or JTAG — a laptop with no PCIe slot and no JTAG probe can
still fully configure and control the board over USB. The board has no USB
socket of its own: use a slot or an M.2 Key B to USB adapter that wires up
the connector's USB pins.

**No CPU on the FPGA.** The SoC is CPU-less by design. The host PC (or
Raspberry Pi, or Jetson) is the CPU. The FPGA does what FPGAs do best:
move samples. AD9361 configuration, gain control, and frequency tuning
all happen over the host-side CSR bridge. This keeps the gateware simple,
deterministic, and easy to modify.

**Fully open gateware.** The entire FPGA design is written in Python
using LiteX and Migen. No encrypted IP cores, no vendor lock-in, no
black boxes. The USB stack is built with LUNA/Amaranth. You can read
every register, trace every signal, and modify anything. If you want to
put an OFDM modem on the FPGA, you have the source code for everything
it's connected to.

### Who this is for

- **UAV developers** who need a compact, high-throughput data link
- **Researchers** who want a wideband transceiver they can carry in a backpack
- **Embedded developers** building wireless products on ISM, LTE, or 5G NR bands
- **Students** learning RF, DSP, and FPGA design with real hardware
- **Ham radio operators** who want 70 MHz to 6 GHz in one card
- Anyone who has ever thought "I just want to plug an SDR into my laptop"

### Where this is going

Spectra is not just a board — it is a platform. The hardware and gateware
are here. SoapySDR support, for GQRX, SDRangel, CubicSDR and GNU Radio, is in
place and tested against a simulated board. After that comes a Python SDK with ESP32-level simplicity:

```python
from spectra import SDR

sdr = SDR()                   # auto-detect PCIe or USB
sdr.rx.freq = 100e6           # tune to FM band
sdr.rx.gain = 40              # dB
samples = sdr.rx.read(1024)   # get IQ samples
```

And beyond that — a complete OFDM transceiver in the FPGA fabric, so you
can fly a drone with a custom waveform running on a card the size of a
stick of gum. That's the goal. That's why this exists.

---

## Getting started

Your Spectra SDR board comes **pre-flashed** with the v2 bitstream
(`spectra_platform.bit`) that supports both **PCIe and USB** interfaces.
PCIe wins automatically
whenever it's linked up, and USB takes over otherwise. PCIe Gen2 x2 gives full
61.44 MSPS throughput, USB 2.0 HS gives ~5 MSPS (sufficient for FM, ADS-B,
and narrowband work). USB IQ is bidirectional in the FPGA (RX + TX, full
duplex, sharing one USB 2.0 HS link).
Register/control access (AD9361 SPI, HyperRAM, XADC, DNA, all CSRs) is
available over PCIe, USB (EP3), or JTAG independently.

If you ever need to re-flash or update the bitstream, download the latest
`spectra_platform.bit` from
[GitHub Releases](https://github.com/iottrends/spectra-sdr/releases)
and flash it via JTAG. Use one built on or after 2026-12-24: USB does not work
with older bitstreams (see [Building from source](#building-from-source)).

```bash
openFPGALoader -c digilent_hs2 spectra_platform.bit        # volatile (lost on reboot)
openFPGALoader -c digilent_hs2 --write-flash spectra_platform.bin  # persistent via QSPI
```

The JTAG header `J1` is 2x3 with 1.27 mm pitch, so a standard 2.54 mm cable needs
an adapter:

| Pin | 1 | 2 | 3 | 4 | 5 | 6 |
|---|---|---|---|---|---|---|
| Signal | GND | TMS | TCK | TDI | TDO | 3.3 V |

### All steps in order, from a fresh clone

| | Set up | Gateware | Check the board | Kernel driver | SoapySDR plugin |
|---|---|---|---|---|---|
| Building everything, PCIe | 1 | 2 | 3 | 4 | 5 |
| Board already flashed, PCIe | 1 | -- | 3 | 4 | 5 |
| Board already flashed, USB only | 1 | -- | 3 | -- | 5 |

The steps are the same on an ARM board; run them on the board itself (Vivado
needs a PC).

**1. Set up (once)**

```bash
sudo apt install git python3-venv build-essential linux-headers-$(uname -r) \
    cmake libsoapysdr-dev soapysdr-tools libusb-1.0-0-dev python3-usb

git clone https://github.com/iottrends/spectra-sdr.git
cd spectra-sdr
python3 -m venv venv && source venv/bin/activate
pip install -r requirements.txt     # LiteX
make deps                           # LiteX-M2SDR and the AD9361 driver
```

**2. Gateware (needs Vivado)**

```bash
source <your Vivado folder>/settings64.sh
make build                          # 50T; add DEVICE=xc7a25t for the 25T
openFPGALoader -c digilent_hs2 --write-flash build/spectra_platform/gateware/spectra_platform.bin
```

Restart the PC after flashing, so that it finds the board on PCIe.

**3. Check the board**

```bash
sudo python3 validate_sdr.py        # no driver needed
```

**4. Kernel driver (only for PCIe)**

```bash
make headers                        # only if you skipped step 2; same DEVICE as the board
make driver-install                 # builds and loads spectra.ko
ls /dev/spectra0
```

**5. SoapySDR plugin**

```bash
make soapysdr-install
SoapySDRUtil --find                 # then open GNU Radio, GQRX, ...
```

The sections below explain each part.

### Plug in the board

The Spectra SDR is an M.2 3052 card with a B key. It needs a **B-key slot** (or
an adapter) with room for a 30 x 52 mm card; it does not fit the M-key slots
used for NVMe drives. Many B-key slots wire up only one PCIe lane, or only USB,
so check your host. Insert the card with the power off, then power on.

Verify with `lspci`:

```
$ lspci | grep -i xilinx
03:00.0 Memory controller: Xilinx Corporation Device 7022
```

If you see the Xilinx device, the FPGA is alive and the PCIe link is up.

### Install the kernel driver

The kernel module gives you `/dev/spectra0` for DMA access. It's only needed for
PCIe, and needs the headers of the kernel you're running.

```bash
make headers            # generate the driver source (Vivado not needed)
make driver-install     # build in build/driver/, install and load spectra.ko
```

The driver's C code is LitePCIe's, with a few edits made by
`software/kernel/Makefile`. After `make driver` it's in `build/driver/`: `main.c` is
the driver and `csr.h` has the FPGA's register addresses. Don't edit it there, the
next `make driver` overwrites it.

For a 25T or 35T board, add `DEVICE=xc7a25t` or `DEVICE=xc7a35t` to the `make`
commands. The driver compiles for Ubuntu's 6.8 kernel, but hasn't been tested with
a board yet.

After install you should see:

```
$ ls /dev/spectra0
/dev/spectra0
```

The module auto-loads on reboot. To remove it: `sudo make -C software/kernel uninstall`.

### Run the hardware validation

This is the first thing to run on a new board, and **it doesn't need the kernel driver.** Plug the board in (PCIe, USB or both) and run:

```bash
sudo apt install python3-usb     # only needed for USB
sudo python3 validate_sdr.py
```

The script finds the board by itself:

| Connected | What happens |
|-----------|--------------|
| PCIe only | All checks run over PCIe, except HyperRAM, which can't be reached that way |
| USB only | All checks run over USB, except the PCIe ones |
| Both | Checks run over PCIe, HyperRAM and register access are also checked over USB |

| Step | What it checks |
|------|---------------|
| 1 | Which interfaces are connected, and the PCIe link speed |
| 2 | SoC identification string (confirms bitstream) |
| 3 | FPGA temperature and supply voltages (XADC) |
| 4 | FPGA unique serial number (DNA) |
| 5 | HyperRAM write/read (3 test patterns) |
| 6 | RFIC SPI ping (product ID register) |
| 7 | RFIC chip family and revision |
| 8 | RFIC SPI write and read back |
| 9 | LED toggle (look at the board -- both LEDs should blink) |
| 10 | PCIe DMA engine idle check |
| 11 | USB register access |

If it reports all tests passed and you see the **LEDs blink**, the FPGA, memory and
RFIC control are working. It doesn't stream IQ data or test RF performance. The
USB checks need a bitstream built from commit `66ba071` (2026-12-24) or later. The
script has been tested against a simulated board, not yet on real hardware.

You can also validate via JTAG (needs LiteX):

```bash
# Terminal 1:
litex_server --jtag --jtag-config openocd_xc7_ft2232.cfg
# Terminal 2:
python3 validate_sdr.py --transport jtag
```

### Install SoapySDR plugin

This step enables all standard SDR applications.

> Tested with GNU Radio against a **simulated** board, over PCIe and USB. Not yet
> tested on real hardware.

The kernel driver is needed to stream over PCIe, but not over USB.

```bash
# Prerequisites
sudo apt install cmake libsoapysdr-dev soapysdr-tools libusb-1.0-0-dev

# Build and install (needs "make deps" once)
make soapysdr-install
```

Verify SoapySDR sees your board:

```
$ SoapySDRUtil --find
Found device 0
  driver = spectra
  label = Spectra SDR (PCIe) 0012345678abcdef
  link = pcie
  path = /dev/spectra0
  serial = 0012345678abcdef
```

### Use with SDR applications

The device string is `driver=spectra`. It uses PCIe if `/dev/spectra0` exists and
USB otherwise. To choose: `driver=spectra,link=usb` or `driver=spectra,link=pcie`.

| | |
|---|---|
| Channels | 2 RX and 2 TX (AD9361 ports RX1A, RX2A, TX1A, TX2A) |
| Frequency | 70 MHz to 6 GHz, one per direction |
| Sample rate | 0.521 to 61.44 MSPS (30.72 with two channels), the same for RX and TX. Over USB, up to about 5 MSPS |
| Gain | RX 0 to 76 dB or automatic, TX 0 to 89.75 dB. TX starts at 0: no signal until you raise it |
| Formats | CF32, CS16 (full scale 2048), CS8 |
| Loopback | Setting `loopback`: `off`, `fpga` or `ad9361`, to test without an antenna |

In GNU Radio, use the **Soapy Custom Source** and **Soapy Custom Sink** blocks with
driver `spectra`, or `soapy.source("driver=spectra", "fc32", 1, "", "", [""], [""])`
in Python. Timestamps and timed commands aren't supported.

At 30.72 MSPS with two channels, the PCIe driver buffers 8.5 ms: if the PC is busy
for longer, samples are lost, and the plugin reports an overflow.

Any SoapySDR-compatible application can use the board:

| Application | What it does | Install |
|------------|-------------|---------|
| **GQRX** | Spectrum analyzer + receiver | `sudo apt install gqrx-sdr` |
| **SDRangel** | Full TX/RX SDR suite | [sdrangel.org](https://www.sdrangel.org/) |
| **CubicSDR** | Cross-platform spectrum browser | `sudo apt install cubicsdr` |
| **GNU Radio** | Signal processing framework | `sudo apt install gnuradio` |
| **SoapySDR CLI** | Command-line streaming | `SoapySDRUtil --probe` |

Example -- receive FM radio in GQRX:

1. Launch `gqrx`
2. Select **Spectra SDR** from the device list
3. Set frequency to **100 MHz** (FM broadcast band)
4. Set sample rate to **30.72 MSPS** (PCIe) or **5 MSPS** (USB)
5. Set RF gain to **40 dB**
6. Click play -- you should see the FM spectrum

---

## What's in this repo

### Gateware (FPGA design)

| File | What it does |
|------|-------------|
| `spectra_platform.py` | FPGA pin map, I/O standards, timing constraints |
| `spectra_target.py` | v1 SoC -- PCIe DMA to the RFIC (legacy; doesn't build with current LiteX) |
| `ulpi_timing.xdc` | USB PHY (ULPI) I/O timing limits |
| `spectra_target_v2.py` | v2 SoC -- PCIe + USB 2.0 IQ streaming, 32 KB USB RX FIFO. Radio interface is LiteX-M2SDR's AD9361 core |
| `usb_iq_device.py` | USB device generator (Amaranth/LUNA) -- EP1/EP2 IQ streaming + EP3 register-access endpoint |
| `usb_iq_device.v` | Generated Verilog (regenerate: `python3 usb_iq_device.py`, requires Amaranth + LUNA + `amaranth-yosys`) |

### Host software

| Directory | What it does |
|-----------|-------------|
| `software/kernel/` | Linux kernel module build -- creates `/dev/spectra0`, handles PCIe DMA. The source is generated by LiteX; output goes to `build/driver/` |
| `software/soapysdr/` | SoapySDR plugin for GQRX, SDRangel, GNU Radio, over PCIe and USB |

### Scripts and tools

| Script | What it does |
|--------|-------------|
| `validate_sdr.py` | 11-step hardware validation (power, memory, SPI, LEDs, DMA, USB) |
| `scripts/ad9364_init.py` | Minimal AD9361/AD9364 initialization -- configures BBPLL, tunes LO, sets gain, enables IQ streaming |
| `setup_deps.sh` | Fetches LiteX-M2SDR: the AD9361 gateware core and the libraries for the SoapySDR build |

### Documentation

| Document | What it covers |
|----------|---------------|
| [Quick Start Guide](docs/quickstart.md) | Full walkthrough: build, flash, validate, stream |
| [v2 Design Reference](docs/spectra_v2_design.md) | SoC architecture, module details, register maps |
| [Clocking & AD9364 Init](docs/clocking_and_ad9364_init.md) | Clock tree, BBPLL configuration, bring-up sequence |
| [Developer Experience Strategy](docs/developer_experience_strategy.md) | SDK roadmap and Python API design |
| [Pin Map Reference](docs/pinmap_reference.md) | FPGA pin assignments and bank voltage reference |
| [Resource Utilization](resource_utilization.md) | FPGA resource usage breakdown |
| [Host Software](software/README.md) | Kernel module and SoapySDR build instructions |

---

## Architecture

At a glance -- three host interfaces, two planes:

```
                 SPECTRA SDR
                     |
        +------------+------------+
        |            |            |
      PCIe          USB          JTAG
        |            |            |
     IQ + CTRL    IQ + CTRL     CTRL/DEBUG
        |            |            |
        +------------+------------+
                     |
                 Wishbone            <-- CTRL plane only
                     |
          +----------+---------+
          |          |         |
       AD9361     HyperRAM    XADC
       (SPI)                (+ DNA, other CSRs)
```

*(Simplified -- only the CTRL half of "IQ + CTRL" actually goes through
Wishbone. IQ samples take a separate route straight to the AD9361 LVDS PHY
via the IQ Stream Mux, not through the CSR bus. See the two diagrams below
for the real split.)*

Two independent planes: IQ samples and register control. Each host interface
(PCIe, USB, JTAG) touches whichever planes it's wired for.

**IQ streaming** -- PCIe DMA and USB EP1/EP2 both feed the same IQ Stream Mux,
which picks exactly one source: PCIe whenever its link is trained and up,
USB otherwise. No host-side coordination -- it's a hardware signal.

```
Host PC
 |
 |-- PCIe Gen2 x2 --> LitePCIe DMA --+
 |                                    |
 '-- USB 2.0 HS ----> EP1/EP2 -------+
                                      |
                              IQ Stream Mux
                       (PCIe wins if linked up, else USB)
                                      |
                           AD9361 core (LiteX-M2SDR)
                         LVDS PHY, 8/16-bit samples, PRBS
                                      |
                                AD9361 RFIC (RF)
                                70 MHz -- 6 GHz
```

**USB RX buffering** -- the radio can't be paused, but USB only drains when the
host asks for data. A 32 KB FIFO between the mux and EP1 covers host gaps of up
to ~1.6 ms at 5 MSPS. If it fills, new samples are dropped and counted:

| Register | Use |
|---|---|
| `usb_rx_fifo_control` | write 1 to flush the FIFO and the counter, before starting a stream |
| `usb_rx_fifo_overflows` | 64-bit words dropped since the last clear |

The SoapySDR plugin uses both.

**1R1T / 2R2T** -- `ad9361_phy_control` bit 0 selects the mode and resets to 0
(2R2T), which matches the board's AD9361. The RFIC must be configured for the
same mode over SPI. `scripts/ad9364_init.py` is written for 1R1T, so write 1 when
using it.

**Names** -- the FPGA pins, the init script and some docs still say `ad9364`, from
an earlier design. They work the same with the AD9361.

**Register access** -- AD9361 SPI, HyperRAM configuration, XADC, DNA, and
every other CSR sit on a shared Wishbone bus with three independent masters:
PCIe (via a BAR0-to-Wishbone bridge), USB (via a dedicated EP3 endpoint,
separate from the EP1/EP2 IQ stream), and JTAG (via JTAGbone). Any one of
the three works standalone -- JTAG needs no PCIe or USB, USB needs no PCIe
or JTAG probe, and PCIe needs neither of the other two.

```
Host PC
 |
 |-- PCIe Gen2 x2 --> PCIe Wishbone Bridge --+
 |                                            |
 |-- USB 2.0 HS ----> USB EP3 ----------------+
 |                                            |
 '-- JTAG -----------> JTAGbone --------------+
                                              |
                                    Wishbone / CSR Bus
                                              |
                          +-------------------+-------------------+
                          |                   |                   |
                      AD9361 SPI          HyperRAM           XADC, DNA,
                                                              other CSRs
```

USB's EP3 protocol is a 12-byte command / 8-byte response bulk exchange:

| | Bytes | Contents |
|---|---|---|
| Command (EP3 OUT) | 0 | opcode -- `0x01` READ32, `0x02` WRITE32 |
| | 1-3 | reserved |
| | 4-7 | address (32-bit LE, Wishbone byte address) |
| | 8-11 | write data (32-bit LE, ignored on READ32) |
| Response (EP3 IN) | 0-3 | status -- `0x00` OK, `0x01` BUS_ERROR (timeout), `0x02` BAD_OPCODE |
| | 4-7 | read data (32-bit LE) |

*(The SoapySDR plugin and `validate_sdr.py` both use this. For your own code, see
`USBBus` in `validate_sdr.py`.)*

Three clock domains:
- `sys` -- 125 MHz (logic, DMA, Wishbone/CSR bus)
- `rfic` -- 245.76 MHz (AD9361 DATA_CLK, IQ sample path)
- `usb` -- 60 MHz (from the USB3317's ULPI clock, through an MMCM that cancels the
  clock's delay into the FPGA)

---

## Building from source

Only needed if you want to modify the gateware or rebuild the bitstream.

```bash
# Prerequisites: Vivado 2025.2+, Python 3.8+
python3 -m venv venv && source venv/bin/activate
pip install -r requirements.txt
make deps

# Build
make build          # ~20 min, produces build/spectra_platform/gateware/spectra_platform.bit

# Build for a pin-compatible smaller FPGA (see "Choosing the FPGA" below)
make build DEVICE=xc7a25t   # output in build/spectra_platform_xc7a25t/

# Flash via JTAG
make load

# Flash to QSPI (persistent across reboots)
openFPGALoader -c digilent_hs2 --write-flash build/spectra_platform/gateware/spectra_platform.bin
```

> Bitstreams aren't kept in git; run `make build` to get one. **USB does not work
> with bitstreams built before 2026-12-24**: they hold the USB PHY in reset and
> never release the ULPI data bus. Rev 4.1 and older also don't match the current
> scripts (`ad9361_*` registers) and have two TX bugs.

### Choosing the FPGA

The 25T, 35T and 50T have the same CSG325 pinout, so the same board and
constraints work for all three. Usage and timing of the full design (speed
grade -2, post-route):

| `--device` | LUTs | Block RAM | DSP | Setup / hold slack |
|---|---|---|---|---|
| `xc7a25t` | 6,225 / 14,600 (43%) | 35.5 / 45 (79%) | 0 / 80 | +0.149 / +0.053 ns |
| `xc7a35t` * | 6,089 / 20,800 (29%) | 35.5 / 50 (71%) | 0 / 90 | +0.023 / +0.016 ns |
| `xc7a50t` (default) * | 6,089 / 32,600 (19%) | 35.5 / 75 (47%) | 0 / 120 | +0.023 / +0.016 ns |

\* Built before the USB pin and timing fixes, and not rebuilt since. Expect about
100 more LUTs, and check the timing report. On the 25T, the USB pins now meet the
PHY's limits with at least 0.77 ns to spare. The current design hasn't been tested
on hardware yet.

The 15T has the same pinout but only 25 block RAMs, so the design doesn't fit.
Details and known issues: [Resource Utilization](resource_utilization.md).

### Make targets

| Target | What it does |
|--------|-------------|
| `make build` | Synthesize bitstream (requires Vivado) |
| `make load` | Load bitstream via JTAG |
| `make validate` | Run hardware validation (finds PCIe/USB, no driver needed) |
| `make validate-jtag` | Run hardware validation (JTAG) |
| `make headers` | Generate the driver source and register headers (no Vivado) |
| `make driver` | Build kernel module in `build/driver/` |
| `make driver-install` | Build, install and load kernel module |
| `make soapysdr` | Build SoapySDR plugin in `build/soapysdr/` |
| `make soapysdr-install` | Build + install SoapySDR plugin |
| `make usb-verilog` | Regenerate USB Verilog (requires Amaranth + LUNA) |
| `make deps` | Fetch build dependencies |
| `make clean` | Remove all build artifacts |

---

## Troubleshooting

| Symptom | Likely cause | Fix |
|---------|-------------|-----|
| `lspci` shows nothing | Board not seated / PCIe lane issue | Reseat M.2 card, check the B-key slot has PCIe lanes |
| No `/dev/spectra0` | Kernel module not loaded | `sudo modprobe spectra`, or run `make driver-install` |
| Validation: SPI timeout | RFIC not powered | Check 2.5V supply on Bank 15 |
| USB device not found | Bitstream older than 2026-12-24, or the slot/adapter doesn't wire up USB | Load a current bitstream, check the adapter |
| Validation: HyperRAM fail | RAM chip or 1.8V supply issue | Check Bank 34 power rail |
| Validation: DNA reads zero | Bitstream not loaded | Re-flash via JTAG |
| `SoapySDRUtil --find` empty | Plugin not installed, or (PCIe) `spectra.ko` not loaded | See [Install SoapySDR plugin](#install-soapysdr-plugin) |
| GQRX: no signal | LO out of range or gain too low | AD9361 range is 70 MHz -- 6 GHz, try gain 50+ |

---

## License

BSD-2-Clause
