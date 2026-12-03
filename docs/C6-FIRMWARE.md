# ESP32-C6 co-processor firmware (c6_network_adapter.bin)

The ESP32-P4 on the Tab5 and the JC1060 has no radio. Wi-Fi and Bluetooth come from the on-board ESP32-C6 over SDIO
(ESP-Hosted). The host side is `esp_hosted` 1.4.0 (patched, see `patches/`) and `esp_wifi_remote`; the C6 must run an
ESP-Hosted-MCU co-processor image that has Bluetooth (HCI over SDIO). `main/c6_fw.cpp` can push the bundled image to the
C6 over the ESP-Hosted OTA path when the C6 reports Wi-Fi only; with a 3.x image already running it only sends the
Bluetooth feature command.

## What the bundled file is

| | |
|---|---|
| File | `targets/tab5/main/c6_network_adapter.bin` (identical copy in `targets/jc1060/main/`) |
| Size / SHA-256 | 1,385,328 bytes / `dfed7ee60a6219ad7aabc8df1b9e00bab7a293bff68cb4973d7527c9a1fbd34d` |
| Origin | `network_adapter_esp32c6.bin` of release **v3.0.6** of https://github.com/pioarduino/esp-hosted-mcu-firmware (byte-for-byte identical, checked by hash on 3 December 2026) |
| Built from | Espressif `esp-hosted-mcu` (Apache-2.0), co-processor project `eh_cp_bt_wifi_hosted_hci_mcu` (Wi-Fi + Bluetooth VHCI) |
| Application descriptor | name `eh_cp_bt_wifi_hosted_hci_mcu`, project version `1`, ESP-IDF `v5.5.5`, compiled 26 Sep 2026 22:40:26 |
| Chip | ESP32-C6 (chip id 13), SDIO transport |
| Licence | Apache-2.0 for ESP-Hosted-MCU and for the prebuilt ESP32-C6 PHY / Wi-Fi / Bluetooth libraries in ESP-IDF 5.x (object form; see `components/esp_phy/lib/LICENSE` and `components/esp_wifi/lib/LICENSE`). The BT controller `NOTICE` credits Apache Mynewt NimBLE, Espressif, and Runtime Inc. |

It is **not** from Tab5-Meshtastic: that repository does not contain this file. (An earlier draft of the notices said
it was; that was wrong and is corrected.) The `strings` of the image show the ESP-Hosted-MCU 3.x core
(`eh_cp_core`, `eh_cp_feat_bt`, `eh_cp_feat_wifi`, `eh_cp_transport_sdio`).

## Verify

```sh
shasum -a 256 targets/tab5/main/c6_network_adapter.bin
curl -sL https://github.com/pioarduino/esp-hosted-mcu-firmware/releases/download/v3.0.6/network_adapter_esp32c6.bin | shasum -a 256
```

Both must print `dfed7ee6...d34d`. You can also build an equivalent image yourself from ESP-Hosted-MCU
(`bluetooth/esp_hosted_nimble/bleprph_wifi_coex/cp`, ESP-IDF 5.5+) and replace the file; keep the SDIO pins of the
board (see each target's `sdkconfig.defaults`).
