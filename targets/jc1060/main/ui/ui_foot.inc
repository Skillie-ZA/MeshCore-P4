// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/* ui_foot.inc - footer helpers (shared by Tab5-Meshcore and JC1060-Meshcore, keep identical).
 * Every tab keeps its actions as icons in the footer: lock (left), Back to the main menu,
 * the tab's own icons, settings gear (right). No text header bar on the tabs. */
#pragma once
/* V_HOME (main menu, tiles) is in the view enum, after V_SETTINGS so the other view numbers stay */
#ifdef FONT_BAR_ICON        /* Tab5 (1280x720) */
#define FT_ICON_FONT  FONT_BAR_ICON
#define FT_BADGE_FONT FONT_BADGE
#define FT_SIDE_W     (M_LANDSCAPE ? M_NAV_H * 3 / 2 : 84) /* portrait: narrower so the map footers fit 5-6 icons */
#define FT_BTN_W      (M_LANDSCAPE ? 96 : 84)
#define FT_LAYERS_W   64  /* map source button in the Find My footer, portrait */
#define FT_LOCK_SZ    34
#define FT_TILE_H     124 /* 3x3 on 1280x720, below the status card, no scroll */
#else                       /* JC1060 (600x1024) */
#define FT_ICON_FONT  (&lv_font_montserrat_24)
#define FT_BADGE_FONT FONT_SMALL
#define FT_SIDE_W     (M_LANDSCAPE ? 76 : 64)
#define FT_BTN_W      70
#define FT_LAYERS_W   56
#define FT_LOCK_SZ    28
#define FT_TILE_H     170
#endif

static void view_home(const app_snapshot_t* s);
static uint32_t home_sig(const app_snapshot_t* s, uint32_t h);
static void ft_update(const app_snapshot_t* s);

/* one footer icon: fixed width, full footer height minus a margin, rounded so a lit (on) state reads as a chip */
static lv_obj_t* ft_btn(lv_obj_t* parent, const char* sym, lv_event_cb_t cb, void* ud)
{
    lv_obj_t* b = lv_button_create(parent);
    plain(b, C_NAV_BG);
    lv_obj_set_size(b, FT_BTN_W, M_NAV_H - 10);
    lv_obj_set_style_radius(b, 12, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_SURF), LV_STATE_PRESSED);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_OVERFLOW_VISIBLE); /* badge in the corner */
    lv_obj_t* l = label(b, sym, FT_ICON_FONT, C_MID);
    lv_obj_center(l);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}
/* map source (layers) button: Map and Find My footers; one shared setting (ui_wifi.inc) */
#define FT_LAYERS "\xEE\x94\xBB" /* Material "layers" (U+E53B) in the Find My icon font */
static lv_obj_t* ft_layers_btn(lv_obj_t* parent, int w)
{
    lv_obj_t* b = ft_btn(parent, FT_LAYERS, tiles_layers_cb, nullptr);
    lv_obj_set_style_text_font(lv_obj_get_child(b, 0), &FM_ICON_FONT_SYM, 0);
    if (w > 0) lv_obj_set_width(b, w);
    return b;
}
static lv_obj_t* ft_dots_btn(lv_obj_t* parent, lv_event_cb_t cb)
{
    lv_obj_t* b = ft_btn(parent, "", cb, nullptr);
    lv_obj_delete(lv_obj_get_child(b, 0));
    dots(b, C_MID);
    return b;
}
/* colours / symbol of a footer icon, set only when they change (a colour set always redraws) */
static void ft_paint(lv_obj_t* b, const char* sym, uint32_t bg, uint32_t fg)
{
    if (!b) return;
    lv_obj_t* l = lv_obj_get_child(b, 0);
    if (sym && l && lv_obj_check_type(l, &lv_label_class)) set_lbl(l, sym);
    lv_color_t cb = lv_color_hex(bg), cf = lv_color_hex(fg);
    if (!lv_color_eq(lv_obj_get_style_bg_color(b, LV_PART_MAIN), cb)) lv_obj_set_style_bg_color(b, cb, 0);
    if (l && lv_obj_check_type(l, &lv_label_class) && !lv_color_eq(lv_obj_get_style_text_color(l, LV_PART_MAIN), cf))
        lv_obj_set_style_text_color(l, cf, 0);
}
/* red count badge, top right of a footer icon or tile */
static lv_obj_t* ft_badge(lv_obj_t* btn)
{
    lv_obj_t* bd = box(btn, C_RED);
    lv_obj_add_flag(bd, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(bd, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_min_width(bd, 28, 0);
    lv_obj_set_style_pad_hor(bd, 6, 0);
    lv_obj_set_style_pad_ver(bd, 1, 0);
    lv_obj_set_style_radius(bd, 12, 0);
    lv_obj_align(bd, LV_ALIGN_TOP_RIGHT, -2, 2);
    lv_obj_t* t = label(bd, "0", FT_BADGE_FONT, 0xFFFFFF);
    lv_obj_center(t);
    lv_obj_remove_flag(bd, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(bd, LV_OBJ_FLAG_HIDDEN);
    return bd;
}
static void ft_badge_set(lv_obj_t* bd, int n)
{
    if (!bd) return;
    if (n > 0) {
        char t[8];
        snprintf(t, sizeof(t), "%d", n > 99 ? 99 : n);
        set_lbl(lv_obj_get_child(bd, 0), t);
        if (lv_obj_has_flag(bd, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(bd, LV_OBJ_FLAG_HIDDEN);
    } else if (!lv_obj_has_flag(bd, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(bd, LV_OBJ_FLAG_HIDDEN);
}
