// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
#pragma once
#include "lvgl.h"
#include <stdint.h>

/* MeshCore-app look. Two real palettes (light: cream Material theme with a
 * navy app bar; dark: blue-grey night theme). Every colour the UI uses comes
 * from the active palette, so C_* tokens read the palette at run time. */
typedef struct {
    uint32_t bg, navy, navy_tx, navy_sub, blue, bubble_in, ink, mid, dim, line, surf, avatar,
             red, green, key, kbd, nav_bg, avatar_tx, navy_press, bubble_fail, map_box, map_attr;
} ui_palette_t;

extern const ui_palette_t* g_pal;

#define C_BG          (g_pal->bg)
#define C_NAVY        (g_pal->navy)        /* app bar, toasts */
#define C_NAVY_TX     (g_pal->navy_tx)     /* text on app bar / accent */
#define C_NAVY_SUB    (g_pal->navy_sub)
#define C_BLUE        (g_pal->blue)        /* accent, outgoing bubble */
#define C_BUBBLE_IN   (g_pal->bubble_in)
#define C_INK         (g_pal->ink)         /* primary text */
#define C_MID         (g_pal->mid)         /* secondary text */
#define C_DIM         (g_pal->dim)
#define C_LINE        (g_pal->line)        /* dividers */
#define C_SURF        (g_pal->surf)        /* raised surfaces, secondary buttons */
#define C_AVATAR      (g_pal->avatar)
#define C_RED         (g_pal->red)
#define C_GREEN       (g_pal->green)
#define C_KEY         (g_pal->key)         /* on-screen key */
#define C_KBD         (g_pal->kbd)         /* on-screen keyboard tray */
#define C_NAV_BG      (g_pal->nav_bg)      /* bottom navigation bar */
#define C_AVATAR_TX   (g_pal->avatar_tx)
#define C_NAVY_PRESS  (g_pal->navy_press)
#define C_BUBBLE_FAIL (g_pal->bubble_fail)
#define C_MAP_BOX     (g_pal->map_box)
#define C_MAP_ATTR    (g_pal->map_attr)
#define C_ON_ACCENT   0xFFFFFFu            /* text on accent / red fills, both themes */

/* Load the saved theme (default dark) and set LVGL's base theme. Call with
 * the LVGL lock held, before any widget is built. */
void theme_init(void);
bool theme_is_dark(void);
/* Switch live: recolours every existing widget, saves the choice. LVGL lock held. */
void theme_set_dark(bool dark);

/* Montserrat copies with the colour-emoji font as fallback (ui/emoji.cpp). */
extern lv_font_t g_font_14, g_font_16, g_font_20, g_font_24, g_font_28, g_font_32, g_font_40, g_font_48;
#define FONT_TITLE (&g_font_48) /* 28x2 is 56; 48 is the largest built-in Montserrat */
#define FONT_ROW   (&g_font_32) /* list / object rows: header type scale */
#define FONT_BODY  (&g_font_32)
#define FONT_META  (&g_font_20)
#define FONT_KEY   (&g_font_40)
#define FONT_SMALL (&g_font_20)

/* Screen size in the current orientation. Settings > Display > Orientation is
 * stored in NVS ("mcui"/"orient") and applied when the display starts, so
 * every layout reads these at run time instead of fixed numbers. */
#ifdef __cplusplus
extern "C" {
#endif
extern int     g_scr_w, g_scr_h;
extern uint8_t g_orient;                 /* ORIENT_* below */
void           orient_save(uint8_t o);   /* NVS only; applied at the next start */
#ifdef __cplusplus
}
#endif
enum { ORIENT_LANDSCAPE = 0, ORIENT_PORTRAIT = 1, ORIENT_LANDSCAPE_FLIP = 2, ORIENT_PORTRAIT_FLIP = 3 };
#define M_SCREEN_W  (g_scr_w)
#define M_SCREEN_H  (g_scr_h)
#define ORIENT_DEFAULT ORIENT_LANDSCAPE /* the panel layout this board was built around */
#define M_LANDSCAPE (g_scr_w > g_scr_h)
/* Board type scale (Tab5: large fonts and touch targets) - not the orientation. */
/* bottom sheets / cards: readable width centred in landscape, full width in portrait */
#define M_SHEET_W (M_LANDSCAPE ? (g_scr_w * 7 / 8 < 880 ? g_scr_w * 7 / 8 : 880) : g_scr_w)
#define UI_BIG 1
#define M_APPBAR_H 80  /* slim bars: half of the doubled 160 / 140 */
#define M_HUD_H    44  /* top strip: device and radio battery, SNR bar, clock */
#define M_NAV_H    70
/* Header / footer use smaller type than the content so they fit the slim bars. */
#define FONT_BAR_TITLE (&g_font_32)
#define FONT_BAR_SUB   (&g_font_20)
#define FONT_BAR_ICON  (&lv_font_montserrat_32)
#define FONT_NAV       (&g_font_32)
#define FONT_BADGE     (&g_font_20)
#define M_BAR_BTN  64
