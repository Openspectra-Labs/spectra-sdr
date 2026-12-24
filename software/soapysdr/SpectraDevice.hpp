// Spectra SDR: SoapySDR device.
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include "Link.hpp"

#include <SoapySDR/Device.hpp>

#include <atomic>
#include <mutex>

struct ad9361_rf_phy;

class SpectraDevice : public SoapySDR::Device
{
public:
    explicit SpectraDevice(const FoundDevice &found);
    ~SpectraDevice() override;

    std::string getDriverKey() const override { return "spectra"; }
    std::string getHardwareKey() const override { return "Spectra SDR"; }
    SoapySDR::Kwargs getHardwareInfo() const override;

    size_t getNumChannels(const int) const override { return 2; }
    bool getFullDuplex(const int, const size_t) const override { return true; }

    // Streaming
    std::vector<std::string> getStreamFormats(const int, const size_t) const override;
    std::string getNativeStreamFormat(const int, const size_t, double &fullScale) const override;
    SoapySDR::Stream *setupStream(const int direction, const std::string &format,
        const std::vector<size_t> &channels, const SoapySDR::Kwargs &) override;
    void closeStream(SoapySDR::Stream *) override;
    size_t getStreamMTU(SoapySDR::Stream *) const override;
    int activateStream(SoapySDR::Stream *, const int flags, const long long timeNs, const size_t numElems) override;
    int deactivateStream(SoapySDR::Stream *, const int flags, const long long timeNs) override;
    int readStream(SoapySDR::Stream *, void *const *buffs, const size_t numElems, int &flags,
        long long &timeNs, const long timeoutUs) override;
    int writeStream(SoapySDR::Stream *, const void *const *buffs, const size_t numElems, int &flags,
        const long long timeNs, const long timeoutUs) override;
    int readStreamStatus(SoapySDR::Stream *, size_t &chanMask, int &flags, long long &timeNs,
        const long timeoutUs) override;

    // Antennas
    std::vector<std::string> listAntennas(const int, const size_t) const override;
    void setAntenna(const int, const size_t, const std::string &) override;
    std::string getAntenna(const int, const size_t) const override;

    // Gains
    std::vector<std::string> listGains(const int, const size_t) const override;
    bool hasGainMode(const int direction, const size_t) const override { return direction == SOAPY_SDR_RX; }
    void setGainMode(const int, const size_t, const bool automatic) override;
    bool getGainMode(const int, const size_t) const override;
    void setGain(const int, const size_t, const double) override;
    void setGain(const int direction, const size_t ch, const std::string &, const double v) override { setGain(direction, ch, v); }
    double getGain(const int, const size_t) const override;
    double getGain(const int direction, const size_t ch, const std::string &) const override { return getGain(direction, ch); }
    SoapySDR::Range getGainRange(const int, const size_t) const override;
    SoapySDR::Range getGainRange(const int direction, const size_t ch, const std::string &) const override { return getGainRange(direction, ch); }

    // Frequency
    void setFrequency(const int, const size_t, const double, const SoapySDR::Kwargs &) override;
    void setFrequency(const int, const size_t, const std::string &, const double, const SoapySDR::Kwargs &) override;
    double getFrequency(const int, const size_t) const override;
    double getFrequency(const int direction, const size_t ch, const std::string &) const override { return getFrequency(direction, ch); }
    std::vector<std::string> listFrequencies(const int, const size_t) const override { return {"RF"}; }
    SoapySDR::RangeList getFrequencyRange(const int, const size_t) const override;
    SoapySDR::RangeList getFrequencyRange(const int direction, const size_t ch, const std::string &) const override { return getFrequencyRange(direction, ch); }

    // Sample rate and bandwidth
    void setSampleRate(const int, const size_t, const double) override;
    double getSampleRate(const int, const size_t) const override;
    std::vector<double> listSampleRates(const int, const size_t) const override;
    SoapySDR::RangeList getSampleRateRange(const int, const size_t) const override;
    void setBandwidth(const int, const size_t, const double) override;
    double getBandwidth(const int, const size_t) const override;
    SoapySDR::RangeList getBandwidthRange(const int, const size_t) const override;

    // Sensors, settings, registers
    std::vector<std::string> listSensors() const override { return {"fpga_temp"}; }
    SoapySDR::ArgInfo getSensorInfo(const std::string &) const override;
    std::string readSensor(const std::string &) const override;
    SoapySDR::ArgInfoList getSettingInfo() const override;
    void writeSetting(const std::string &, const std::string &) override;
    std::string readSetting(const std::string &) const override;
    std::vector<std::string> listRegisterInterfaces() const override { return {"FPGA"}; }
    void writeRegister(const std::string &, const unsigned addr, const unsigned value) override { link->write(addr, value); }
    unsigned readRegister(const std::string &, const unsigned addr) const override { return link->read(addr); }

    // Called by the AD9361 driver, through spectra_spi_*().
    bool spi(uint32_t frame, uint8_t *value) noexcept;

private:
    struct Stream;

    std::unique_ptr<Link> link;
    const FoundDevice found;
    std::string firmware;
    uint8_t id = 0;

    mutable std::recursive_mutex mutex;     // radio and settings
    ad9361_rf_phy *phy = nullptr;
    std::string spiError;

    std::atomic<bool> twoChannels{true};
    std::string loopback = "off";
    struct { uint8_t clk = 0, data = 0; } delay[2];    // indexed by SOAPY_SDR_TX / RX
    uint64_t lo[2] = {2400000000ull, 2400000000ull};
    double rate = 30.72e6;
    double bandwidth[2] = {0, 0};           // 0: follow the sample rate
    bool agc[2] = {true, true};
    double rxGain[2] = {30, 30}, txGain[2] = {0, 0};
    Stream *streams[2] = {nullptr, nullptr};

    void check(int rc, const char *what);
    void initRadio(bool two);
    void applySettings();
    void applyBandwidth(int direction);
    void applyLoopback();
    void calibrateDelays();
    bool usable(size_t ch) const { return ch == 0 || twoChannels; }
    double maxRate() const { return twoChannels ? 30.72e6 : 61.44e6; }
    static void checkChannel(size_t ch);
};
