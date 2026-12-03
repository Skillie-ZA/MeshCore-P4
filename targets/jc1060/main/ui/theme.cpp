// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Light / dark palettes and the live theme switch.
 *
 * Widgets store their colours as local style values. A live switch walks
 * every object on the screen and the top/sys layers and swaps each colour
 * that matches a token of the old palette for the same token of the new one
 * (each palette's values are unique, so the swap is exact both ways). Views
 * rebuilt afterwards read the new palette directly. LVGL's default theme
 * (text areas, cursor, placeholder, scrollbars) is switched to dark too.
 */
#include "theme.h"

#include "esp_log.h"
#include "nvs.h"
#include "src/core/lv_obj_private.h"
#include "src/core/lv_obj_style_private.h"

static const ui_palette_t PAL_LIGHT = {
    .bg = 0xF9F1DE, .navy = 0x1F2A37, .navy_tx = 0xFFFFFF, .navy_sub = 0xC5CDD6, .blue = 0x1E6FE0,
    .bubble_in = 0xEDE2CA, .ink = 0x1A1A1A, .mid = 0x6B7280, .dim = 0x9CA3AF, .line = 0xE6D9BE,
    .surf = 0xF1E6CF, .avatar = 0xDFD0B2, .red = 0xE53935, .green = 0x2E9D57, .key = 0xFDF8EC,
    .kbd = 0xD8CAAD, .nav_bg = 0xF5EBD5, .avatar_tx = 0x4B5563, .navy_press = 0x2F3B4A,
    .bubble_fail = 0x9DB8E8, .map_box = 0xEDE4D0, .map_attr = 0x333333,
};

static const ui_palette_t PAL_DARK = {
    .bg = 0x11161D, .navy = 0x1C2531, .navy_tx = 0xFFFFFF, .navy_sub = 0x9AA7B6, .blue = 0x3B82F6,
    .bubble_in = 0x263241, .ink = 0xE8ECF1, .mid = 0xA3ADBA, .dim = 0x6E7987, .line = 0x2A3441,
    .surf = 0x1F2834, .avatar = 0x2E3A4A, .red = 0xEF5350, .green = 0x43B66B, .key = 0x2B3644,
    .kbd = 0x161D26, .nav_bg = 0x18202A, .avatar_tx = 0xC8D0DA, .navy_press = 0x34445A,
    .bubble_fail = 0x34507A, .map_box = 0x202A37, .map_attr = 0xC0C8D2,
};

const ui_palette_t* g_pal = &PAL_DARK;
static bool s_dark = true;

#define N_TOK (sizeof(ui_palette_t) / sizeof(uint32_t))

static void base_theme(bool dark)
{
    lv_display_t* d = lv_display_get_default();
    if (!d) return;
    lv_theme_t* th = lv_theme_default_init(d, lv_palette_main(LV_PALETTE_BLUE), lv_palette_main(LV_PALETTE_RED),
                                           dark, LV_FONT_DEFAULT);
    if (th) lv_display_set_theme(d, th);
}

void theme_init(void)
{
    uint8_t v = 1; /* dark by default */
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "dark", &v);
        nvs_close(h);
    }
    s_dark = v != 0;
    g_pal = s_dark ? &PAL_DARK : &PAL_LIGHT;
    base_theme(s_dark);
    ESP_LOGI("theme", "%s theme", s_dark ? "dark" : "light");
}

bool theme_is_dark(void) { return s_dark; }

static const lv_style_prop_t COLOR_PROPS[] = {
    LV_STYLE_BG_COLOR, LV_STYLE_BG_GRAD_COLOR, LV_STYLE_BORDER_COLOR, LV_STYLE_OUTLINE_COLOR,
    LV_STYLE_SHADOW_COLOR, LV_STYLE_TEXT_COLOR, LV_STYLE_LINE_COLOR, LV_STYLE_ARC_COLOR,
};

static bool map_color(const ui_palette_t* from, const ui_palette_t* to, uint32_t c, uint32_t* out)
{
    const uint32_t* f = (const uint32_t*)from;
    const uint32_t* t = (const uint32_t*)to;
    for (size_t i = 0; i < N_TOK; ++i)
        if (f[i] == c) { *out = t[i]; return true; }
    return false;
}

static void remap_obj(lv_obj_t* o, const ui_palette_t* from, const ui_palette_t* to)
{
    for (uint32_t i = 0; i < o->style_cnt; ++i) {
        lv_obj_style_t* os = &o->styles[i];
        if (!os->is_local) continue;
        lv_style_t* st = (lv_style_t*)os->style;
        for (size_t p = 0; p < sizeof(COLOR_PROPS) / sizeof(COLOR_PROPS[0]); ++p) {
            lv_style_value_t v;
            if (lv_style_get_prop(st, COLOR_PROPS[p], &v) != LV_STYLE_RES_FOUND) continue;
            uint32_t nc;
            if (map_color(from, to, lv_color_to_u32(v.color) & 0xFFFFFF, &nc)) {
                v.color = lv_color_hex(nc);
                lv_style_set_prop(st, COLOR_PROPS[p], v);
            }
        }
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; ++i) remap_obj(lv_obj_get_child(o, (int32_t)i), from, to);
}

void theme_set_dark(bool dark)
{
    if (dark == s_dark) return;
    const ui_palette_t* from = g_pal;
    const ui_palette_t* to = dark ? &PAL_DARK : &PAL_LIGHT;
    s_dark = dark;
    g_pal = to;
    base_theme(dark);
    lv_display_t* d = lv_display_get_default();
    lv_obj_t* roots[] = { lv_display_get_screen_active(d), lv_display_get_layer_top(d), lv_display_get_layer_sys(d),
                          lv_display_get_layer_bottom(d) };
    for (lv_obj_t* r : roots) if (r) remap_obj(r, from, to);
    lv_obj_report_style_change(nullptr);
    if (roots[0]) lv_obj_invalidate(roots[0]);
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "dark", dark ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI("theme", "switched to %s", dark ? "dark" : "light");
}
