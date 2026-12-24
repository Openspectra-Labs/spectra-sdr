#!/usr/bin/env python3

#
# Spectra SDR - LiteX Target v2 (CPU-less PCIe DMA <-> AD9364 + USB)
#

import os
import sys
import argparse

from migen import *
from migen.fhdl.specials import Tristate
from migen.genlib.resetsync import AsyncResetSynchronizer

from spectra_platform import Platform, DEVICES

from litex.gen import *
from litex.gen.genlib.misc import WaitTimer
from litex.soc.cores.clock import *
from litex.soc.integration.soc_core import *
from litex.soc.integration.builder import *
from litex.soc.cores.led import LedChaser
from litex.soc.interconnect import stream
from litex.soc.interconnect import wishbone
from litex.soc.interconnect.csr import *
from litex.soc.integration.soc import SoCRegion

from litex.soc.cores.hyperbus import HyperRAM as LiteHyperBus

# LitePCIe
from litepcie.phy.s7pciephy import S7PCIEPHY
from litepcie.core import LitePCIeEndpoint, LitePCIeMSI
from litepcie.frontend.dma import LitePCIeDMA
from litepcie.frontend.wishbone import LitePCIeWishboneMaster
from litepcie.common import dma_layout
from litepcie.software import generate_litepcie_software

# LiteX-M2SDR (fetched by setup_deps.sh / make deps)
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "litex_m2sdr"))
from litex_m2sdr.gateware.ad9361.core import AD9361RFIC

from litex.soc.cores.icap import ICAP
from litex.soc.cores.xadc import XADC
from litex.soc.cores.dna  import DNA


# ========================= RFIC Pads =========================

class RFICPads:
    """
    Presents our ``ad9364_rfic`` pads with the names AD9361RFIC expects.

    EN_AGC and CTRL_IN aren't routed to the FPGA on this board, so they end in
    unconnected signals. Only CTRL_OUT[1:0] are routed: stat[0] is the BBPLL
    lock indicator, stat[1] the alert.
    """
    def __init__(self, pads):
        self._pads  = pads
        self.en_agc = Signal()
        self.ctrl   = Signal(4)
        self.stat   = Cat(pads.lock_detect, pads.alert)

    def __getattr__(self, name):
        return getattr(self._pads, name)


# ========================= USB Wishbone Bridge =========================

def usb_cmd_layout():
    return stream.EndpointDescription([
        ("opcode", 8), ("addr", 32), ("wdata", 32),
    ])


def usb_resp_layout():
    return stream.EndpointDescription([
        ("status", 32), ("rdata", 32),
    ])


class USBWishboneBridge(LiteXModule):
    """
    Bridges 12-byte command frames from EP3 OUT (via usb_cmd_cdc, already in
    sys domain) onto a Wishbone master, and returns 8-byte response frames
    to EP3 IN (via usb_resp_cdc). Same FSM shape as LitePCIeWishboneMaster,
    but with an explicit watchdog: unlike the PCIe crossbar (which always
    acks), a USB command can name any address, so a bad one must not be able
    to hang the bridge forever.

    Opcodes : 0x01 = READ32, 0x02 = WRITE32
    Status  : 0x00 = OK, 0x01 = BUS_ERROR (timeout), 0x02 = BAD_OPCODE
    """
    def __init__(self, cmd, resp, timeout_cycles=256):
        self.bus = self.wishbone = wishbone.Interface()

        timer   = Signal(max=timeout_cycles + 1)
        timeout = Signal()
        rdata   = Signal(32)
        self.comb += timeout.eq(timer == timeout_cycles)

        self.fsm = fsm = FSM(reset_state="IDLE")
        fsm.act("IDLE",
            If(cmd.valid,
                NextValue(timer, 0),
                If(cmd.opcode == 0x01,
                    NextState("READ"),
                ).Elif(cmd.opcode == 0x02,
                    NextState("WRITE"),
                ).Else(
                    NextState("BAD_OPCODE"),
                ),
            ),
        )
        fsm.act("READ",
            self.bus.adr.eq(cmd.addr[2:]),
            self.bus.sel.eq(0xf),
            self.bus.we.eq(0),
            self.bus.cyc.eq(1),
            self.bus.stb.eq(1),
            NextValue(timer, timer + 1),
            If(self.bus.ack,
                NextValue(rdata, self.bus.dat_r),  # only valid during ack
                NextState("RESP_OK"),
            ).Elif(timeout,
                NextState("RESP_ERR"),
            ),
        )
        fsm.act("WRITE",
            self.bus.adr.eq(cmd.addr[2:]),
            self.bus.dat_w.eq(cmd.wdata),
            self.bus.sel.eq(0xf),
            self.bus.we.eq(1),
            self.bus.cyc.eq(1),
            self.bus.stb.eq(1),
            NextValue(timer, timer + 1),
            If(self.bus.ack,
                NextState("RESP_OK"),
            ).Elif(timeout,
                NextState("RESP_ERR"),
            ),
        )
        fsm.act("RESP_OK",
            resp.valid.eq(1),
            resp.status.eq(0x00000000),
            resp.rdata.eq(rdata),
            If(resp.ready,
                cmd.ready.eq(1),
                NextState("IDLE"),
            ),
        )
        fsm.act("RESP_ERR",
            resp.valid.eq(1),
            resp.status.eq(0x00000001),
            resp.rdata.eq(0),
            If(resp.ready,
                cmd.ready.eq(1),
                NextState("IDLE"),
            ),
        )
        fsm.act("BAD_OPCODE",
            resp.valid.eq(1),
            resp.status.eq(0x00000002),
            resp.rdata.eq(0),
            If(resp.ready,
                cmd.ready.eq(1),
                NextState("IDLE"),
            ),
        )


# ========================= USB RX FIFO =========================

class USBRXFIFO(LiteXModule):
    """
    Elastic buffer for the IQ RX → USB path.

    The RFIC cannot be paused, while USB only drains when the host polls EP1.
    This absorbs the gaps between host reads. The sink is always ready: when
    the FIFO is full, incoming 64-bit words are dropped whole (so I/Q and
    channel alignment is preserved) and counted in ``overflows``.
    """
    def __init__(self, depth=32768, data_width=64):
        self.sink   = stream.Endpoint(dma_layout(data_width))
        self.source = stream.Endpoint(dma_layout(data_width))

        self.control = CSRStorage(fields=[
            CSRField("clear", size=1, offset=0, pulse=True,
                description="Flush the FIFO and reset ``overflows``. Write 1 before starting a stream."),
        ])
        self.overflows = CSRStatus(32, description="64-bit words dropped because the FIFO was full (saturating).")

        # # #

        clear = self.control.fields.clear

        self.fifo = fifo = ResetInserter()(
            stream.SyncFIFO(dma_layout(data_width), depth//(data_width//8), buffered=True))
        self.comb += [
            fifo.reset.eq(clear),
            self.sink.connect(fifo.sink, omit={"ready"}),
            self.sink.ready.eq(1),
            fifo.source.connect(self.source),
        ]
        self.sync += If(clear,
            self.overflows.status.eq(0)
        ).Elif(self.sink.valid & ~fifo.sink.ready & (self.overflows.status != 2**32 - 1),
            self.overflows.status.eq(self.overflows.status + 1)
        )


# ========================= CRG =========================

class _CRG(Module):
    def __init__(self, platform, sys_clk_freq, ulpi_pads):
        self.rst = Signal()
        self.clock_domains.cd_sys    = ClockDomain()
        self.clock_domains.cd_idelay = ClockDomain()
        self.clock_domains.cd_usb    = ClockDomain()

        # 40 MHz TCXO → PLL → cd_sys (125 MHz) + cd_idelay (200 MHz)
        clk40 = platform.request("clk40")
        self.submodules.pll = pll = S7PLL(speedgrade=-2)
        self.comb += pll.reset.eq(self.rst)
        pll.register_clkin(clk40, 40e6)
        pll.create_clkout(self.cd_sys,    sys_clk_freq)
        pll.create_clkout(self.cd_idelay, 200e6)
        self.submodules.idelayctrl = S7IDELAYCTRL(self.cd_idelay)

        # USB PHY outputs 60 MHz on ULPI_CLK (R3) → MMCM → cd_usb.
        # LUNA drives the ULPI pins through a lot of logic, which leaves no room
        # for the clock's own delay into the FPGA. Feeding the MMCM back through a
        # BUFG cancels that delay. (S7MMCM has no BUFG feedback, hence the Instance.)
        # The PHY clock only starts after RESETB is released, so hold the MMCM
        # and cd_usb in reset until usb_clk_ready.
        self.usb_clk_ready = Signal()
        usb_locked = Signal()
        usb_fb     = Signal()
        usb_fb_buf = Signal()
        usb_clkout = Signal()
        self.specials += [
            Instance("MMCME2_ADV", name="usb_mmcm",
                p_CLKIN1_PERIOD    = 1e9 / 60e6,
                p_DIVCLK_DIVIDE    = 1,
                p_CLKFBOUT_MULT_F  = 20,    # VCO at 1200 MHz.
                p_CLKOUT0_DIVIDE_F = 20,    # 60 MHz.
                i_CLKIN1   = ulpi_pads.clk,
                i_CLKFBIN  = usb_fb_buf,
                i_RST      = ~self.usb_clk_ready,
                i_PWRDWN   = 0,
                o_CLKFBOUT = usb_fb,
                o_CLKOUT0  = usb_clkout,
                o_LOCKED   = usb_locked,
            ),
            Instance("BUFG", i_I=usb_fb,     o_O=usb_fb_buf),
            Instance("BUFG", i_I=usb_clkout, o_O=self.cd_usb.clk),
            AsyncResetSynchronizer(self.cd_usb, ~(usb_locked & self.usb_clk_ready)),
        ]
        platform.add_period_constraint(ulpi_pads.clk, 1e9 / 60e6)

        # cd_rfic is driven by AD9364 DATA_CLK via IBUFDS→BUFG in AD9361PHY


# ========================= BaseSoC =========================

class BaseSoC(SoCCore):
    def __init__(self, sys_clk_freq=int(125e6), device="xc7a50t", **kwargs):
        platform = Platform(device=device)

        kwargs["cpu_type"]             = None
        kwargs["integrated_sram_size"] = 0
        kwargs["with_uart"]            = False
        kwargs["ident_version"]        = True

        ulpi_pads = platform.request("ulpi", 0)
        self.submodules.crg = _CRG(platform, sys_clk_freq, ulpi_pads)
        SoCCore.__init__(self, platform, sys_clk_freq,
                         ident="Spectra SDR SoC", **kwargs)

        # LEDs
        self.submodules.leds = LedChaser(
            pads=platform.request_all("user_led"),
            sys_clk_freq=sys_clk_freq,
        )

        # HyperRAM 8 MB
        self.submodules.hyperram = LiteHyperBus(platform.request("hyperram"))
        self.bus.add_slave(
            name="main_ram",
            slave=self.hyperram.bus,
            region=SoCRegion(
                origin=self.mem_map.get("main_ram", 0x40000000),
                size=0x800000,
            ),
        )

        # PCIe Gen2 x2
        self.submodules.pcie_phy = S7PCIEPHY(
            platform,
            platform.request("pcie_x2"),
            data_width=64,
            bar0_size=0x20000,
        )
        self.submodules.pcie_endpoint = LitePCIeEndpoint(self.pcie_phy)

        # BAR0-to-Wishbone bridge: without this, PCIe can only reach pcie_dma0's
        # own MMIO registers (descriptor pointers, doorbells) via the crossbar
        # port LitePCIeDMA requests for itself. Nothing else on the CSR bus
        # (ad9364 SPI, hyperram, leds, xadc, dna, ...) is reachable over PCIe
        # without a generic Wishbone master bridging BAR0 into self.bus — which
        # is what this adds. jtagbone remains the only other Wishbone master.
        self.submodules.pcie_wishbone = LitePCIeWishboneMaster(self.pcie_endpoint)
        self.bus.add_master(name="pcie_wishbone", master=self.pcie_wishbone.wishbone)

        self.submodules.pcie_dma0 = LitePCIeDMA(
            self.pcie_phy,
            self.pcie_endpoint,
            with_buffering=True,
            buffering_depth=8192,
            with_loopback=False,
        )
        # The generated kernel driver needs these (add_pcie() would set them).
        self.add_constant("DMA_CHANNELS",   1)
        self.add_constant("DMA_ADDR_WIDTH", 32)
        # CSRs on pcie_dma0 are auto-discovered from the submodule hierarchy by
        # LiteX's CSRBankArray during finalize() — no explicit add_csr() needed
        # (SoCCore.add_csr(name) was removed from this LiteX version).

        # AD9364 RFIC, driven by LiteX-M2SDR's AD9361 core (same digital interface;
        # the AD9364 is the 1T1R version, so select 1R1T in ad9361_phy_control).
        self.submodules.ad9361 = AD9361RFIC(
            rfic_pads    = RFICPads(platform.request("ad9364_rfic")),
            spi_pads     = platform.request("ad9364_spi"),
            sys_clk_freq = sys_clk_freq,
        )
        self.ad9361.add_prbs()
        # Default to rst_n=1, enable=1: RESETB is held low while sys is in reset and
        # releases by itself once the PLL locks, without software.
        self.ad9361._config.storage.reset = Constant(0b11, len(self.ad9361._config.storage))
        # Same as above: CSRs on ad9361 are auto-discovered, no add_csr() needed.

        # USB IQ Device (USB3320 ULPI → LUNA-generated Verilog)
        # CDC FIFOs bridge sys (125 MHz) ↔ usb (60 MHz) domains.
        # PCIe/USB selection for the AD9364 IQ stream is wired below, driven by
        # live PCIe link status — see "IQ stream mux" after this instance.
        platform.add_source(os.path.join(os.path.dirname(__file__), "usb_iq_device.v"))

        usb_rx_cdc = stream.ClockDomainCrossing(dma_layout(64), cd_from="sys", cd_to="usb")
        usb_tx_cdc = stream.ClockDomainCrossing(dma_layout(64), cd_from="usb", cd_to="sys")
        self.submodules += usb_rx_cdc, usb_tx_cdc

        # 32 KB RX buffer (~1.6 ms at 5 MSPS) ahead of the USB CDC. CSR location is
        # pinned so the addresses of the existing banks don't move.
        self.csr.add("usb_rx_fifo", n=13)
        self.usb_rx_fifo = USBRXFIFO(depth=32768)
        self.comb += self.usb_rx_fifo.source.connect(usb_rx_cdc.sink)

        # 8 KB TX buffer (~0.2 ms at 2 x 5 MSPS) after the USB CDC. The host sends in
        # bursts: this keeps the radio supplied during the pauses.
        self.usb_tx_fifo = stream.SyncFIFO(dma_layout(64), 8192//8, buffered=True)
        self.comb += usb_tx_cdc.source.connect(self.usb_tx_fifo.sink)

        # EP3 command/response CDC — usb_cmd_cdc.source and usb_resp_cdc.sink
        # are both in sys domain, feeding/fed by USBWishboneBridge below.
        usb_cmd_cdc  = stream.ClockDomainCrossing(usb_cmd_layout(),  cd_from="usb", cd_to="sys")
        usb_resp_cdc = stream.ClockDomainCrossing(usb_resp_layout(), cd_from="sys", cd_to="usb")
        self.submodules += usb_cmd_cdc, usb_resp_cdc

        # ULPI data bus is shared: drive it only when LUNA says so.
        ulpi_data_o  = Signal(8)
        ulpi_data_i  = Signal(8)
        ulpi_data_oe = Signal()
        self.specials += Tristate(ulpi_pads.data, ulpi_data_o, ulpi_data_oe, ulpi_data_i)

        # USB3317 RESETB is active low: hold it low for 10 us, then release.
        usb_phy_rst_n = Signal()
        self.submodules.usb_phy_timer = WaitTimer(int(10e-6 * sys_clk_freq))
        self.comb += self.usb_phy_timer.wait.eq(1)
        self.sync += usb_phy_rst_n.eq(self.usb_phy_timer.done)
        self.comb += ulpi_pads.rst.eq(usb_phy_rst_n)

        # The PHY clock starts up to 2.3 ms after RESETB is released: wait 5 ms
        # before starting the USB clock and LUNA.
        self.submodules.usb_clk_timer = WaitTimer(int(5e-3 * sys_clk_freq))
        self.comb += self.usb_clk_timer.wait.eq(usb_phy_rst_n)
        self.sync += self.crg.usb_clk_ready.eq(self.usb_clk_timer.done)

        self.specials += Instance("usb_iq_device",
            # Clock/reset (Amaranth uses usb_clk/usb_rst domain ports)
            i_usb_clk = ClockSignal("usb"),
            i_usb_rst = ResetSignal("usb"),
            i_clk     = ClockSignal("usb"),
            i_rst     = ResetSignal("usb"),

            # ULPI bus
            i_ulpi_clk    = ClockSignal("usb"),
            i_ulpi_data_i = ulpi_data_i,
            o_ulpi_data_o = ulpi_data_o,
            o_ulpi_data_oe= ulpi_data_oe,
            i_ulpi_dir    = ulpi_pads.dir,
            i_ulpi_nxt    = ulpi_pads.nxt,
            o_ulpi_stp    = ulpi_pads.stp,
            o_ulpi_rst    = Signal(),           # active high; RESETB is driven above

            # IQ RX: AD9364 RX → sys→usb CDC → USB EP1 IN → PC
            i_rx_data     = usb_rx_cdc.source.data,
            i_rx_valid    = usb_rx_cdc.source.valid,
            o_rx_ready    = usb_rx_cdc.source.ready,

            # IQ TX: PC → USB EP2 OUT → usb→sys CDC → AD9364 TX
            o_tx_data     = usb_tx_cdc.sink.data,
            o_tx_valid    = usb_tx_cdc.sink.valid,
            i_tx_ready    = usb_tx_cdc.sink.ready,

            # Register command: PC → USB EP3 OUT → usb→sys CDC → USBWishboneBridge
            o_cmd_opcode  = usb_cmd_cdc.sink.opcode,
            o_cmd_addr    = usb_cmd_cdc.sink.addr,
            o_cmd_wdata   = usb_cmd_cdc.sink.wdata,
            o_cmd_valid   = usb_cmd_cdc.sink.valid,
            i_cmd_ready   = usb_cmd_cdc.sink.ready,

            # Register response: USBWishboneBridge → sys→usb CDC → USB EP3 IN → PC
            i_resp_status = usb_resp_cdc.source.status,
            i_resp_rdata  = usb_resp_cdc.source.rdata,
            i_resp_valid  = usb_resp_cdc.source.valid,
            o_resp_ready  = usb_resp_cdc.source.ready,

            # Status
            o_usb_connected = Signal(name="usb_connected"),
        )

        # USB control-plane bridge: EP3 command/response → Wishbone master,
        # giving USB the same CSR/Wishbone access PCIe already has via
        # pcie_wishbone (AD9364 SPI, HyperRAM, XADC, DNA, all other CSRs).
        # IQ endpoints (EP1/EP2) and the PCIe path/IQ mux are untouched.
        self.submodules.usb_wishbone = USBWishboneBridge(usb_cmd_cdc.source, usb_resp_cdc.sink)
        self.bus.add_master(name="usb_wishbone", master=self.usb_wishbone.wishbone)

        # IQ stream mux: PCIe drives AD9364 whenever the PCIe link is trained and
        # up; otherwise USB does. Driven by the PHY's own link-up status (already
        # resynchronized into sys by S7PCIEPHY.add_resync()), not a CSR — so this
        # works with zero host-software cooperation even when only USB is wired
        # (e.g. a carrier board with no PCIe lanes connected, where the link never
        # trains and pcie_link_up simply never asserts). When both are wired,
        # PCIe wins as soon as it trains, matching "prefer PCIe when available".
        pcie_link_up = self.pcie_phy._link_status.fields.status
        self.comb += [
            If(pcie_link_up,
                self.pcie_dma0.source.connect(self.ad9361.sink),   # PCIe → RFIC (TX)
                self.ad9361.source.connect(self.pcie_dma0.sink),   # RFIC → PCIe (RX)
                self.usb_tx_fifo.source.ready.eq(0),               # hold USB TX off
            ).Else(
                self.usb_tx_fifo.source.connect(self.ad9361.sink), # USB → RFIC (TX)
                self.ad9361.source.connect(self.usb_rx_fifo.sink), # RFIC → USB (RX)
                self.pcie_dma0.source.ready.eq(0),                 # hold PCIe reader off
            ),
        ]

        # JTAGBone: JTAG → Wishbone bridge for CSR access without PCIe
        self.add_jtagbone()

        # On-chip utilities
        self.icap = ICAP()
        self.icap.add_reload()
        self.xadc = XADC()
        self.dna  = DNA()
        self.icap.add_timing_constraints(platform, sys_clk_freq, self.crg.cd_sys.clk)
        self.dna.add_timing_constraints(platform, sys_clk_freq, self.crg.cd_sys.clk)

        # MSI: wire DMA IRQs → LitePCIeMSI → pcie_phy.msi
        self.submodules.pcie_msi = LitePCIeMSI()
        self.comb += self.pcie_msi.source.connect(self.pcie_phy.msi)
        self.interrupts = {
            "PCIE_DMA0_WRITER": self.pcie_dma0.writer.irq,
            "PCIE_DMA0_READER": self.pcie_dma0.reader.irq,
        }
        for i, (name, irq) in enumerate(sorted(self.interrupts.items())):
            self.comb += self.pcie_msi.irqs[i].eq(irq)
            self.add_constant(name + "_INTERRUPT", i)


# ========================= Main =========================

def main():
    parser = argparse.ArgumentParser(description="Spectra SDR v2 LiteX SoC")
    parser.add_argument("--build", action="store_true", help="Build bitstream")
    parser.add_argument("--load",  action="store_true", help="Load bitstream")
    parser.add_argument("--device", default="xc7a50t", choices=DEVICES, help="FPGA device (CSG325, speed grade -2)")
    builder_args(parser)
    soc_core_args(parser)
    args = parser.parse_args()

    # Keep other devices out of build/spectra_platform.
    if args.output_dir is None and args.device != "xc7a50t":
        args.output_dir = os.path.join("build", f"spectra_platform_{args.device}")

    soc = BaseSoC(sys_clk_freq=int(125e6), device=args.device, **soc_core_argdict(args))
    builder = Builder(soc, **builder_argdict(args))
    builder.build(run=args.build)

    generate_litepcie_software(soc, os.path.join(builder.output_dir, "software"))

    if args.load:
        prog = soc.platform.create_programmer()
        prog.load_bitstream(
            os.path.join(builder.gateware_dir, soc.build_name + ".bit"))


if __name__ == "__main__":
    main()
