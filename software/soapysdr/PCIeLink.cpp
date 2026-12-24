// Spectra SDR: PCIe access through spectra.ko.
// SPDX-License-Identifier: BSD-2-Clause
#include "Link.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <thread>

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

// From the driver's litepcie.h and config.h.
struct ioctl_reg  { uint32_t addr, val; uint8_t is_write; };
struct ioctl_dma  { uint8_t enable; int64_t hw_count, sw_count; };
struct ioctl_lock { uint8_t reader_request, writer_request, reader_release, writer_release,
                            reader_status, writer_status; };
struct ioctl_mmap { uint64_t tx_offset, tx_size, tx_count, rx_offset, rx_size, rx_count; };
#define SPECTRA_IOCTL_REG        _IOWR('S',  0, struct ioctl_reg)
#define SPECTRA_IOCTL_DMA_WRITER _IOWR('S', 21, struct ioctl_dma)   // board -> PC (RX)
#define SPECTRA_IOCTL_DMA_READER _IOWR('S', 22, struct ioctl_dma)   // PC -> board (TX)
#define SPECTRA_IOCTL_MMAP_INFO  _IOR ('S', 24, struct ioctl_mmap)
#define SPECTRA_IOCTL_LOCK       _IOWR('S', 25, struct ioctl_lock)

constexpr int64_t BUF_COUNT = 256;
constexpr size_t  BUF_SIZE  = 8192;
constexpr size_t  MAP_SIZE  = BUF_COUNT * BUF_SIZE;

std::string errnoText(const std::string &what)
{
    return what + ": " + std::strerror(errno);
}

using Clock = std::chrono::steady_clock;

class PCIeLink : public Link
{
public:
    explicit PCIeLink(const std::string &path)
    {
        fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) throw std::runtime_error(errnoText("can't open " + path));
    }

    ~PCIeLink() override
    {
        try { stopTx(); } catch (...) {}
        try { stopRx(); } catch (...) {}
        ::close(fd);
    }

    const char *name() const override { return "pcie"; }
    bool slowRegisters() const override { return false; }

    uint32_t read(uint32_t addr) override
    {
        ioctl_reg m = {addr, 0, 0};
        if (::ioctl(fd, SPECTRA_IOCTL_REG, &m) != 0) throw std::runtime_error(errnoText("PCIe register read"));
        return m.val;
    }

    void write(uint32_t addr, uint32_t value) override
    {
        ioctl_reg m = {addr, value, 1};
        if (::ioctl(fd, SPECTRA_IOCTL_REG, &m) != 0) throw std::runtime_error(errnoText("PCIe register write"));
    }

    void setByteRate(double bytesPerSec) override { byteRate = bytesPerSec; }

    /* ---- RX: the board fills 256 buffers in a loop, we copy them out ---- */

    void startRx() override
    {
        lock(false, true);
        rxMap = map(false);
        rxCount = rxSoft = 0;
        rxOffset = 0;
        dma(SPECTRA_IOCTL_DMA_WRITER, true);
        rxOn = true;
    }

    void stopRx() override
    {
        if (!rxMap) return;
        if (rxOn) dma(SPECTRA_IOCTL_DMA_WRITER, false);
        rxOn = false;
        ::munmap(rxMap, MAP_SIZE);
        rxMap = nullptr;
        lock(false, false);
    }

    size_t readRx(void *data, size_t bytes, long timeoutUs, bool &overflow) override
    {
        overflow = false;
        const auto deadline = Clock::now() + std::chrono::microseconds(timeoutUs);
        for (;;)
        {
            advance(reg::DMA_WRITER_LOOP_STATUS, rxCount);
            // Leave room for the buffers that get filled while we copy.
            if (rxCount - rxSoft > BUF_COUNT - 48)
            {
                rxSoft = rxCount;
                rxOffset = 0;
                overflow = true;
            }
            if (rxCount > rxSoft) break;
            if (Clock::now() >= deadline) return 0;
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
        uint8_t *out = static_cast<uint8_t *>(data);
        size_t done = 0;
        while (done < bytes && rxSoft < rxCount)
        {
            const size_t n = std::min(bytes - done, BUF_SIZE - rxOffset);
            std::memcpy(out + done, rxMap + (rxSoft % BUF_COUNT) * BUF_SIZE + rxOffset, n);
            done += n;
            rxOffset += n;
            if (rxOffset == BUF_SIZE) { rxOffset = 0; rxSoft++; }
        }
        return done;
    }

    /* ---- TX: the board plays 256 buffers in a loop, a thread keeps the ones
       ahead of it filled, with silence if the application is late ---- */

    void startTx() override
    {
        lock(true, true);
        txMap = map(true);
        txStop = false;
        txEnd = false;
        txRunning = false;
        txUnderflows = 0;
        queue.clear();
        txThread = std::thread(&PCIeLink::txLoop, this);
        // Real-time priority, if the system allows it. If this thread is held up
        // for longer than the 2 MB ring lasts, the board repeats what is in it.
        sched_param sp = {};
        sp.sched_priority = 10;
        (void)pthread_setschedparam(txThread.native_handle(), SCHED_RR, &sp);
    }

    void stopTx() override
    {
        if (!txMap) return;
        {
            std::lock_guard<std::mutex> l(txMutex);
            txStop = true;
        }
        txCond.notify_all();
        if (txThread.joinable()) txThread.join();
        ::munmap(txMap, MAP_SIZE);
        txMap = nullptr;
        lock(true, false);
    }

    size_t writeTx(const void *data, size_t bytes, long timeoutUs) override
    {
        const uint8_t *in = static_cast<const uint8_t *>(data);
        const size_t limit = txTarget() * BUF_SIZE;
        std::unique_lock<std::mutex> l(txMutex);
        if (!txCond.wait_for(l, std::chrono::microseconds(timeoutUs),
                             [&] { return queued() < limit || !txError.empty(); })) return 0;
        if (!txError.empty()) throw std::runtime_error(txError);
        const size_t n = std::min(bytes, limit - queued()) & ~size_t(7);
        size_t done = 0;
        while (done < n)
        {
            if (queue.empty() || queue.back().size() == BUF_SIZE)
            {
                queue.emplace_back();
                queue.back().reserve(BUF_SIZE);
            }
            const size_t k = std::min(n - done, BUF_SIZE - queue.back().size());
            queue.back().insert(queue.back().end(), in + done, in + done + k);
            done += k;
        }
        txEnd = false;
        l.unlock();
        txCond.notify_all();
        return n;
    }

    void endTxBurst() override
    {
        {
            std::lock_guard<std::mutex> l(txMutex);
            txEnd = true;
        }
        txCond.notify_all();
    }

    void drainTx(int timeoutMs) override
    {
        endTxBurst();
        std::unique_lock<std::mutex> l(txMutex);
        txCond.wait_for(l, std::chrono::milliseconds(timeoutMs),
            [&] { return (queue.empty() && !txRunning) || !txError.empty(); });
    }

    unsigned takeTxUnderflows() override { return txUnderflows.exchange(0); }

private:
    int fd = -1;
    std::atomic<double> byteRate{120e6};

    uint8_t *rxMap = nullptr;
    int64_t rxCount = 0, rxSoft = 0;
    size_t rxOffset = 0;
    bool rxOn = false;

    uint8_t *txMap = nullptr;
    std::thread txThread;
    std::mutex txMutex;
    std::condition_variable txCond;
    std::deque<std::vector<uint8_t>> queue;
    bool txStop = false, txEnd = false, txRunning = false;
    std::string txError;
    std::atomic<unsigned> txUnderflows{0};

    size_t queued() const
    {
        return queue.empty() ? 0 : (queue.size() - 1) * BUF_SIZE + queue.back().size();
    }

    // Silence is added when fewer than txMinimum() buffers are ready: 10 ms,
    // plus what the board reads ahead.
    int64_t txMinimum() const { return std::min<int64_t>(128, 6 + int64_t(10e-3 * byteRate / BUF_SIZE)); }
    int64_t txTarget() const { return txMinimum() + std::max<int64_t>(4, txMinimum() / 2); }

    void lock(bool tx, bool take)
    {
        ioctl_lock m = {};
        (tx ? (take ? m.reader_request : m.reader_release)
            : (take ? m.writer_request : m.writer_release)) = 1;
        if (::ioctl(fd, SPECTRA_IOCTL_LOCK, &m) != 0) throw std::runtime_error(errnoText("PCIe DMA lock"));
        if (take && !(tx ? m.reader_status : m.writer_status))
            throw std::runtime_error(std::string(tx ? "TX" : "RX") + " is in use by another program");
    }

    uint8_t *map(bool tx)
    {
        ioctl_mmap m = {};
        if (::ioctl(fd, SPECTRA_IOCTL_MMAP_INFO, &m) != 0) throw std::runtime_error(errnoText("PCIe DMA info"));
        if (m.rx_size != BUF_SIZE || m.rx_count != BUF_COUNT || m.tx_size != BUF_SIZE || m.tx_count != BUF_COUNT)
            throw std::runtime_error("spectra.ko uses a different buffer layout, rebuild the driver and this plugin");
        void *p = ::mmap(nullptr, MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, tx ? m.tx_offset : m.rx_offset);
        if (p == MAP_FAILED) throw std::runtime_error(errnoText("PCIe DMA mmap"));
        return static_cast<uint8_t *>(p);
    }

    void dma(unsigned long request, bool enable)
    {
        ioctl_dma m = {};
        m.enable = enable;
        if (::ioctl(fd, request, &m) != 0) throw std::runtime_error(errnoText("PCIe DMA enable"));
    }

    // Buffers finished since the start. The hardware counts [31:16] loops and
    // [15:0] buffers, so its total wraps at 2^24.
    void advance(uint32_t addr, int64_t &count)
    {
        const uint32_t v = read(addr);
        const uint32_t now = ((v >> 16) * uint32_t(BUF_COUNT) + (v & 0xffff)) & 0xffffff;
        count += (now - uint32_t(count)) & 0xffffff;
    }

    void txLoop()
    {
        try { txWork(); }
        catch (const std::exception &e)
        {
            std::lock_guard<std::mutex> l(txMutex);
            txError = e.what();
        }
        txCond.notify_all();
        try { if (txRunning) dma(SPECTRA_IOCTL_DMA_READER, false); } catch (...) {}
        txRunning = false;
    }

    void txWork()
    {
        int64_t hw = 0, sw = 0, cleared = 0, lastData = 0;
        bool late = false;
        std::unique_lock<std::mutex> l(txMutex);
        while (!txStop)
        {
            if (!txRunning)
            {
                // Collect enough to start without a gap, or a whole short burst.
                txCond.wait(l, [&] {
                    return txStop || (int64_t(queued() / BUF_SIZE) >= txMinimum()) || (txEnd && !queue.empty()); });
                if (txStop) return;
                hw = sw = cleared = lastData = 0;
                late = false;
                std::memset(txMap, 0, MAP_SIZE);
            }
            else
            {
                l.unlock();
                advance(reg::DMA_READER_LOOP_STATUS, hw);
                // Clear what was played: if this thread is ever held up, the board
                // sends silence and not old samples. The last ones may still be read.
                for (cleared = std::max(cleared, hw - BUF_COUNT); cleared < hw - 2; cleared++)
                    std::memset(txMap + (cleared % BUF_COUNT) * BUF_SIZE, 0, BUF_SIZE);
                l.lock();
                // Everything was sent, also from the board's FIFOs: stop until the next burst.
                if (txEnd && queue.empty() && hw > lastData + 5)
                {
                    l.unlock();
                    dma(SPECTRA_IOCTL_DMA_READER, false);
                    l.lock();
                    txRunning = false;
                    txCond.notify_all();
                    continue;
                }
            }

            if (txRunning && sw < hw + 3)
            {
                // Held up for too long: continue ahead of the board.
                sw = hw + 3;
                if (!txEnd && !late) { late = true; txUnderflows++; }
            }
            while (sw - hw < txTarget())
            {
                uint8_t *slot = txMap + (sw % BUF_COUNT) * BUF_SIZE;
                const bool complete = !queue.empty() && (queue.front().size() == BUF_SIZE || txEnd);
                if (complete || (sw - hw < txMinimum() && !queue.empty()))
                {
                    std::vector<uint8_t> &b = queue.front();
                    std::memcpy(slot, b.data(), b.size());
                    std::memset(slot + b.size(), 0, BUF_SIZE - b.size());
                    if (!complete && !late) { late = true; txUnderflows++; }
                    else if (complete) late = false;
                    queue.pop_front();
                    lastData = sw + 1;
                }
                else if (sw - hw < txMinimum())
                {
                    std::memset(slot, 0, BUF_SIZE);
                    if (!txEnd && !late) { late = true; txUnderflows++; }
                }
                else break;
                sw++;
            }
            txCond.notify_all();

            if (!txRunning)
            {
                l.unlock();
                dma(SPECTRA_IOCTL_DMA_READER, true);
                l.lock();
                txRunning = true;
            }
            txCond.wait_for(l, std::chrono::microseconds(500), [&] { return txStop; });
        }
    }
};

} // namespace

std::unique_ptr<Link> openPCIe(const std::string &path)
{
    return std::unique_ptr<Link>(new PCIeLink(path));
}

std::vector<FoundDevice> findPCIe()
{
    std::vector<FoundDevice> found;
    for (int i = 0; i < 16; i++)
    {
        const std::string path = "/dev/spectra" + std::to_string(i);
        if (::access(path.c_str(), F_OK) != 0) continue;
        FoundDevice d{"pcie", path, ""};
        try { d.serial = readSerial(*openPCIe(path)); } catch (const std::exception &) {}
        found.push_back(d);
    }
    return found;
}
