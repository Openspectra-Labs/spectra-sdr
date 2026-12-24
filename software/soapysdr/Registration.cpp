// Spectra SDR: finding and opening devices.
//   driver=spectra                the first board, PCIe before USB
//   driver=spectra,link=usb       only over USB (or link=pcie)
//   driver=spectra,serial=...     a particular board
// SPDX-License-Identifier: BSD-2-Clause
#include "SpectraDevice.hpp"

#include <SoapySDR/Registry.hpp>

static SoapySDR::KwargsList find(const SoapySDR::Kwargs &args)
{
    const auto wanted = [&](const char *key, const std::string &value) {
        const auto it = args.find(key);
        return it == args.end() || it->second.empty() || it->second == value;
    };
    SoapySDR::KwargsList results;
    std::vector<FoundDevice> all;
    if (wanted("link", "pcie")) all = findPCIe();
    if (wanted("link", "usb"))
        for (const FoundDevice &d : findUSB())
        {
            // A board connected both ways is listed once: it streams over PCIe.
            bool listed = false;
            for (const FoundDevice &p : all) listed |= p.link == "pcie" && !p.serial.empty() && p.serial == d.serial;
            if (!listed) all.push_back(d);
        }
    for (const FoundDevice &d : all)
    {
        if (!wanted("path", d.path) || !wanted("serial", d.serial)) continue;
        results.push_back({{"driver", "spectra"}, {"link", d.link}, {"path", d.path}, {"serial", d.serial},
            {"label", "Spectra SDR (" + std::string(d.link == "pcie" ? "PCIe" : "USB") + ") " + d.serial}});
    }
    return results;
}

static SoapySDR::Device *make(const SoapySDR::Kwargs &args)
{
    const SoapySDR::KwargsList found = find(args);
    if (found.empty()) throw std::runtime_error("no Spectra SDR found");
    const SoapySDR::Kwargs &d = found.front();
    return new SpectraDevice({d.at("link"), d.at("path"), d.at("serial")});
}

static SoapySDR::Registry registerSpectra("spectra", &find, &make, SOAPY_SDR_ABI_VERSION);
