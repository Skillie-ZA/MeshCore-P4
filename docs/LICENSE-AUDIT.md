# Licence audit and pre-release checklist

Audit date: 3 December 2026 (Europe/London). Scope: everything compiled into `targets/tab5` and `targets/jc1060`
(source in this repository, components downloaded at build time, fonts/icons/images, services contacted at run time).
This is a technical review, not legal advice. Items marked VERIFY were not confirmed from an authoritative source.

## Verdict

**Project licence: GPL-3.0-only.** The `main/` code of both targets is derived from Tab5-Meshtastic
(Adam Wien, GPL-3.0, no "or later" grant), so the combined firmware must be GPL-3.0 with source available.
All other components are permissive (MIT, Apache-2.0, BSD, zlib, OFL, CC BY) and compatible with GPL-3.0 provided
their notices are kept (done in `THIRD_PARTY_NOTICES.md` and `LICENSES/`). Apache-2.0 is compatible with GPL-3.0
(not GPL-2.0).

Obligations when distributing binaries (GitHub Releases, M5Burner):
1. Publish the corresponding source (this repository at the release tag) and say where it is: the repo URL goes in the
   M5Burner "Github link" and the release notes.
2. Keep `LICENSE`, `THIRD_PARTY_NOTICES.md`, `LICENSES/` and the original file headers. Changed files must say they were changed.
3. Offer the licence text with the binary (README links it; the Release page should too).
4. No extra restrictions: do not add terms that forbid commercial use or redistribution.
5. Credit Adam Wien and MeshCore (README does). A courtesy message to Adam Wien is recommended, not required.

## Separate project for JC1060?

No. One repository with `targets/tab5` and `targets/jc1060` is fine: same licence, same upstream, shared UI code (now
duplicated in each target; a later refactor into `shared/` is possible). Each target has its own release image.

## Component table

See `THIRD_PARTY_NOTICES.md` for the full list with copyright holders and sources. Summary:

| Component | Licence | Compatible | Action |
|---|---|---|---|
| Tab5-Meshtastic (derived code) | GPL-3.0 | defines the project licence | credit, keep headers |
| MeshCore + lib/ed25519 | MIT / zlib | yes | notices kept |
| RadioLib | MIT | yes | notices kept |
| rweather Crypto, Densaugeo base64 | MIT | yes | notices kept |
| LVGL 9.6.0 (+ lodepng) | MIT / zlib | yes | notices kept |
| ESP-IDF 5.4.1, esp_hosted, esp_wifi_remote, eppp_link, esp_lvgl_port, touch/i2c components | Apache-2.0 (+ BSD parts) | yes | not stored in repo; pinned in `dependencies.lock` |
| M5Stack Tab5 board support (`m5_tab5_component`) | MIT, (c) 2025 M5Stack Technology CO LTD, from [M5Tab5-UserDemo](https://github.com/m5stack/M5Tab5-UserDemo) | yes | verbatim `LICENSE` in `LICENSES/MIT-M5Stack.txt` |
| Espressif LCD/port sources in `components/` | Apache-2.0 | yes | headers kept |
| FatFs (ChaN) | FatFs licence (BSD-style) | yes | licence in `LICENSES/` |
| Montserrat (built-in + Latin subset), Font Awesome Free, Material Icons | OFL / CC BY 4.0 / Apache-2.0 | yes | credited |
| Twemoji (emoji_data.c) | CC BY 4.0 | yes if credited | credited in README + notices; also add an in-app credit (below) |
| C6 `c6_network_adapter.bin` | Apache-2.0 (ESP-Hosted-MCU and ESP-IDF 5.x RF libraries, object form) | yes | provenance in `docs/C6-FIRMWARE.md` |

## Pre-release checklist (status 3 December 2026, Europe/London)

| # | Item | Status |
|---|---|---|
| 1 | Repository URL in the User-Agent and in the app's credits (`CONFIG_MCP4_REPO_URL`) | DONE: `https://github.com/Skillie-ZA/MeshCore-P4`. Change it (menuconfig / `main/Kconfig.projbuild`) if the repository is created under another name or account, then rebuild. |
| 2 | OpenStreetMap tile policy | DONE. No area/bulk download for tile.openstreetmap.org (`area_ok=false`; a custom URL pointing at tile.openstreetmap.org / tile.osm.org is refused too). "Update maps" shows an explanation instead. Tiles are requested only for the view, one at a time (<= 2/s), no start-up or Wi-Fi-up warming of tiles outside the view. Cache: kept >= 7 days (longer if `Cache-Control: max-age` / `Expires` say so, max 30), re-fetched only when looked at after that, offline and failed re-fetches keep the old tile. Not implemented: conditional `If-None-Match` revalidation (no per-tile ETag storage on the card). |
| 3 | Esri World Imagery / World Topo | DONE: both providers removed. |
| 4 | Flash test of the images built from this tree | DONE on 3 Dec 2026: both boards, app image only, boot logs clean. |
| 5 | C6 co-processor firmware provenance | DONE: `docs/C6-FIRMWARE.md`. Byte-identical to pioarduino/esp-hosted-mcu-firmware v3.0.6 `network_adapter_esp32c6.bin` (Apache-2.0, ESP-Hosted-MCU, ESP-IDF 5.5.5). Earlier text saying it came from Tab5-Meshtastic was wrong and is corrected. |
| 6 | In-app credits | DONE: Settings > Main > "Credits & licence" (MeshCore MIT, Tab5-Meshtastic by Adam Wien GPL-3.0, LVGL, RadioLib (Tab5), Twemoji CC BY 4.0, OpenStreetMap contributors ODbL, ESP-IDF, GPL-3.0 and the source URL). Map attribution uses the real (c) sign. |
| 7 | Fonts: (c) and Latin-1, no empty boxes | DONE: Montserrat (OFL-1.1) Latin-1 / Latin Extended-A / punctuation subset added as the first fallback; any other codepoint without a glyph draws a small grey dot instead of an empty box. Twemoji (815 emoji) still used for emoji. |
| 8 | VERIFY the M5Stack component licence text and Espressif driver source URLs in the notices | DONE, 3 Dec 2026: M5Stack MIT text copied verbatim from [M5Tab5-UserDemo `LICENSE`](https://github.com/m5stack/M5Tab5-UserDemo/blob/main/LICENSE) (SPDX MIT, (c) 2025 M5Stack Technology CO LTD). ESP-IDF v5.4.1, esp-hosted-mcu and the PHY/Wi-Fi library `LICENSE` files are Apache-2.0 (official text in `LICENSES/Apache-2.0.txt`; copyright Espressif Systems (Shanghai) CO LTD). LCD drivers: Apache-2.0 from esp-iot-solution / esp-bsp / the ESP Component Registry. The earlier “proprietary radio library” wording was wrong for IDF 5.4.1 and is corrected. |
| 9 | Contact Adam Wien (courtesy; Tab5-Meshtastic is GPL-3.0 and this project derives from it) | OPEN (owner decision). |
| 10 | README/M5Burner images (`docs/images/`) | DONE: `hero.jpg` and `banner.jpg` are a forest product shot of Live View at a regional zoom (no local street-level labels). Earlier close-up chat/map screenshots were removed before publish. |

Other notes: JC1060 panel init table comes from community Guition demos / ESPHome (credited, no licence on register values).
Trademarks: use "for M5Stack Tab5" and "MeshCore-compatible" descriptively only; no logos; the project name is MeshCore-P4.
Suggested alternative names: MeshCore-Tab5, meshcore-esp32p4, MeshCore-Tab5-JC1060.

## M5Burner

Publishing needs an M5Stack community account: M5Burner -> USER CUSTOM -> Publish with Name, Version, Description, Device
Type, GitHub link, firmware (merged .bin, flashed at 0x0) and a cover image. Choose public or private (private gives a Share
Code). Draft text: `release/M5BURNER_LISTING_tab5.md`. M5Stack's terms (accept in the app) apply; the image must be
yours or openly licensed to redistribute, which GPL-3.0 satisfies when source is linked.

## Secrets and privacy scan (staging copy)

Scanned all tracked files plus `strings` on both merged images for: Wi-Fi SSIDs/passwords, API keys, tokens, private
keys, node names, device MACs, home IPs/hostnames, emails, personal paths and the home location.
Result: none left. Handled while staging:
- Default map centre (was a hard-coded private location in `map_view.cpp`, `ui_findmy.inc`, `route_cache.cpp`) is now
  Kconfig `MCP4_DEFAULT_LAT_E6/LON_E6` (default Greenwich 51.4779, -0.0015).
- User-Agent no longer imitates MeshCore; it uses `CONFIG_MCP4_REPO_URL`.
- Personal paths in comments and the JC1060 `lcd_tools.cpp` removed; `dependencies.lock` has no absolute paths.
- Node names, saved Wi-Fi and keys live only in on-device NVS, never in source or images.
Remaining non-secret hits: the public MeshCore "Public" channel key in two code comments (published upstream); the
BLE passkey default `123456` (MeshCore's documented default).
Re-run the scan after any change: `git ls-files -z | xargs -0 rg -n -i -a '<your names>|/Users/|192\.168\.'`.
