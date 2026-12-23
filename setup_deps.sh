#!/bin/bash
# Spectra SDR — dependency setup
# Fetches LiteX-M2SDR: the AD9361 gateware core used by spectra_target_v2.py and
# the libraries required for the SoapySDR plugin build.
#
# Don't pin anything older than ee4a8c4c: before it, the AD9361 PHY sent the upper
# half of every IA/QA TX sample from the previous sample.
set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LITEX_M2SDR_REPO="https://github.com/enjoy-digital/litex_m2sdr"
LITEX_M2SDR_COMMIT="ee4a8c4c8787c16a2cbf8a4bb02ed6ead005f355"

if [ -d "$SCRIPT_DIR/litex_m2sdr" ]; then
    echo "litex_m2sdr/ already exists, updating..."
    cd "$SCRIPT_DIR/litex_m2sdr"
    git fetch origin
else
    echo "Cloning litex_m2sdr..."
    git clone "$LITEX_M2SDR_REPO" "$SCRIPT_DIR/litex_m2sdr"
    cd "$SCRIPT_DIR/litex_m2sdr"
fi

git checkout "$LITEX_M2SDR_COMMIT"
echo "litex_m2sdr pinned at $LITEX_M2SDR_COMMIT"
