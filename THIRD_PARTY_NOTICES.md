# Third-party notices

MeshCore-P4 is licensed **GPL-3.0-only** (see `LICENSE`). It contains, links or embeds the third-party works below.
Every licence text is in `LICENSES/`. Copyright notices in the original files are kept as they were.

"Tab5" = `targets/tab5` (M5Stack Tab5 + Wio-SX1262, MeshCore running on the device).
"JC1060" = `targets/jc1060` (Guition JC1060P470, MeshCore companion client over Bluetooth).

## 1. Code the project is derived from

| Work | Licence | Copyright / author | Source | Where |
|---|---|---|---|---|
| **Tab5-Meshtastic** (commit `2911a6e`) | GPL-3.0 (no “or later” grant) | Adam Wien (GitHub: [hardparking](https://github.com/hardparking)) | https://github.com/hardparking/Tab5-Meshtastic | Both targets: structure and parts of `main/main.cpp`, `main/board/lcd_tools.*`, `main/board/keyboard.*`, `main/ble/ble_transport.*`, `main/app/app_state.*`, `main/app/settings.*`, `main/ui/ui_shell.*`, `main/ui/theme.h`. Files carry a "Portions derived from Tab5-Meshtastic" line. |

This project is a modified version of that work, first published 3 December 2026. The original is a
Meshtastic Bluetooth client for the M5Stack Tab5. The principal changes are: the Meshtastic protocol
and radio backend were replaced with MeshCore (a native MeshCore node on the Tab5 with a Wio-SX1262,
and a MeshCore companion client on the JC1060); Live View, maps, Find My and related UI were added;
and the JC1060 target was introduced. Unchanged portions keep their original headers.

This is why the combined work is GPL-3.0-only: Tab5-Meshtastic’s README and `LICENSE` (and Adam Wien’s
note on [issue #2](https://github.com/hardparking/Tab5-Meshtastic/issues/2), 4 October 2026) grant
GPL-3.0 with no “or later” language.

## 2. MeshCore and its libraries (Tab5 target, `targets/tab5/components/meshcore_native/`)

| Work | Version | Licence | Copyright | Source |
|---|---|---|---|---|
| **MeshCore** (companion_radio, src/, lib/ed25519) | companion-v1.18.0, commit `81dbae5` | MIT | (c) 2025 Scott Powell / rippleradios.com | https://github.com/meshcore-dev/MeshCore |
| **RadioLib** (src/) | 7.7.1, commit `6d89348` | MIT | (c) 2018 Jan Gromeš | https://github.com/jgromes/RadioLib |
| **Crypto** (rweather) | 0.4.x as used by MeshCore | MIT | (c) 2015 Southern Storm Software, Pty Ltd | https://github.com/rweather/arduinolibs |
| **ed25519** (orlp) inside MeshCore/lib | - | zlib | (c) 2015 Orson Peters | https://github.com/orlp/ed25519 (`sha512.c`: LibTomCrypt, Tom St Denis, public domain) |
| **base64.hpp** | identical to upstream master | MIT | (c) 2016 Densaugeo | https://github.com/Densaugeo/base64_arduino |

MeshCore and RadioLib are vendored unmodified (trimmed to the files that are compiled) at the commits above.
The Arduino shim, ESP-IDF HAL and node glue in `port/` and `shim/` are original to this project.
"MeshCore" is the name of the upstream project. This project is independent and not endorsed by it.

## 3. Board support (Tab5 target, `targets/tab5/components/`)

| Work | Licence | Copyright | Source |
|---|---|---|---|
| `m5_tab5_component`, `m5_tab5_keyboard_component` | MIT | (c) 2025 M5Stack Technology CO LTD (some SPDX headers also say “2025-2026 M5Stack”) | https://github.com/m5stack/M5Tab5-UserDemo (upstream `LICENSE`, retrieved 3 Dec 2026). In-tree copy arrived via Tab5-Meshtastic. |
| `lcd_st7121/esp_lcd_st7121.*`, `lcd_ili9881/esp_lcd_ili9881c.c`, touch GT911, and related `esp_lcd_*` / `lvgl_port_*` sources inside the Tab5 component | Apache-2.0 | (c) Espressif Systems (Shanghai) CO LTD | https://github.com/espressif/esp-iot-solution , https://github.com/espressif/esp-bsp , and the ESP Component Registry (`espressif/esp_lcd_ili9881c`, `espressif/esp_lcd_touch_gt911`, …). Some files also carry an M5Stack MIT SPDX header where M5Stack adapted them. |
| `components/fatfs` (copy of the ESP-IDF 5.4.1 component with a changed `ffconf.h`) | Apache-2.0 (ESP-IDF glue) + FatFs licence (`src/`) | Espressif; (c) 2022 ChaN | https://github.com/espressif/esp-idf , http://elm-chan.org/fsw/ff/ |

`lvgl_port_disp.cpp` has local changes (DSI IRAM-safe flicker fix). Files changed by this project say so in their history; the originals keep their headers.

## 4. JC1060 board layer (`targets/jc1060/main/board/`)

| Work | Licence | Copyright | Source |
|---|---|---|---|
| `esp_lcd_jd9165.c/.h` (JD9165 MIPI-DSI panel driver) | Apache-2.0 | (c) 2024 Espressif Systems (Shanghai) CO LTD | https://components.espressif.com/components/espressif/esp_lcd_jd9165 |
| Panel init command table and timings for the Guition JC1060P470 | register values, no licence stated | derived from the Guition demo as published by the community and ESPHome's `mipi_dsi` JC1060P470 model | https://github.com/esphome/esphome |

## 5. ESP-IDF and registry components (downloaded at build time, not stored in this repository)

| Component | Version | Licence | Copyright |
|---|---|---|---|
| ESP-IDF | 5.4.1 | Apache-2.0 (plus its own bundled third-party: newlib BSD, lwIP BSD-3, mbedTLS Apache-2.0, NimBLE Apache-2.0, ...) | Espressif Systems and contributors |
| espressif/esp_hosted | 1.4.0 (+ `patches/esp_hosted_c6_ble.patch`, Apache-2.0, ours) | Apache-2.0 | Espressif |
| espressif/esp_wifi_remote | 0.8.5 | Apache-2.0 | Espressif |
| espressif/eppp_link | 1.1.6 | Apache-2.0 | Espressif |
| espressif/esp_serial_slave_link | 1.1.2 | Apache-2.0 | Espressif |
| espressif/esp_lcd_touch | 1.2.1 | Apache-2.0 | Espressif |
| espressif/esp_lcd_touch_gt911 (JC1060) | 1.2.1 | Apache-2.0 | Espressif |
| espressif/esp_lvgl_port | 2.9.0 | Apache-2.0 | Espressif |
| espressif/i2c_bus (Tab5) | 1.5.2 | Apache-2.0 | Espressif |
| espressif/cmake_utilities (Tab5) | 1.3.0 | Apache-2.0 | Espressif |
| **lvgl/lvgl** | 9.6.0 | MIT | (c) 2025 LVGL Kft |

Exact versions are pinned in each target's `dependencies.lock`. The official Apache-2.0 text (identical to
https://www.apache.org/licenses/LICENSE-2.0.txt) is in `LICENSES/Apache-2.0.txt`. Copyright for these Espressif
packages is Espressif Systems (Shanghai) CO LTD (sometimes written “Co., Ltd.”).

`espressif/cmake_utilities` includes a `NOTICE` for a **build-time** helper (`esp_ddelta`, derived from
ddelta/bsdiff, BSD-2-Clause, (c) 2003-2005 Colin Percival and (c) 2017 Julian Andres Klode). That helper is
not linked into the firmware image.

## 6. Fonts, icons and images compiled into the firmware

| Asset | Licence | Credit | Where |
|---|---|---|---|
| **Montserrat** (LVGL built-in sizes 14-48, plus `ui/mcp4_latin_*.c`: Latin-1 / Latin Extended-A / punctuation subset generated from the `@fontsource/montserrat` woff files with `scripts/gen_latin_fonts.sh`) | SIL OFL 1.1 | (c) 2011 The Montserrat Project Authors, https://github.com/JulietaUla/Montserrat | via LVGL |
| **Font Awesome Free** symbols inside the LVGL built-in fonts (`LV_SYMBOL_*`) | icons CC BY 4.0, fonts SIL OFL 1.1, code MIT | Fonticons, Inc., https://fontawesome.com/license/free | via LVGL |
| **Material Icons** (glyph subset, `fm_icons_36.c` / `fm_icons_28.c`) | Apache-2.0 | (c) Google, https://github.com/google/material-design-icons | Find My / Home icons |
| **Twemoji** (815 emoji, 20 px, `ui/emoji_data.c`) | **CC BY 4.0** | (c) Twitter, Inc. and other contributors, via the jdecked fork https://github.com/jdecked/twemoji . Graphics modified: resized to 20x20 and converted to RGB565A8. | emoji picker and message text |
| LVGL's bundled lodepng (PNG decoder used for map tiles) | zlib | (c) Lode Vandevenne | via LVGL |

No logos or brand artwork of M5Stack, Guition, Meshtastic or MeshCore are included.

## 7. Embedded coprocessor firmware

`targets/*/main/c6_network_adapter.bin` (1,385,328 bytes, SHA-256 `dfed7ee60a6219ad7aabc8df1b9e00bab7a293bff68cb4973d7527c9a1fbd34d`)
is the unmodified prebuilt **ESP-Hosted-MCU co-processor firmware v3.0.6 for the ESP32-C6** (`network_adapter_esp32c6.bin`)
published at https://github.com/pioarduino/esp-hosted-mcu-firmware/releases/tag/v3.0.6 (repository licence Apache-2.0;
source of the firmware: Espressif [`esp-hosted-mcu`](https://github.com/espressif/esp-hosted-mcu), Apache-2.0,
project `eh_cp_bt_wifi_hosted_hci_mcu`, built with ESP-IDF v5.5.5 on 26 September 2026). It also contains
Espressif’s prebuilt PHY, Wi-Fi and Bluetooth controller libraries. In ESP-IDF 5.4.1 those libraries are
Apache-2.0 as well (`components/esp_phy/lib/LICENSE`, `components/esp_wifi/lib/LICENSE`; the README states they
are provided under the same licence as ESP-IDF, as “Object” form). The Bluetooth controller tree also has a
`NOTICE` crediting Apache Mynewt NimBLE (The Apache Software Foundation; modifications (c) 2017-2024
Espressif Systems (Shanghai) CO., LTD.; portions (c) 2015 Runtime Inc). They are closed-source object form,
not a separate proprietary licence. The firmware is only pushed to the Tab5's / JC1060's ESP32-C6 when the
app asks for it (`c6_fw.cpp`). Provenance details and how to verify: `docs/C6-FIRMWARE.md`. It is not part of
Tab5-Meshtastic and is not GPL code of this project.

## 8. Map data, tiles and services (not distributed with the firmware; fetched by the user's device)

| Source | Licence of the data | Terms for the tiles |
|---|---|---|
| OpenStreetMap standard tiles | ODbL 1.0, "(c) OpenStreetMap contributors", https://www.openstreetmap.org/copyright | https://operations.osmfoundation.org/policies/tiles/ (viewed tiles only, cached >= 7 days, identifying User-Agent) |
| OpenTopoMap | CC BY-SA, OSM + SRTM | https://opentopomap.org/about |
| CyclOSM, OSM Humanitarian (OSM France servers) | ODbL data | https://wiki.openstreetmap.org/wiki/Tile_servers (fair use) |
| pool.ntp.org | - | time sync when Wi-Fi is on |

The map screens show the attribution line of the selected source (lower corner of Map, Find My and the idle map).
