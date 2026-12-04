# MeshCore-P4

![MeshCore-P4 on the M5Stack Tab5](docs/images/hero.jpg)

## Live View

**Live View** is the headline feature: a live map of mesh traffic. As messages move
across the network they are drawn along their likely route through repeaters, with
hop counts, SNR, and a sense of which links are busy or quiet.

The paths you see are a best-guess estimate, built from repeater adverts, path hashes
and the route cache this device has collected. They can be wrong — a message may have
taken a different hop, or a repeater may not have been heard yet. Accuracy improves
the longer the device runs and the more radios and repeaters it hears.

[MeshCore](https://github.com/meshcore-dev/MeshCore) firmware for ESP32-P4 touch-screen devices, with a full
touch UI (Live View, chat, nodes, map, Find My, telemetry, settings). Two build targets live in this repository:

| Target | Hardware | What it does |
|---|---|---|
| [`targets/tab5`](targets/tab5) | **M5Stack Tab5** (ESP32-P4, 1280x720) + **Seeed Wio-SX1262** on the M5-Bus | **Native MeshCore node.** MeshCore companion firmware (v1.18.0) runs on the Tab5 itself and drives the LoRa radio. No second device needed. |
| [`targets/jc1060`](targets/jc1060) | **Guition JC1060P470** (ESP32-P4, 7" 1024x600 portrait) | **Companion client.** Connects over Bluetooth LE to a separate MeshCore radio (like the phone app does). It has no LoRa radio of its own. |

> Status: 1.0.1. Independent community project, not affiliated with or endorsed by MeshCore, M5Stack, Seeed or Guition.

## Features

- **Live View**: live map of mesh traffic along estimated routes (see the note above).
- Chat: channels and direct messages, emoji picker, hashtag channels, QR share of channels.
- Nodes/contacts list, adverts, repeaters and room servers, remote login and sensor telemetry.
- Map with OpenStreetMap-style tiles (cached on the SD card, or in PSRAM for the session if there is no card), node labels, trails; GPS position.
- **Find My**: opt-in location sharing inside a private channel, with per-member permissions.
- Telemetry and location permission editor, light/dark theme, hardware keyboard (Tab5), Settings pages.
- Tab5 only: radio setup wizard, TX on/off switch saved across reboots, lazy-discover of repeaters.

## Hardware: Tab5 + Wio-SX1262 (M5-Bus wiring)

Connect the Wio-SX1262 module to the Tab5 M5-Bus header:

| Wio-SX1262 | Tab5 M5-Bus GPIO |
|---|---|
| 3V3 | 3V3 |
| GND | GND |
| SCK | G5 |
| MISO | G19 |
| MOSI | G18 |
| NSS (CS) | G47 |
| RST | G48 |
| BUSY | G4 |
| DIO1 | G3 |
| RF switch (RXEN/TXEN) | G45 |

Always connect the antenna before enabling TX.

### Optional GPS (M5Stack GPS module v2.1)

Plug it into **Port C**. The firmware reads it on UART2: G7/G6 at 115200 baud. Set the module's DIP switches to the
G16/G17 position used with this build (check the pin table printed on the module). The status bar shows a SATS icon
once there is a fix.

## Build

Requires **ESP-IDF 5.4.1** (not 5.3, not 5.5). Everything else is fetched by the IDF component manager.

```sh
. $IDF_PATH/export.sh        # ESP-IDF 5.4.1
scripts/build.sh tab5        # or: scripts/build.sh jc1060
```

`scripts/build.sh` runs `idf.py reconfigure`, applies `patches/esp_hosted_c6_ble.patch` to the downloaded `esp_hosted`
1.4.0 (it does not send the Bluetooth feature command that the on-board ESP32-C6 needs), builds, and writes a merged
image to `release/<target>/meshcore-p4-<target>-<version>-merged.bin`.

Settings you may want to change (`idf.py menuconfig` -> *MeshCore-P4*): default map centre (latitude/longitude, used
until a GPS fix or a node position exists) and the project URL sent in the map User-Agent. **Set the project URL to your
fork's URL before publishing images**: OpenStreetMap requires a User-Agent that identifies the application.

## Flash

USB-C is the flash port. Opening the port resets the P4; keep the battery connected.

```sh
# whole image at offset 0x0 (bootloader + partition table + app)
esptool.py --chip esp32p4 write_flash 0x0 release/tab5/meshcore-p4-tab5-1.0.1-merged.bin
# or from a build tree
idf.py -C targets/tab5 -p <port> flash
```

Web flashers (M5Burner, esp-web-tools): upload the merged `.bin` and flash it at **0x0**.
Flashing replaces whatever app is on the device. Take a copy of the factory firmware first if you want to go back.

## SD card

Use a FAT32 card. It stores map tiles, route cache, GPX/exports and chat history. The firmware runs without a card:
online map tiles then download into a PSRAM cache for the session (they are not kept after a reboot).

## Maps, caching and data use

Map tiles are fetched over Wi-Fi from the provider you choose (default OpenStreetMap) and saved on the SD card when one is present. Without a card, viewed tiles are kept in a PSRAM session cache so the map still fills in over Wi-Fi.

- **Browse-as-you-go only.** Only tiles in the view are requested, one request at a time, with an identifying User-Agent
  (`MeshCore-P4/1.0.1 (+https://github.com/Skillie-ZA/MeshCore-P4)`). No area / bulk download and no prefetch ahead of the
  view for OpenStreetMap's public servers, as their [tile usage policy](https://operations.osmfoundation.org/policies/tiles/)
  requires. The "Update maps" button is therefore off for OpenStreetMap, OpenTopoMap, CyclOSM and OSM Humanitarian.
- **Cache.** A saved tile is used for at least 7 days (longer if the server's `Cache-Control: max-age` / `Expires` say so, up
  to 30 days) without contacting the server. After that it is re-fetched when you look at it; if you are offline or the
  fetch fails, the saved tile is shown. Everything on the card works offline. (Conditional `If-None-Match` requests are not
  used: the card stores no per-tile ETag, so an expired tile is simply downloaded again.)
- **Your own tile server.** *Settings > Maps & Wi-Fi > Custom tile server URL* takes a `{z}/{x}/{y}` template. Area
  downloads ("Update maps") are available only for a custom server, never for the public OSM servers.
- Each map screen shows the attribution of the active source (for example "(c) OpenStreetMap contributors").

## Radio regulations (LoRa)

You are responsible for transmitting legally. Pick the frequency, bandwidth, power and duty cycle that your region
allows (for example EU868 / UK868 / US915 / AU915) in the radio wizard or Settings. The firmware ships with TX
**off until you enable it**. Use a matching antenna. The authors give no warranty and accept no liability for
unlawful use.

## Changelog

See [`CHANGELOG.md`](CHANGELOG.md). **v1.0.1:** online map tiles now download and display without an SD card (PSRAM session cache); updated licence credits.

## Licence

**GPL-3.0-only.** See [`LICENSE`](LICENSE).

MeshCore-P4 is a modified version of [Tab5-Meshtastic](https://github.com/hardparking/Tab5-Meshtastic)
by Adam Wien (GitHub: [hardparking](https://github.com/hardparking)). That project is licensed under
GPL-3.0 (the licence text has no “or later” grant; see commit `2911a6e`). The original is a Meshtastic
Bluetooth client for the M5Stack Tab5. This project, first published 3 December 2026, keeps and extends
that Tab5 UI and board support, replaces the Meshtastic backend with [MeshCore](https://github.com/meshcore-dev/MeshCore),
runs MeshCore natively on the Tab5 with a Seeed Wio-SX1262, and adds a Guition JC1060 companion target,
Live View, maps, Find My and related features.

It also includes MeshCore (MIT, (c) 2025 Scott Powell / rippleradios.com), RadioLib (MIT, (c) 2018 Jan Gromeš),
LVGL (MIT, (c) 2025 LVGL Kft), M5Stack Tab5 board support from
[M5Tab5-UserDemo](https://github.com/m5stack/M5Tab5-UserDemo) (MIT, (c) 2025 M5Stack Technology CO LTD),
Espressif ESP-IDF, ESP-Hosted-MCU and LCD drivers (Apache-2.0, (c) Espressif Systems (Shanghai) CO LTD),
and fonts and icons (OFL-1.1, Apache-2.0, CC BY 4.0). Full notices are in
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md); licence texts are in [`LICENSES/`](LICENSES).
Corresponding source for every released binary is this repository at the matching tag.

Emoji graphics are [Twemoji](https://github.com/jdecked/twemoji), (c) Twitter, Inc. and contributors, CC BY 4.0.
Map data (c) [OpenStreetMap contributors](https://www.openstreetmap.org/copyright).
