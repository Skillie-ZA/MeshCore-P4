# Release images

Merged images (flash at **0x0**, ESP32-P4, 16 MB, DIO, 80 MHz):

| File | Device |
|---|---|
| `tab5/meshcore-p4-tab5-<ver>-merged.bin` | M5Stack Tab5 + Wio-SX1262 (native MeshCore) |
| `jc1060/meshcore-p4-jc1060-<ver>-merged.bin` | Guition JC1060P470 (BLE companion) |

`.bin` files are git-ignored: attach them to a GitHub Release (tag `v<ver>`), not the repository.
`SHA256SUMS` lists the hashes of the images built from this tree. Verify with `shasum -a 256 -c SHA256SUMS`.
Rebuild with `scripts/build.sh tab5|jc1060` (this regenerates the files, so rewrite `SHA256SUMS` afterwards).
