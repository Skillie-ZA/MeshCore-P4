# M5Burner listing (Tab5)

Fill these in at M5Burner -> USER CUSTOM -> Publish (needs an M5Stack community account).

- **Name:** MeshCore-P4 Tab5 (native MeshCore)
- **Version:** 1.0.1
- **Device type:** Tab5
- **Github link:** https://github.com/Skillie-ZA/MeshCore-P4
- **Firmware:** `release/tab5/meshcore-p4-tab5-1.0.1-merged.bin` (M5Burner flashes it at 0x0)
- **Cover:** `docs/images/banner.jpg` (forest product shot, same as the README hero; no device screens)
- **Visibility:** public (or private + Share Code to test first)

## Description

Live View is the headline feature: a live map of mesh traffic. Messages are drawn along
their likely route through repeaters, with hop counts, SNR, and busy or quiet links.

Those routes are a best-guess estimate, built from repeater adverts, path hashes and the
route cache this device has collected. They can be wrong. Accuracy improves the longer
the device runs and the more radios and repeaters it hears.

MeshCore firmware that runs natively on the M5Stack Tab5. Add a Seeed Wio-SX1262 on the M5-Bus (SCK G5, MISO G19,
MOSI G18, NSS G47, RST G48, BUSY G4, DIO1 G3, RF switch G45) and the Tab5 becomes a standalone MeshCore LoRa node
with a touch UI: Live View, channels and direct messages, nodes, map, Find My location sharing, telemetry, and an
optional GPS module on Port C. TX is off until you enable it; set the correct region and power for your country first.

Open source (GPL-3.0). Built on MeshCore (MIT) and Tab5-Meshtastic by Adam Wien. Not affiliated with M5Stack or MeshCore.
Flashing replaces the factory app.

## Changelog

- **v1.0.1:** online map tiles now download and display without an SD card (PSRAM session cache); updated licence credits.
- **v1.0.0:** first public release.
