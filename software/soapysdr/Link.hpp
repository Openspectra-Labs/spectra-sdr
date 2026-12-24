// Spectra SDR: how the plugin reaches the board (PCIe or USB).
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

// Register addresses. The same for the 25T, 35T and 50T (see csr.csv).
namespace reg {
constexpr uint32_t AD9361_CONFIG         = 0x0000;
constexpr uint32_t AD9361_BITMODE        = 0x000c;
constexpr uint32_t AD9361_SPI_CONTROL    = 0x0010;
constexpr uint32_t AD9361_SPI_STATUS     = 0x0014;
constexpr uint32_t AD9361_SPI_MOSI       = 0x0018;
constexpr uint32_t AD9361_SPI_MISO       = 0x001c;
constexpr uint32_t AD9361_PHY_CONTROL    = 0x0020;
constexpr uint32_t AD9361_PRBS_TX        = 0x0024;
constexpr uint32_t AD9361_PRBS_RX        = 0x0028;
constexpr uint32_t DNA_ID                = 0x1000;
constexpr uint32_t IDENTIFIER            = 0x2800;
constexpr uint32_t DMA_WRITER_LOOP_STATUS = 0x3814;
constexpr uint32_t DMA_READER_LOOP_STATUS = 0x3834;
constexpr uint32_t XADC_TEMPERATURE      = 0x6000;
constexpr uint32_t USB_RX_FIFO_CONTROL   = 0x6800;
constexpr uint32_t USB_RX_FIFO_OVERFLOWS = 0x6804;
}

// IQ data is a stream of 16-bit little-endian I, Q samples, moved in groups of
// 8 bytes: I1 Q1 I2 Q2 with two channels, or two samples in a row with one.
class Link
{
public:
    virtual ~Link() = default;

    virtual const char *name() const = 0;

    // Register access. Thread safe. Throws std::runtime_error.
    virtual uint32_t read(uint32_t addr) = 0;
    virtual void write(uint32_t addr, uint32_t value) = 0;

    // True if a register access takes longer than an AD9361 SPI transfer (2 us).
    virtual bool slowRegisters() const = 0;

    // Bytes per second of the stream; sets how much is buffered.
    virtual void setByteRate(double bytesPerSec) = 0;

    virtual void startRx() = 0;
    virtual void stopRx() = 0;
    // Returns the number of bytes read (a multiple of 8), or 0 on timeout.
    // Sets overflow when samples were lost before this data.
    virtual size_t readRx(void *data, size_t bytes, long timeoutUs, bool &overflow) = 0;

    virtual void startTx() = 0;
    virtual void stopTx() = 0;
    // Returns the number of bytes queued (a multiple of 8), or 0 on timeout.
    virtual size_t writeTx(const void *data, size_t bytes, long timeoutUs) = 0;
    // End of a burst: send what is queued, then silence (not an underflow).
    virtual void endTxBurst() = 0;
    // Ends the burst and waits until it was sent, up to timeoutMs.
    virtual void drainTx(int timeoutMs) = 0;
    // Number of underflows since the last call.
    virtual unsigned takeTxUnderflows() = 0;
};

struct FoundDevice
{
    std::string link;   // "pcie" or "usb"
    std::string path;   // /dev/spectra0, or USB "bus-address"
    std::string serial; // FPGA DNA, empty if the board is in use
};

std::vector<FoundDevice> findPCIe();
std::vector<FoundDevice> findUSB();
std::unique_ptr<Link> openPCIe(const std::string &path);
std::unique_ptr<Link> openUSB(const std::string &path);

std::string readSerial(Link &link);
