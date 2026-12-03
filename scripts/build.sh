#!/usr/bin/env bash
# Build one target from a clean checkout and write a merged flash image.
#   scripts/build.sh tab5      -> release/tab5/meshcore-p4-tab5-<ver>-merged.bin
#   scripts/build.sh jc1060    -> release/jc1060/meshcore-p4-jc1060-<ver>-merged.bin
# Needs ESP-IDF 5.4.1 in the environment (. $IDF_PATH/export.sh) and network access
# (the component manager downloads managed_components on first run).
set -euo pipefail
T="${1:?usage: build.sh tab5|jc1060}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VER="$(cat "$ROOT/VERSION")"
: "${IDF_PATH:?source ESP-IDF 5.4.1 export.sh first}"
cd "$ROOT/targets/$T"

# 1. fetch managed components
idf.py reconfigure

# 2. esp_hosted 1.4.0 does not send the Bluetooth feature command the Tab5/JC1060 C6 needs.
#    Apply our small patch once (skipped if it is already applied).
MARK=managed_components/espressif__esp_hosted/host/drivers/transport/transport_drv.c
if grep -q g_hosted_slave_cap "$MARK"; then
  echo "esp_hosted patch already applied"
else
  patch -p1 -N < patches/esp_hosted_c6_ble.patch
fi

# 3. build
idf.py build

# 4. merged image (bootloader 0x2000, partition table 0x8000, app 0x10000) written at flash offset 0x0
OUT="$ROOT/release/$T"; mkdir -p "$OUT"
(cd build && python -m esptool --chip esp32p4 merge_bin -o "$OUT/meshcore-p4-$T-$VER-merged.bin" @flash_args)
ls -l "$OUT"
