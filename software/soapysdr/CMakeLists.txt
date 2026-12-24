# SoapySDR plugin for the Spectra SDR.
# Needs libsoapysdr-dev, libusb-1.0-0-dev and ../../litex_m2sdr (from setup_deps.sh).
cmake_minimum_required(VERSION 3.10)
project(SoapySpectra CXX C)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

find_package(SoapySDR CONFIG REQUIRED)
find_package(Threads REQUIRED)
find_path(LIBUSB_INCLUDE_DIR libusb.h PATH_SUFFIXES libusb-1.0)
find_library(LIBUSB_LIBRARY usb-1.0)
if(NOT LIBUSB_INCLUDE_DIR OR NOT LIBUSB_LIBRARY)
    message(FATAL_ERROR "libusb not found (sudo apt install libusb-1.0-0-dev)")
endif()

# AD9361 driver by Analog Devices, from LiteX-M2SDR
set(M2SDR ${CMAKE_CURRENT_SOURCE_DIR}/../../litex_m2sdr/litex_m2sdr/software/user)
if(NOT EXISTS ${M2SDR}/ad9361/ad9361.c)
    message(FATAL_ERROR "AD9361 driver not found, run ./setup_deps.sh in the repo root first")
endif()
set(AD9361 ${M2SDR}/ad9361/ad9361.c ${M2SDR}/ad9361/ad9361_api.c
           ${M2SDR}/ad9361/ad9361_conv.c ${M2SDR}/ad9361/util.c)
set_source_files_properties(${AD9361} PROPERTIES COMPILE_OPTIONS "-w")

SOAPY_SDR_MODULE_UTIL(
    TARGET SoapySpectra
    SOURCES Registration.cpp SpectraDevice.cpp PCIeLink.cpp USBLink.cpp radio.c ${AD9361}
    LIBRARIES ${LIBUSB_LIBRARY} Threads::Threads m)
target_include_directories(SoapySpectra PRIVATE ${LIBUSB_INCLUDE_DIR} ${M2SDR} ${M2SDR}/ad9361)

# Keep the AD9361 driver's functions apart from those of other plugins (Pluto, ...).
set_target_properties(SoapySpectra PROPERTIES
    C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

install(FILES 99-spectra-usb.rules DESTINATION /etc/udev/rules.d)
