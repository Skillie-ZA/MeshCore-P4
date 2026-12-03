#!/bin/bash
# Regenerates main/ui/mcp4_latin_<size>.c: Montserrat Medium (OFL-1.1) Latin-1 / Latin Extended-A / punctuation subset
# used as the first fallback after LVGL's built-in ASCII-only Montserrat. Needs node + npm. Output goes to ./out.
# After generating, set .line_height / .base_line / .underline_position of each file to the values of the matching
# LVGL built-in lv_font_montserrat_<size>.c (so fallback glyphs sit on the same baseline) and prepend the SPDX/OFL header.
set -e
npm install --no-save lv_font_conv @fontsource/montserrat
F=node_modules/@fontsource/montserrat/files
R1="0xA0-0xFF,0x131,0x152,0x153,0x2013,0x2014,0x2018,0x2019,0x201A,0x201C,0x201D,0x201E,0x2022,0x2026,0x20AC,0x2122,0x2212"
R2="0x100-0x130,0x132-0x151,0x154-0x17F"
mkdir -p out
for s in 14 16 20 24 28 32 40 48; do
  npx lv_font_conv --font $F/montserrat-latin-500-normal.woff -r $R1 --font $F/montserrat-latin-ext-500-normal.woff -r $R2 \
    --size $s --bpp 4 --format lvgl --lv-font-name mcp4_latin_$s --no-compress --lv-include lvgl.h -o out/mcp4_latin_$s.c
done
