// Spectra SDR: SoapySDR device.
// SPDX-License-Identifier: BSD-2-Clause
#include "SpectraDevice.hpp"
#include "radio.h"

#include <SoapySDR/Formats.hpp>
#include <SoapySDR/Logger.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

namespace {

constexpr double RATE_MIN      = 25e6 / 48;     // slowest ADC clock, all filters on
constexpr double RATE_MAX      = 61.44e6;       // the AD9361's limit, also with two channels
constexpr double USB_BYTE_RATE = 40e6;          // about what USB 2.0 can carry
constexpr double TX_GAIN_MAX   = 89.75;         // = no attenuation
constexpr int    RX_GAIN_MAX   = 76;
constexpr size_t FRAME         = 8;             // bytes, see Link.hpp
constexpr size_t STAGING       = 65536;

// The AD9361 driver only passes a number to its SPI functions.
std::mutex devicesMutex;
SpectraDevice *devices[256];

void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

int16_t clamp12(float v) { return int16_t(std::lrintf(std::max(-2048.0f, std::min(2047.0f, v)))); }

} // namespace

extern "C" int spectra_spi_write(uint8_t id, uint16_t reg, uint8_t value)
{
    return devices[id]->spi(1u << 23 | uint32_t(reg) << 8 | value, nullptr) ? 0 : -1;
}

extern "C" int spectra_spi_read(uint8_t id, uint16_t reg, uint8_t *value)
{
    return devices[id]->spi(uint32_t(reg) << 8, value) ? 0 : -1;
}

std::string readSerial(Link &link)
{
    char s[24];
    std::snprintf(s, sizeof(s), "%08x%08x", unsigned(link.read(reg::DNA_ID)), unsigned(link.read(reg::DNA_ID + 4)));
    return s;
}

/* ---- Radio ---- */

SpectraDevice::SpectraDevice(const FoundDevice &f) : link(f.link == "pcie" ? openPCIe(f.path) : openUSB(f.path)), found(f)
{
    for (int i = 0; i < 64; i++)
    {
        const char c = char(link->read(reg::IDENTIFIER + 4 * i));
        if (c == 0) break;
        firmware += c;
    }
    if (firmware.compare(0, 11, "Spectra SDR") != 0)
        throw std::runtime_error("this isn't a Spectra SDR bitstream (identifier \"" + firmware + "\")");
    {
        std::lock_guard<std::mutex> l(devicesMutex);
        while (id < 255 && devices[id]) id++;
        if (devices[id]) throw std::runtime_error("too many devices open");
        devices[id] = this;
    }
    try
    {
        // LiteX-M2SDR's defaults, replaced by calibrateDelays().
        delay[SOAPY_SDR_RX].clk = 2; delay[SOAPY_SDR_RX].data = 3;
        delay[SOAPY_SDR_TX].clk = 0; delay[SOAPY_SDR_TX].data = 5;
        initRadio(true);
        // Test at the fastest interface clock. If that fails, slower rates can still work.
        if (!calibrateDelays(61440000) && !calibrateDelays(30720000))
            SoapySDR::log(SOAPY_SDR_WARNING, "Spectra: the data interface to the AD9361 fails its test, samples may be wrong");
        applySettings();
    }
    catch (...)
    {
        radio_free(phy);
        std::lock_guard<std::mutex> l(devicesMutex);
        devices[id] = nullptr;
        throw;
    }
}

SpectraDevice::~SpectraDevice()
{
    for (Stream *s : streams) if (s) closeStream(reinterpret_cast<SoapySDR::Stream *>(s));
    // Leave the radio in reset, so that it doesn't keep transmitting its carrier.
    try { link->write(reg::AD9361_CONFIG, 0b10); } catch (const std::exception &) {}
    radio_free(phy);
    std::lock_guard<std::mutex> l(devicesMutex);
    devices[id] = nullptr;
}

bool SpectraDevice::spi(uint32_t frame, uint8_t *value) noexcept
{
    try
    {
        link->write(reg::AD9361_SPI_MOSI, frame);
        link->write(reg::AD9361_SPI_CONTROL, 24 << 8 | 1);
        // Over USB the transfer has finished long before we could ask.
        if (!link->slowRegisters())
        {
            int tries = 1000;
            while (!(link->read(reg::AD9361_SPI_STATUS) & 1))
                if (--tries == 0) throw std::runtime_error("AD9361 SPI timeout");
        }
        if (value) *value = uint8_t(link->read(reg::AD9361_SPI_MISO));
        return true;
    }
    catch (const std::exception &e)
    {
        if (spiError.empty()) spiError = e.what();
        return false;
    }
}

void SpectraDevice::check(int rc, const char *what)
{
    std::string e;
    std::swap(e, spiError);
    if (!e.empty()) throw std::runtime_error(std::string(what) + ": " + e);
    if (rc < 0) throw std::runtime_error(std::string(what) + " failed (AD9361 driver error " + std::to_string(rc) + ")");
}

void SpectraDevice::initRadio(bool two)
{
    radio_free(phy);
    phy = nullptr;
    spiError.clear();
    link->write(reg::AD9361_PRBS_TX, 0);
    link->write(reg::AD9361_BITMODE, 0);
    link->write(reg::AD9361_PHY_CONTROL, two ? 0 : 1);
    link->write(reg::AD9361_CONFIG, 0b10);  // reset
    sleepMs(2);
    link->write(reg::AD9361_CONFIG, 0b11);
    sleepMs(5);

    radio_config c = {};
    c.id = id;
    c.two_channels = two;
    c.rx_lo = lo[SOAPY_SDR_RX];
    c.tx_lo = lo[SOAPY_SDR_TX];
    c.rx_clk_delay = delay[SOAPY_SDR_RX].clk; c.rx_data_delay = delay[SOAPY_SDR_RX].data;
    c.tx_clk_delay = delay[SOAPY_SDR_TX].clk; c.tx_data_delay = delay[SOAPY_SDR_TX].data;
    check(radio_init(&phy, &c), "AD9361 setup");
    twoChannels = two;
}

void SpectraDevice::applySettings()
{
    check(radio_set_rate(phy, uint32_t(rate)), "setting the sample rate");
    link->setByteRate(rate * (twoChannels ? 8 : 4));
    applyBandwidth(SOAPY_SDR_RX);
    applyBandwidth(SOAPY_SDR_TX);
    for (int ch = 0; ch < (twoChannels ? 2 : 1); ch++)
    {
        check(radio_set_agc(phy, ch, agc[ch]), "setting the gain mode");
        if (!agc[ch]) check(radio_set_rx_gain(phy, ch, int(rxGain[ch])), "setting the RX gain");
        check(radio_set_tx_attenuation(phy, ch, uint32_t((TX_GAIN_MAX - txGain[ch]) * 1000)), "setting the TX gain");
    }
    applyLoopback();
}

void SpectraDevice::applyBandwidth(int direction)
{
    const double bw = bandwidth[direction] > 0 ? bandwidth[direction] : rate;
    check(radio_set_bandwidth(phy, direction == SOAPY_SDR_TX, uint32_t(std::max(200e3, std::min(56e6, bw)))),
        "setting the bandwidth");
}

void SpectraDevice::applyLoopback()
{
    link->write(reg::AD9361_PHY_CONTROL, (twoChannels ? 0 : 1) | (loopback == "fpga" ? 2 : 0));
    check(radio_loopback(phy, loopback == "ad9361"), "setting the loopback");
}

// Finds the best clock/data delays between the FPGA and the AD9361 with a test
// pattern. Position p: data delayed by p steps, or the clock by -p steps.
bool SpectraDevice::calibrateDelays(uint32_t testRate)
{
    bool good = true;
    check(radio_set_rate(phy, testRate), "setting the sample rate");
    for (int direction : {SOAPY_SDR_RX, SOAPY_SDR_TX})
    {
        const bool tx = direction == SOAPY_SDR_TX;
        // RX: the AD9361 sends the pattern. TX: the FPGA does, the AD9361 loops it back.
        check(tx ? radio_loopback(phy, 1) : radio_prbs_rx(phy, 1), "starting the interface test");
        int best = 0, bestLength = 0, length = 0;
        for (int p = -15; p <= 16; p++)
        {
            bool ok = false;
            if (p <= 15)
            {
                check(radio_set_delay(phy, tx, uint8_t(std::max(0, -p)), uint8_t(std::max(0, p))), "interface test");
                if (tx)
                {
                    link->write(reg::AD9361_PRBS_TX, 0);
                    sleepMs(1);
                    link->write(reg::AD9361_PRBS_TX, 1);
                }
                sleepMs(5);     // the pattern repeats every 2.1 ms
                ok = link->read(reg::AD9361_PRBS_RX) & 1;
            }
            if (ok) { length++; continue; }
            if (length > bestLength) { bestLength = length; best = p - 1 - (length - 1) / 2; }
            length = 0;
        }
        if (tx) link->write(reg::AD9361_PRBS_TX, 0);
        check(tx ? radio_loopback(phy, 0) : radio_prbs_rx(phy, 0), "stopping the interface test");
        const char *name = tx ? "TX" : "RX";
        if (bestLength > 0)
        {
            delay[direction].clk = uint8_t(std::max(0, -best));
            delay[direction].data = uint8_t(std::max(0, best));
            SoapySDR::logf(SOAPY_SDR_DEBUG, "Spectra: %s interface delay: clock %d, data %d (%d settings work)",
                name, delay[direction].clk, delay[direction].data, bestLength);
        }
        else
        {
            SoapySDR::logf(SOAPY_SDR_WARNING, "Spectra: the %s data interface to the AD9361 fails its test at %.2f MSPS",
                name, testRate / 1e6);
            good = false;
        }
        check(radio_set_delay(phy, tx, delay[direction].clk, delay[direction].data), "setting the interface delay");
    }
    return good;
}

void SpectraDevice::checkChannel(size_t ch)
{
    if (ch > 1) throw std::runtime_error("channel " + std::to_string(ch) + " doesn't exist");
}

SoapySDR::Kwargs SpectraDevice::getHardwareInfo() const
{
    return {{"link", found.link}, {"path", found.path}, {"serial", found.serial}, {"gateware", firmware}};
}

/* ---- Antennas ---- */

std::vector<std::string> SpectraDevice::listAntennas(const int direction, const size_t ch) const
{
    checkChannel(ch);
    return {getAntenna(direction, ch)};
}

void SpectraDevice::setAntenna(const int direction, const size_t ch, const std::string &name)
{
    // Only the "A" ports of the AD9361 are connected. "RX" and "TX" are what
    // applications with a default antenna name send.
    if (!name.empty() && name != getAntenna(direction, ch) && name != "RX" && name != "TX")
        throw std::runtime_error("antenna " + name + " doesn't exist");
}

std::string SpectraDevice::getAntenna(const int direction, const size_t ch) const
{
    return std::string(direction == SOAPY_SDR_TX ? "TX" : "RX") + (ch == 0 ? "1A" : "2A");
}

/* ---- Gains ---- */

std::vector<std::string> SpectraDevice::listGains(const int direction, const size_t) const
{
    return {direction == SOAPY_SDR_TX ? "ATT" : "PGA"};
}

SoapySDR::Range SpectraDevice::getGainRange(const int direction, const size_t) const
{
    return direction == SOAPY_SDR_TX ? SoapySDR::Range(0, TX_GAIN_MAX, 0.25) : SoapySDR::Range(0, RX_GAIN_MAX, 1);
}

void SpectraDevice::setGainMode(const int direction, const size_t ch, const bool automatic)
{
    checkChannel(ch);
    if (direction != SOAPY_SDR_RX) return;
    std::lock_guard<std::recursive_mutex> l(mutex);
    agc[ch] = automatic;
    if (!usable(ch)) return;
    check(radio_set_agc(phy, int(ch), automatic), "setting the gain mode");
    if (!automatic) check(radio_set_rx_gain(phy, int(ch), int(rxGain[ch])), "setting the RX gain");
}

bool SpectraDevice::getGainMode(const int direction, const size_t ch) const
{
    checkChannel(ch);
    std::lock_guard<std::recursive_mutex> l(mutex);
    return direction == SOAPY_SDR_RX && agc[ch];
}

void SpectraDevice::setGain(const int direction, const size_t ch, const double value)
{
    checkChannel(ch);
    std::lock_guard<std::recursive_mutex> l(mutex);
    if (direction == SOAPY_SDR_TX)
    {
        txGain[ch] = std::max(0.0, std::min(TX_GAIN_MAX, std::round(value * 4) / 4));
        if (usable(ch)) check(radio_set_tx_attenuation(phy, int(ch), uint32_t((TX_GAIN_MAX - txGain[ch]) * 1000)),
            "setting the TX gain");
        return;
    }
    rxGain[ch] = std::max(0.0, std::min(double(RX_GAIN_MAX), std::round(value)));
    // Setting a gain means the user doesn't want the automatic one.
    if (agc[ch]) setGainMode(direction, ch, false);
    else if (usable(ch)) check(radio_set_rx_gain(phy, int(ch), int(rxGain[ch])), "setting the RX gain");
}

double SpectraDevice::getGain(const int direction, const size_t ch) const
{
    checkChannel(ch);
    std::lock_guard<std::recursive_mutex> l(mutex);
    if (direction == SOAPY_SDR_TX) return txGain[ch];
    int db = int(rxGain[ch]);
    if (agc[ch] && usable(ch)) const_cast<SpectraDevice *>(this)->check(radio_get_rx_gain(phy, int(ch), &db), "reading the RX gain");
    return db;
}

/* ---- Frequency: one LO per direction, shared by both channels ---- */

SoapySDR::RangeList SpectraDevice::getFrequencyRange(const int, const size_t) const
{
    return {SoapySDR::Range(70e6, 6e9)};
}

void SpectraDevice::setFrequency(const int direction, const size_t ch, const double hz, const SoapySDR::Kwargs &)
{
    checkChannel(ch);
    if (!(hz >= 70e6 && hz <= 6e9)) throw std::runtime_error("the frequency must be between 70 MHz and 6 GHz");
    std::lock_guard<std::recursive_mutex> l(mutex);
    check(radio_set_lo(phy, direction == SOAPY_SDR_TX, uint64_t(hz)), "setting the frequency");
    lo[direction] = uint64_t(hz);
}

void SpectraDevice::setFrequency(const int direction, const size_t ch, const std::string &name, const double hz,
    const SoapySDR::Kwargs &args)
{
    if (name != "RF") throw std::runtime_error("frequency element " + name + " doesn't exist");
    setFrequency(direction, ch, hz, args);
}

double SpectraDevice::getFrequency(const int direction, const size_t ch) const
{
    checkChannel(ch);
    std::lock_guard<std::recursive_mutex> l(mutex);
    uint64_t hz = 0;
    const_cast<SpectraDevice *>(this)->check(radio_get_lo(phy, direction == SOAPY_SDR_TX, &hz), "reading the frequency");
    return double(hz);
}

/* ---- Sample rate: shared by RX and TX ---- */

SoapySDR::RangeList SpectraDevice::getSampleRateRange(const int, const size_t) const
{
    return {SoapySDR::Range(std::ceil(RATE_MIN), RATE_MAX)};
}

std::vector<double> SpectraDevice::listSampleRates(const int, const size_t) const
{
    return {1e6, 1.92e6, 2e6, 2.4e6, 3.84e6, 4e6, 5e6, 7.68e6, 10e6, 15.36e6, 20e6, 30.72e6, 40e6, 50e6, 61.44e6};
}

void SpectraDevice::setSampleRate(const int, const size_t ch, const double value)
{
    checkChannel(ch);
    std::lock_guard<std::recursive_mutex> l(mutex);
    if (!(value >= RATE_MIN) || value > RATE_MAX)
        throw std::runtime_error("the sample rate must be between 0.521 and 61.44 MSPS");
    if (found.link == "usb" && value * (twoChannels ? 8 : 4) > USB_BYTE_RATE)
        SoapySDR::log(SOAPY_SDR_WARNING, "Spectra: this sample rate is probably too high for USB 2.0, expect lost samples");
    if (uint32_t(value) != uint32_t(rate))
    {
        check(radio_set_rate(phy, uint32_t(std::lround(value))), "setting the sample rate");
        rate = value;
    }
    link->setByteRate(rate * (twoChannels ? 8 : 4));
    applyBandwidth(SOAPY_SDR_RX);
    applyBandwidth(SOAPY_SDR_TX);
}

double SpectraDevice::getSampleRate(const int, const size_t) const
{
    std::lock_guard<std::recursive_mutex> l(mutex);
    uint32_t hz = 0;
    const_cast<SpectraDevice *>(this)->check(radio_get_rate(phy, &hz), "reading the sample rate");
    return hz;
}

SoapySDR::RangeList SpectraDevice::getBandwidthRange(const int, const size_t) const
{
    return {SoapySDR::Range(200e3, 56e6)};
}

void SpectraDevice::setBandwidth(const int direction, const size_t ch, const double hz)
{
    checkChannel(ch);
    std::lock_guard<std::recursive_mutex> l(mutex);
    bandwidth[direction] = std::max(0.0, hz);
    applyBandwidth(direction);
}

double SpectraDevice::getBandwidth(const int direction, const size_t) const
{
    std::lock_guard<std::recursive_mutex> l(mutex);
    uint32_t hz = 0;
    const_cast<SpectraDevice *>(this)->check(radio_get_bandwidth(phy, direction == SOAPY_SDR_TX, &hz), "reading the bandwidth");
    return hz;
}

/* ---- Sensors and settings ---- */

SoapySDR::ArgInfo SpectraDevice::getSensorInfo(const std::string &key) const
{
    SoapySDR::ArgInfo a;
    a.key = key;
    a.name = "FPGA temperature";
    a.units = "C";
    a.type = SoapySDR::ArgInfo::FLOAT;
    return a;
}

std::string SpectraDevice::readSensor(const std::string &key) const
{
    if (key != "fpga_temp") throw std::runtime_error("sensor " + key + " doesn't exist");
    char s[16];
    std::snprintf(s, sizeof(s), "%.1f", link->read(reg::XADC_TEMPERATURE) * 503.975 / 4096 - 273.15);
    return s;
}

SoapySDR::ArgInfoList SpectraDevice::getSettingInfo() const
{
    SoapySDR::ArgInfo a;
    a.key = "loopback";
    a.value = "off";
    a.name = "Loopback";
    a.description = "Send TX samples back to RX, in the FPGA or in the AD9361's digital part (for testing)";
    a.type = SoapySDR::ArgInfo::STRING;
    a.options = {"off", "fpga", "ad9361"};
    return {a};
}

void SpectraDevice::writeSetting(const std::string &key, const std::string &value)
{
    if (key != "loopback" || (value != "off" && value != "fpga" && value != "ad9361"))
        throw std::runtime_error("unknown setting " + key + "=" + value);
    std::lock_guard<std::recursive_mutex> l(mutex);
    loopback = value;
    applyLoopback();
}

std::string SpectraDevice::readSetting(const std::string &key) const
{
    if (key != "loopback") throw std::runtime_error("unknown setting " + key);
    std::lock_guard<std::recursive_mutex> l(mutex);
    return loopback;
}

/* ---- Streaming ---- */

struct SpectraDevice::Stream
{
    int direction;
    enum { CF32, CS16, CS8 } format;
    std::vector<size_t> channels;
    bool active = false;
    std::vector<uint8_t> staging;
    size_t begin = 0, end = 0;      // unread bytes in staging
    bool overflow = false;

    size_t sampleBytes() const { return format == CF32 ? 8 : format == CS16 ? 4 : 2; }

    void fromBoard(const int16_t *in, void *out, size_t i) const
    {
        if (format == CF32)
        {
            float *o = static_cast<float *>(out) + 2 * i;
            o[0] = in[0] * (1.0f / 2048); o[1] = in[1] * (1.0f / 2048);
        }
        else if (format == CS16)
        {
            int16_t *o = static_cast<int16_t *>(out) + 2 * i;
            o[0] = in[0]; o[1] = in[1];
        }
        else
        {
            int8_t *o = static_cast<int8_t *>(out) + 2 * i;
            o[0] = int8_t(in[0] >> 4); o[1] = int8_t(in[1] >> 4);
        }
    }

    void toBoard(const void *in, size_t i, int16_t *out) const
    {
        if (format == CF32)
        {
            const float *p = static_cast<const float *>(in) + 2 * i;
            out[0] = clamp12(p[0] * 2048); out[1] = clamp12(p[1] * 2048);
        }
        else if (format == CS16)
        {
            const int16_t *p = static_cast<const int16_t *>(in) + 2 * i;
            for (int k = 0; k < 2; k++) out[k] = std::max<int16_t>(-2048, std::min<int16_t>(2047, p[k]));
        }
        else
        {
            const int8_t *p = static_cast<const int8_t *>(in) + 2 * i;
            out[0] = int16_t(p[0] * 16); out[1] = int16_t(p[1] * 16);
        }
    }
};

std::vector<std::string> SpectraDevice::getStreamFormats(const int, const size_t) const
{
    return {SOAPY_SDR_CF32, SOAPY_SDR_CS16, SOAPY_SDR_CS8};
}

std::string SpectraDevice::getNativeStreamFormat(const int, const size_t, double &fullScale) const
{
    fullScale = 2048;
    return SOAPY_SDR_CS16;
}

SoapySDR::Stream *SpectraDevice::setupStream(const int direction, const std::string &format,
    const std::vector<size_t> &channels, const SoapySDR::Kwargs &)
{
    std::lock_guard<std::recursive_mutex> l(mutex);
    if (streams[direction]) throw std::runtime_error("only one stream per direction (use one stream with two channels)");
    std::unique_ptr<Stream> s(new Stream);
    s->direction = direction;
    if (format == SOAPY_SDR_CF32) s->format = Stream::CF32;
    else if (format == SOAPY_SDR_CS16) s->format = Stream::CS16;
    else if (format == SOAPY_SDR_CS8) s->format = Stream::CS8;
    else throw std::runtime_error("sample format " + format + " isn't supported");
    s->channels = channels.empty() ? std::vector<size_t>{0} : channels;
    if (s->channels.size() > 2 || (s->channels.size() == 2 && s->channels[0] == s->channels[1]))
        throw std::runtime_error("invalid channel list");
    bool two = false;
    for (size_t ch : s->channels) { checkChannel(ch); two |= ch == 1; }

    // One channel alone uses half the data rate.
    Stream *other = streams[1 - direction];
    if (other) for (size_t ch : other->channels) two |= ch == 1;
    if (two != twoChannels)
    {
        if (other && other->active)
            throw std::runtime_error("stop the other stream before adding the second channel");
        initRadio(two);
        applySettings();
    }
    s->staging.resize(STAGING);
    streams[direction] = s.get();
    return reinterpret_cast<SoapySDR::Stream *>(s.release());
}

void SpectraDevice::closeStream(SoapySDR::Stream *stream)
{
    Stream *s = reinterpret_cast<Stream *>(stream);
    deactivateStream(stream, 0, 0);
    std::lock_guard<std::recursive_mutex> l(mutex);
    streams[s->direction] = nullptr;
    delete s;
}

size_t SpectraDevice::getStreamMTU(SoapySDR::Stream *) const
{
    return STAGING / (twoChannels ? 8 : 4) / 2;
}

int SpectraDevice::activateStream(SoapySDR::Stream *stream, const int flags, const long long, const size_t)
{
    Stream *s = reinterpret_cast<Stream *>(stream);
    if (flags != 0) return SOAPY_SDR_NOT_SUPPORTED;     // no timestamps
    std::lock_guard<std::recursive_mutex> l(mutex);
    if (s->active) return 0;
    s->begin = s->end = 0;
    s->overflow = false;
    try { s->direction == SOAPY_SDR_RX ? link->startRx() : link->startTx(); }
    catch (const std::exception &e)
    {
        try { s->direction == SOAPY_SDR_RX ? link->stopRx() : link->stopTx(); } catch (const std::exception &) {}
        SoapySDR::logf(SOAPY_SDR_ERROR, "Spectra: %s", e.what());
        return SOAPY_SDR_STREAM_ERROR;
    }
    s->active = true;
    return 0;
}

int SpectraDevice::deactivateStream(SoapySDR::Stream *stream, const int flags, const long long)
{
    Stream *s = reinterpret_cast<Stream *>(stream);
    if (flags != 0) return SOAPY_SDR_NOT_SUPPORTED;
    std::lock_guard<std::recursive_mutex> l(mutex);
    if (!s->active) return 0;
    s->active = false;
    try
    {
        if (s->direction == SOAPY_SDR_RX) link->stopRx();
        else { link->drainTx(1000); link->stopTx(); }
    }
    catch (const std::exception &e)
    {
        SoapySDR::logf(SOAPY_SDR_ERROR, "Spectra: %s", e.what());
        return SOAPY_SDR_STREAM_ERROR;
    }
    return 0;
}

int SpectraDevice::readStream(SoapySDR::Stream *stream, void *const *buffs, const size_t numElems, int &flags,
    long long &timeNs, const long timeoutUs)
{
    Stream &s = *reinterpret_cast<Stream *>(stream);
    flags = 0;
    timeNs = 0;
    if (!s.active) return SOAPY_SDR_STREAM_ERROR;
    if (numElems == 0) return 0;
    // One sample of every channel: a whole frame, or half of one with one channel.
    const size_t step = twoChannels ? FRAME : FRAME / 2;
    if (s.begin == s.end)
    {
        try
        {
            bool overflow = false;
            s.begin = 0;
            s.end = 0;
            s.end = link->readRx(s.staging.data(), s.staging.size(), timeoutUs, overflow);
            if (overflow) return SOAPY_SDR_OVERFLOW;    // the new samples are returned next time
        }
        catch (const std::exception &e)
        {
            SoapySDR::logf(SOAPY_SDR_ERROR, "Spectra: %s", e.what());
            return SOAPY_SDR_STREAM_ERROR;
        }
        if (s.end == 0) return SOAPY_SDR_TIMEOUT;
    }
    const size_t n = std::min(numElems, (s.end - s.begin) / step);
    for (size_t c = 0; c < s.channels.size(); c++)
    {
        const uint8_t *in = s.staging.data() + s.begin + 4 * s.channels[c];
        for (size_t i = 0; i < n; i++)
            s.fromBoard(reinterpret_cast<const int16_t *>(in + i * step), buffs[c], i);
    }
    s.begin += n * step;
    return int(n);
}

int SpectraDevice::writeStream(SoapySDR::Stream *stream, const void *const *buffs, const size_t numElems, int &flags,
    const long long, const long timeoutUs)
{
    Stream &s = *reinterpret_cast<Stream *>(stream);
    if (!s.active) return SOAPY_SDR_STREAM_ERROR;
    if (flags & SOAPY_SDR_HAS_TIME) return SOAPY_SDR_NOT_SUPPORTED;
    const bool endBurst = flags & SOAPY_SDR_END_BURST;
    const size_t step = twoChannels ? FRAME : FRAME / 2;

    // staging[0..end) holds at most one odd sample (with one channel, two
    // samples make a frame), kept for the next call.
    size_t n = std::min(numElems, (s.staging.size() - s.end) / step - 1);
    int16_t *out = reinterpret_cast<int16_t *>(s.staging.data() + s.end);
    if (s.channels.size() == 1 && twoChannels) std::memset(out, 0, n * step);
    for (size_t c = 0; c < s.channels.size(); c++)
        for (size_t i = 0; i < n; i++)
            s.toBoard(buffs[c], i, out + i * (step / 2) + 2 * s.channels[c]);
    size_t bytes = s.end + n * step;
    if (endBurst && n == numElems && bytes % FRAME)
    {
        std::memset(s.staging.data() + bytes, 0, FRAME - bytes % FRAME);
        bytes += FRAME - bytes % FRAME;
    }
    const size_t whole = bytes / FRAME * FRAME;

    try
    {
        const size_t sent = whole ? link->writeTx(s.staging.data(), whole, timeoutUs) : 0;
        if (whole && sent == 0) return SOAPY_SDR_TIMEOUT;   // nothing taken, staging is unchanged
        if (sent < whole)
        {
            // Everything after the last frame sent is offered again by the caller.
            n = (sent - s.end) / step;
            s.end = 0;
            return int(n);
        }
        const size_t rest = bytes - whole;
        std::memmove(s.staging.data(), s.staging.data() + whole, rest);
        s.end = rest;
        if (endBurst && n == numElems) link->endTxBurst();
    }
    catch (const std::exception &e)
    {
        SoapySDR::logf(SOAPY_SDR_ERROR, "Spectra: %s", e.what());
        return SOAPY_SDR_STREAM_ERROR;
    }
    if (n < numElems) flags &= ~SOAPY_SDR_END_BURST;
    return int(n);
}

int SpectraDevice::readStreamStatus(SoapySDR::Stream *stream, size_t &chanMask, int &flags, long long &timeNs,
    const long timeoutUs)
{
    Stream &s = *reinterpret_cast<Stream *>(stream);
    if (s.direction != SOAPY_SDR_TX) return SOAPY_SDR_NOT_SUPPORTED;
    chanMask = 0;
    flags = 0;
    timeNs = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(timeoutUs);
    for (;;)
    {
        if (link->takeTxUnderflows()) return SOAPY_SDR_UNDERFLOW;
        const auto left = deadline - std::chrono::steady_clock::now();
        if (left <= std::chrono::microseconds(0)) return SOAPY_SDR_TIMEOUT;
        std::this_thread::sleep_for(std::min<std::chrono::nanoseconds>(left, std::chrono::milliseconds(5)));
    }
}
