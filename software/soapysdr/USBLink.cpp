// Spectra SDR: USB 2.0 access.
//   EP1 IN: RX samples   EP2 OUT: TX samples
//   EP3 OUT: 12-byte register command   EP3 IN: 8-byte reply
// SPDX-License-Identifier: BSD-2-Clause
#include "Link.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <thread>

#include <libusb.h>

namespace {

constexpr uint16_t VID = 0x1209, PID = 0x5380;
constexpr uint8_t  EP_RX = 0x81, EP_TX = 0x02, EP_CMD = 0x03, EP_REPLY = 0x83;
constexpr unsigned REG_TIMEOUT_MS = 1000;

constexpr size_t RX_TRANSFERS = 128, RX_SIZE = 16384;
constexpr size_t TX_TRANSFERS = 32, TX_SIZE = 16384;
constexpr size_t RX_DISCARD = 4096;     // left over from the previous stream

using Clock = std::chrono::steady_clock;

void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = uint8_t(v >> (8 * i)); }
uint32_t get32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }

std::string usbPath(libusb_device *dev)
{
    return std::to_string(libusb_get_bus_number(dev)) + "-" + std::to_string(libusb_get_device_address(dev));
}

class USBLink : public Link
{
public:
    explicit USBLink(const std::string &path)
    {
        if (libusb_init(&ctx) != 0) throw std::runtime_error("libusb_init failed");
        try { open(path); }
        catch (...) { shutdown(); throw; }
    }

    ~USBLink() override
    {
        stopTx();
        stopRx();
        shutdown();
    }

    const char *name() const override { return "usb"; }
    bool slowRegisters() const override { return true; }
    void setByteRate(double bytesPerSec) override { byteRate = bytesPerSec; }

    uint32_t read(uint32_t addr) override { return access(0x01, addr, 0); }
    void write(uint32_t addr, uint32_t value) override { access(0x02, addr, value); }

    /* ---- RX ---- */

    void startRx() override
    {
        libusb_clear_halt(handle, EP_RX);
        write(reg::USB_RX_FIFO_CONTROL, 1);     // empty the FIFO, reset the overflow count
        lastOverflows = 0;
        lastCheck = Clock::now();
        discard = RX_DISCARD;
        std::lock_guard<std::mutex> l(mutex);
        rxOn = true;
        // Short transfers at low rates, so that samples don't arrive late.
        const size_t size = transferSize(RX_SIZE);
        for (size_t i = 0; i < RX_TRANSFERS; i++)
        {
            rx.emplace_back(new Transfer(this, RX_SIZE));
            Transfer &t = *rx.back();
            libusb_fill_bulk_transfer(t.xfer, handle, EP_RX, t.data.data(), int(size), rxDone, &t, 0);
            submit(t);
        }
    }

    void stopRx() override { finish(rx, rxOn, rxReady); }

    size_t readRx(void *data, size_t bytes, long timeoutUs, bool &overflow) override
    {
        overflow = false;
        // The FPGA counts samples dropped because its 32 KB FIFO was full.
        if (Clock::now() - lastCheck > std::chrono::milliseconds(100))
        {
            const uint32_t n = read(reg::USB_RX_FIFO_OVERFLOWS);
            overflow = n != lastOverflows;
            lastOverflows = n;
            lastCheck = Clock::now();
        }
        const auto deadline = Clock::now() + std::chrono::microseconds(timeoutUs);
        uint8_t *out = static_cast<uint8_t *>(data);
        size_t done = 0;
        std::unique_lock<std::mutex> l(mutex);
        while (done == 0)
        {
            if (!cond.wait_until(l, deadline, [&] { return !rxReady.empty() || !error.empty(); })) return 0;
            if (!error.empty()) throw std::runtime_error(error);
            while (done < bytes && !rxReady.empty())
            {
                Transfer &t = *rxReady.front();
                const size_t length = size_t(t.xfer->actual_length) & ~size_t(7);
                const size_t skip = std::min(discard, length - t.offset);
                discard -= skip;
                t.offset += skip;
                const size_t n = std::min(bytes - done, length - t.offset);
                std::memcpy(out + done, t.data.data() + t.offset, n);
                done += n;
                t.offset += n;
                if (t.offset == length)
                {
                    rxReady.pop_front();
                    submit(t);
                }
            }
        }
        return done;
    }

    /* ---- TX: the FPGA sends silence by itself when it has no samples ---- */

    void startTx() override
    {
        libusb_clear_halt(handle, EP_TX);
        std::lock_guard<std::mutex> l(mutex);
        txOn = true;
        txStarted = false;
        txUnderflows = 0;
        txPartial = nullptr;
        for (size_t i = 0; i < TX_TRANSFERS; i++)
        {
            tx.emplace_back(new Transfer(this, TX_SIZE));
            Transfer &t = *tx.back();
            libusb_fill_bulk_transfer(t.xfer, handle, EP_TX, t.data.data(), 0, txDone, &t, 0);
            txFree.push_back(&t);
        }
    }

    void stopTx() override
    {
        txPartial = nullptr;
        finish(tx, txOn, txFree);
    }

    size_t writeTx(const void *data, size_t bytes, long timeoutUs) override
    {
        const uint8_t *in = static_cast<const uint8_t *>(data);
        const auto deadline = Clock::now() + std::chrono::microseconds(timeoutUs);
        const size_t size = transferSize(TX_SIZE);
        size_t done = 0;
        bytes &= ~size_t(7);
        std::unique_lock<std::mutex> l(mutex);
        while (done < bytes)
        {
            if (!txPartial)
            {
                const bool ok = cond.wait_until(l, done ? Clock::now() : deadline,
                    [&] { return !txFree.empty() || !error.empty(); });
                if (!error.empty()) throw std::runtime_error(error);
                if (!ok) break;
                txPartial = txFree.front();
                txFree.pop_front();
                txPartial->offset = 0;
            }
            const size_t n = std::min(bytes - done, size - txPartial->offset);
            std::memcpy(txPartial->data.data() + txPartial->offset, in + done, n);
            txPartial->offset += n;
            done += n;
            if (txPartial->offset == size) sendPartial();
        }
        return done;
    }

    void endTxBurst() override
    {
        std::lock_guard<std::mutex> l(mutex);
        if (txPartial) sendPartial();
        txStarted = false;
    }

    void drainTx(int timeoutMs) override
    {
        endTxBurst();
        std::unique_lock<std::mutex> l(mutex);
        cond.wait_for(l, std::chrono::milliseconds(timeoutMs), [&] { return txInFlight == 0 || !error.empty(); });
        l.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));  // the FPGA's own buffers
    }

    unsigned takeTxUnderflows() override { return txUnderflows.exchange(0); }

private:
    struct Transfer
    {
        Transfer(USBLink *l, size_t size) : link(l), data(size), xfer(libusb_alloc_transfer(0))
        {
            if (!xfer) throw std::runtime_error("libusb: out of memory");
        }
        ~Transfer() { libusb_free_transfer(xfer); }
        USBLink *link;
        std::vector<uint8_t> data;
        libusb_transfer *xfer;
        size_t offset = 0;
        bool busy = false;
    };

    libusb_context *ctx = nullptr;
    libusb_device_handle *handle = nullptr;
    bool claimed = false;
    std::thread events;
    std::atomic<bool> eventsStop{false};
    std::atomic<double> byteRate{20e6};

    std::mutex regMutex;    // one register access at a time
    std::mutex mutex;       // everything below
    std::condition_variable cond;
    std::string error;
    std::vector<std::unique_ptr<Transfer>> rx, tx;
    std::deque<Transfer *> rxReady, txFree;
    Transfer *txPartial = nullptr;
    bool rxOn = false, txOn = false, txStarted = false;
    size_t txInFlight = 0;
    std::atomic<unsigned> txUnderflows{0};

    size_t discard = 0;
    uint32_t lastOverflows = 0;
    Clock::time_point lastCheck;

    // About 2 ms of samples, in whole 512-byte packets.
    size_t transferSize(size_t max) const
    {
        const size_t want = size_t(2e-3 * byteRate / 512) * 512;
        return std::min(max, std::max<size_t>(want, 1024));
    }

    void open(const std::string &path)
    {
        libusb_device **list = nullptr;
        const ssize_t n = libusb_get_device_list(ctx, &list);
        int rc = LIBUSB_ERROR_NO_DEVICE;
        for (ssize_t i = 0; i < n; i++)
        {
            libusb_device_descriptor d;
            if (libusb_get_device_descriptor(list[i], &d) != 0 || d.idVendor != VID || d.idProduct != PID) continue;
            if (!path.empty() && usbPath(list[i]) != path) continue;
            rc = libusb_open(list[i], &handle);
            break;
        }
        if (list) libusb_free_device_list(list, 1);
        if (rc == LIBUSB_ERROR_ACCESS)
            throw std::runtime_error("no permission for the USB device (is 99-spectra-usb.rules installed?)");
        if (rc != 0) throw std::runtime_error(std::string("can't open the USB device: ") + libusb_error_name(rc));
        rc = libusb_claim_interface(handle, 0);
        if (rc != 0) throw std::runtime_error(rc == LIBUSB_ERROR_BUSY ? "the USB device is in use by another program"
            : std::string("can't claim the USB device: ") + libusb_error_name(rc));
        claimed = true;

        // Put both ends back in step, in case an earlier program was interrupted.
        libusb_clear_halt(handle, EP_CMD);
        libusb_clear_halt(handle, EP_REPLY);
        uint8_t stale[64];
        int got = 0;
        while (libusb_bulk_transfer(handle, EP_REPLY, stale, sizeof(stale), &got, 20) == 0) {}

        events = std::thread([this] {
            while (!eventsStop)
            {
                timeval tv = {0, 100000};
                libusb_handle_events_timeout_completed(ctx, &tv, nullptr);
            }
        });
    }

    void shutdown()
    {
        eventsStop = true;
        if (events.joinable()) events.join();
        if (claimed) libusb_release_interface(handle, 0);
        if (handle) libusb_close(handle);
        libusb_exit(ctx);
    }

    uint32_t access(uint8_t op, uint32_t addr, uint32_t value)
    {
        uint8_t cmd[12] = {op}, reply[64];
        put32(cmd + 4, addr);
        put32(cmd + 8, value);
        std::lock_guard<std::mutex> l(regMutex);
        int n = 0;
        int rc = libusb_bulk_transfer(handle, EP_CMD, cmd, sizeof(cmd), &n, REG_TIMEOUT_MS);
        if (rc == 0) rc = libusb_bulk_transfer(handle, EP_REPLY, reply, sizeof(reply), &n, REG_TIMEOUT_MS);
        if (rc == LIBUSB_ERROR_TIMEOUT)
            throw std::runtime_error("no reply to USB register access (bitstreams built before the "
                                     "December 2026 USB fix don't support it)");
        if (rc != 0) throw std::runtime_error(std::string("USB register access: ") + libusb_error_name(rc));
        if (n != 8 || get32(reply) != 0) throw std::runtime_error("USB register access failed");
        return get32(reply + 4);
    }

    // The functions below are called with the mutex held.

    void submit(Transfer &t)
    {
        t.offset = 0;
        const int rc = libusb_submit_transfer(t.xfer);
        t.busy = rc == 0;
        if (rc != 0) fail(libusb_error_name(rc));
    }

    void fail(const std::string &what)
    {
        if (error.empty()) error = "USB streaming: " + what;
        cond.notify_all();
    }

    void sendPartial()
    {
        if (txStarted && txInFlight == 0) txUnderflows++;
        txStarted = true;
        Transfer &t = *txPartial;
        txPartial = nullptr;
        t.xfer->length = int(t.offset);
        submit(t);
        if (t.busy) txInFlight++;
    }

    void finish(std::vector<std::unique_ptr<Transfer>> &all, bool &on, std::deque<Transfer *> &list)
    {
        std::unique_lock<std::mutex> l(mutex);
        on = false;
        for (auto &t : all) if (t->busy) libusb_cancel_transfer(t->xfer);
        cond.wait(l, [&] { return std::none_of(all.begin(), all.end(),
            [](const std::unique_ptr<Transfer> &t) { return t->busy; }); });
        list.clear();
        all.clear();
        error.clear();
    }

    static void LIBUSB_CALL rxDone(libusb_transfer *x)
    {
        Transfer &t = *static_cast<Transfer *>(x->user_data);
        USBLink &s = *t.link;
        std::lock_guard<std::mutex> l(s.mutex);
        t.busy = false;
        if (s.rxOn && x->status == LIBUSB_TRANSFER_COMPLETED) s.rxReady.push_back(&t);
        else if (s.rxOn) s.fail(x->status == LIBUSB_TRANSFER_NO_DEVICE ? "the board was unplugged" : "RX transfer failed");
        s.cond.notify_all();
    }

    static void LIBUSB_CALL txDone(libusb_transfer *x)
    {
        Transfer &t = *static_cast<Transfer *>(x->user_data);
        USBLink &s = *t.link;
        std::lock_guard<std::mutex> l(s.mutex);
        t.busy = false;
        s.txInFlight--;
        s.txFree.push_back(&t);
        if (s.txOn && x->status != LIBUSB_TRANSFER_COMPLETED)
            s.fail(x->status == LIBUSB_TRANSFER_NO_DEVICE ? "the board was unplugged" : "TX transfer failed");
        s.cond.notify_all();
    }
};

} // namespace

std::unique_ptr<Link> openUSB(const std::string &path)
{
    return std::unique_ptr<Link>(new USBLink(path));
}

std::vector<FoundDevice> findUSB()
{
    std::vector<FoundDevice> found;
    libusb_context *ctx = nullptr;
    if (libusb_init(&ctx) != 0) return found;
    libusb_device **list = nullptr;
    const ssize_t n = libusb_get_device_list(ctx, &list);
    for (ssize_t i = 0; i < n; i++)
    {
        libusb_device_descriptor d;
        if (libusb_get_device_descriptor(list[i], &d) == 0 && d.idVendor == VID && d.idProduct == PID)
            found.push_back({"usb", usbPath(list[i]), ""});
    }
    if (list) libusb_free_device_list(list, 1);
    libusb_exit(ctx);
    for (FoundDevice &d : found)
        try { d.serial = readSerial(*openUSB(d.path)); } catch (const std::exception &) {}
    return found;
}
