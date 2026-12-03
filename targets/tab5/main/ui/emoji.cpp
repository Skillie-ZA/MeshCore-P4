// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "emoji.h"
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "emoji_data.h"

/* Text fonts with the emoji font as fallback (see theme.h). */
lv_font_t g_font_14, g_font_16, g_font_20, g_font_24, g_font_28, g_font_32, g_font_40, g_font_48;

/* Latin-1 / Latin Extended-A / punctuation (Montserrat, OFL-1.1): first fallback after the ASCII-only built-in fonts. */
extern "C" {
extern const lv_font_t mcp4_latin_14;
extern const lv_font_t mcp4_latin_16;
extern const lv_font_t mcp4_latin_20;
extern const lv_font_t mcp4_latin_24;
extern const lv_font_t mcp4_latin_28;
extern const lv_font_t mcp4_latin_32;
extern const lv_font_t mcp4_latin_40;
extern const lv_font_t mcp4_latin_48;
}
static lv_font_t s_lat[8];

static lv_image_dsc_t* s_dsc;      /* one per emoji, PSRAM */
static uint16_t* s_sorted;         /* table indices sorted by key */
static lv_image_dsc_t s_blank;     /* 1px wide, transparent: FE0F, ZWJ, skin tones */
static uint8_t s_blank_px[EMOJI_PX * 3];
static lv_font_t* s_font;
static lv_image_dsc_t s_unk;       /* neutral dot for codepoints no font has (instead of an empty box) */
static uint8_t s_unk_px[8 * EMOJI_PX * 3];

static int cmp_key(const void* a, const void* b)
{
    uint32_t ka = emoji_table[*(const uint16_t*)a].key, kb = emoji_table[*(const uint16_t*)b].key;
    return ka < kb ? -1 : ka > kb;
}

static int find(uint32_t key)
{
    int lo = 0, hi = EMOJI_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t k = emoji_table[s_sorted[mid]].key;
        if (k == key) return s_sorted[mid];
        if (k < key) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}

const lv_image_dsc_t* emoji_image(int idx) { return idx >= 0 && idx < EMOJI_COUNT ? &s_dsc[idx] : nullptr; }

static const void* path_cb(const lv_font_t*, uint32_t u, uint32_t next, int32_t* ofs_y, void*)
{
    *ofs_y = -3;
    if (u == 0xFE0F || u == 0xFE0E || u == 0x200D || u == 0x20E3 || (u >= 0x1F3FB && u <= 0x1F3FF) ||
        (u >= 0xE0020 && u <= 0xE007F))
        return &s_blank;
    if (u >= 0x1F1E6 && u <= 0x1F1FF) { /* regional indicator pair = flag */
        if (next >= 0x1F1E6 && next <= 0x1F1FF) {
            int i = find((u << 8) | (next - 0x1F1E6));
            if (i >= 0) return &s_dsc[i];
        }
        return &s_blank;
    }
    if (u < 0x20 || (u >= 0x7F && u < 0xA0)) return &s_blank; /* control codes: nothing */
    int i = u >= 0x2000 ? find(u) : -1;
    return i >= 0 ? &s_dsc[i] : &s_unk; /* not in any font: a small grey dot, never the empty placeholder box */
}

static void init_dsc(lv_image_dsc_t* d, const uint8_t* data, int w)
{
    memset(d, 0, sizeof(*d));
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565A8;
    d->header.w = w;
    d->header.h = EMOJI_PX;
    d->header.stride = w * 2;
    d->data_size = w * EMOJI_PX * 3;
    d->data = data;
}

void emoji_init(void)
{
    s_dsc = (lv_image_dsc_t*)heap_caps_calloc(EMOJI_COUNT, sizeof(lv_image_dsc_t), MALLOC_CAP_SPIRAM);
    s_sorted = (uint16_t*)heap_caps_calloc(EMOJI_COUNT, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    for (int i = 0; i < EMOJI_COUNT; ++i) {
        init_dsc(&s_dsc[i], emoji_pool + emoji_table[i].off, EMOJI_PX);
        s_sorted[i] = (uint16_t)i;
    }
    qsort(s_sorted, EMOJI_COUNT, sizeof(uint16_t), cmp_key);
    init_dsc(&s_blank, s_blank_px, 1);
    init_dsc(&s_unk, s_unk_px, 8);
    { /* RGB565A8: colour plane then alpha plane. A 4x4 soft dot, mid grey, centred at x-height. */
        uint16_t* col = (uint16_t*)s_unk_px;
        uint8_t* a = s_unk_px + 8 * EMOJI_PX * 2;
        for (int i = 0; i < 8 * EMOJI_PX; ++i) col[i] = 0x8C71; /* grey */
        for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) {
            bool corner = (x == 0 || x == 3) && (y == 0 || y == 3);
            a[(11 + y) * 8 + 2 + x] = corner ? 70 : 170;
        }
    }
    s_font = lv_imgfont_create(EMOJI_PX, path_cb, nullptr);
    s_lat[0] = mcp4_latin_14; s_lat[0].fallback = s_font;
    g_font_14 = lv_font_montserrat_14; g_font_14.fallback = &s_lat[0];
    s_lat[1] = mcp4_latin_16; s_lat[1].fallback = s_font;
    g_font_16 = lv_font_montserrat_16; g_font_16.fallback = &s_lat[1];
    s_lat[2] = mcp4_latin_20; s_lat[2].fallback = s_font;
    g_font_20 = lv_font_montserrat_20; g_font_20.fallback = &s_lat[2];
    s_lat[3] = mcp4_latin_24; s_lat[3].fallback = s_font;
    g_font_24 = lv_font_montserrat_24; g_font_24.fallback = &s_lat[3];
    s_lat[4] = mcp4_latin_28; s_lat[4].fallback = s_font;
    g_font_28 = lv_font_montserrat_28; g_font_28.fallback = &s_lat[4];
    s_lat[5] = mcp4_latin_32; s_lat[5].fallback = s_font;
    g_font_32 = lv_font_montserrat_32; g_font_32.fallback = &s_lat[5];
    s_lat[6] = mcp4_latin_40; s_lat[6].fallback = s_font;
    g_font_40 = lv_font_montserrat_40; g_font_40.fallback = &s_lat[6];
    s_lat[7] = mcp4_latin_48; s_lat[7].fallback = s_font;
    g_font_48 = lv_font_montserrat_48; g_font_48.fallback = &s_lat[7];
    ESP_LOGI("emoji", "%d emoji, %d px, %u KB in flash", EMOJI_COUNT, EMOJI_PX,
             (unsigned)(EMOJI_COUNT * EMOJI_BYTES / 1024));
}
