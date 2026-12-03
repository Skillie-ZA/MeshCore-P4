// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/* ui_nav.inc - the footer and the main menu (shared by Tab5-Meshcore and JC1060-Meshcore, keep identical).
 * Footer: lock (left: hold 0.5 s to lock, keep holding for the power menu) | Back to the main menu |
 * this tab's action icons | gear (right: Settings; Find My opens its own settings).
 * Top strip: device battery, radio battery, a four-bar signal meter, and the clock, always, at the top right. */
enum { FTG_HOME = 0, FTG_CONTACTS, FTG_CHANNELS, FTG_MAP, FTG_FIND, FTG_TRACER, FTG_LIVE, FTG_N };
static lv_obj_t* s_ft_back;
static lv_obj_t* s_ft_back_badge;
static lv_obj_t* s_ft_gear;
static lv_obj_t* s_ft_grp[FTG_N];
static lv_obj_t* s_tr_map_btn;
static lv_obj_t* s_tr_flow_btn;
static lv_obj_t* s_tr_hop_btn;
static lv_obj_t* s_tr_hop_badge;
static void ft_tr_paint(void);
static void tr_hop_badge_set(void);
static void tr_map_cb(lv_event_t*) { map_set_tracer_graph(false); ft_tr_paint(); }
static void tr_flow_cb(lv_event_t*) { map_set_tracer_graph(true); ft_tr_paint(); }
static void tr_clear_cb(lv_event_t*) { pkt_tracer_clear(); map_tracer_tick(snapbuf()); }
static void tr_hop_cb(lv_event_t*) { map_tracer_cycle_hop_limit(); tr_hop_badge_set(); }

/* Tiny sitting rabbit, drawn in the footer (LVGL has no bunny symbol). Theme colour follows the button text. */
static void tr_bunny_blob(lv_layer_t* layer, lv_color_t c, int x, int y, int w, int h)
{
    if (!layer || w < 2 || h < 2) return;
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = c;
    rd.bg_opa = LV_OPA_COVER;
    rd.radius = (w < h ? w : h) / 2;
    rd.border_width = 0;
    lv_area_t a;
    a.x1 = (lv_coord_t)(x - w / 2);
    a.y1 = (lv_coord_t)(y - h / 2);
    a.x2 = (lv_coord_t)(x + (w - 1) / 2);
    a.y2 = (lv_coord_t)(y + (h - 1) / 2);
    lv_draw_rect(layer, &rd, &a);
}

static void tr_bunny_draw_cb(lv_event_t* e)
{
    if (lv_event_get_code(e) != LV_EVENT_DRAW_POST) return;
    lv_obj_t* obj = (lv_obj_t*)lv_event_get_current_target(e);
    lv_layer_t* layer = lv_event_get_layer(e);
    if (!obj || !layer) return;
    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    int unit = (box.y2 - box.y1) / 18;
    if (unit < 2) unit = 2;
    int cx = (box.x1 + box.x2) / 2;
    int cy = (box.y1 + box.y2) / 2 + unit; /* a little room for the hop badge */
    lv_color_t fg = lv_obj_get_style_text_color(obj, LV_PART_MAIN);
    lv_color_t bg = lv_obj_get_style_bg_color(obj, LV_PART_MAIN);
    tr_bunny_blob(layer, fg, cx - 3 * unit, cy - 5 * unit, 2 * unit + 1, 6 * unit);
    tr_bunny_blob(layer, fg, cx + 3 * unit, cy - 5 * unit, 2 * unit + 1, 6 * unit);
    tr_bunny_blob(layer, bg, cx - 3 * unit, cy - 5 * unit, unit, 3 * unit);
    tr_bunny_blob(layer, bg, cx + 3 * unit, cy - 5 * unit, unit, 3 * unit);
    tr_bunny_blob(layer, fg, cx, cy - unit, 6 * unit, 6 * unit);
    tr_bunny_blob(layer, fg, cx, cy + 3 * unit + 1, 7 * unit, 5 * unit);
    tr_bunny_blob(layer, fg, cx - 2 * unit, cy + 5 * unit, 3 * unit, 2 * unit);
    tr_bunny_blob(layer, fg, cx + 2 * unit, cy + 5 * unit, 3 * unit, 2 * unit);
    tr_bunny_blob(layer, bg, cx - unit, cy - unit - 1, unit, unit);
    tr_bunny_blob(layer, bg, cx + unit, cy - unit - 1, unit, unit);
}

static void tr_hop_badge_set(void)
{
    if (!s_tr_hop_badge) return;
    int lim = map_tracer_hop_limit();
    if (lim < 0) lim = 0;
    if (lim > 6) lim = 6;
    char t[8];
    if (lim <= 0) snprintf(t, sizeof(t), "All");
    else snprintf(t, sizeof(t), "%d", lim);
    set_lbl(lv_obj_get_child(s_tr_hop_badge, 0), t);
    if (lv_obj_has_flag(s_tr_hop_badge, LV_OBJ_FLAG_HIDDEN))
        lv_obj_remove_flag(s_tr_hop_badge, LV_OBJ_FLAG_HIDDEN);
}

static void ft_tr_paint(void)
{
    bool g = map_tracer_graph();
    ft_paint(s_tr_map_btn, nullptr, g ? C_NAV_BG : C_BLUE, g ? C_MID : 0xFFFFFF);
    ft_paint(s_tr_flow_btn, nullptr, g ? C_BLUE : C_NAV_BG, g ? 0xFFFFFF : C_MID);
    if (s_tr_hop_btn) {
        lv_obj_set_style_text_color(s_tr_hop_btn, lv_color_hex(C_MID), 0);
        lv_obj_invalidate(s_tr_hop_btn);
    }
    tr_hop_badge_set();
}


static void ft_home_cb(lv_event_t*) { go(V_HOME); }
static void ft_gear_cb(lv_event_t* e)
{
    if (s_view == V_FIND) fm_settings_cb(e); /* Settings, opened at its Find My section */
    else settings_cb(e);
}

static lv_obj_t* ft_side(lv_obj_t* parent, bool lock)
{
    lv_obj_t* b = lv_button_create(parent);
    plain(b, C_NAV_BG);
    lv_obj_set_size(b, FT_SIDE_W, LV_PCT(100));
    lv_obj_set_style_bg_color(b, lv_color_hex(C_SURF), LV_STATE_PRESSED);
    lv_obj_set_style_border_side(b, lock ? LV_BORDER_SIDE_RIGHT : LV_BORDER_SIDE_LEFT, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(C_LINE), 0);
    if (lock) {
        lv_obj_center(lk_icon(b, FT_LOCK_SZ, C_MID));
        lv_obj_add_event_cb(b, lk_nav_cb, LV_EVENT_ALL, nullptr);
    } else {
        lv_obj_center(label(b, LV_SYMBOL_SETTINGS, FT_ICON_FONT, C_MID));
        lv_obj_add_event_cb(b, ft_gear_cb, LV_EVENT_CLICKED, nullptr);
    }
    return b;
}

/* Find My keeps its own buttons (state colours, captions, hold on Auto): they move from the map's left
 * column into the footer. The map controls stay on the map (right column). */
static int s_ft_fm_w = FM_FAB + 8; /* narrower in portrait so the map source button fits too */
static void ft_adopt_fm(fm_cbtn_t* c, lv_obj_t* grp)
{
    if (!c->btn) return;
    lv_obj_set_parent(c->btn, grp);
    lv_obj_set_size(c->btn, s_ft_fm_w, M_NAV_H - 6);
    lv_obj_set_style_shadow_width(c->btn, 0, 0);
    lv_obj_set_style_radius(c->btn, 12, 0);
    lv_obj_add_flag(c->btn, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    if (c->cap) {
        lv_obj_align(c->ico, LV_ALIGN_TOP_MID, 0, 1);
        lv_obj_set_width(c->cap, s_ft_fm_w - 4);
        lv_obj_align(c->cap, LV_ALIGN_BOTTOM_MID, 0, -1);
    }
}

static void build_nav(lv_obj_t* scr)
{
    s_nav = box(scr, C_NAV_BG);
    lv_obj_set_size(s_nav, LV_PCT(100), M_NAV_H);
    lv_obj_set_style_border_side(s_nav, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(s_nav, 1, 0);
    lv_obj_set_style_border_color(s_nav, lv_color_hex(C_LINE), 0);
    lv_obj_set_flex_flow(s_nav, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_nav, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(s_nav, LV_OBJ_FLAG_SCROLLABLE);
    ft_side(s_nav, true);
    s_ft_back = ft_btn(s_nav, LV_SYMBOL_LEFT, ft_home_cb, nullptr); /* Back: the main menu */
    lv_obj_set_style_margin_left(s_ft_back, 4, 0);
    s_ft_back_badge = ft_badge(s_ft_back);
    lv_obj_t* mid = box(s_nav, C_NAV_BG);
    lv_obj_set_height(mid, LV_PCT(100));
    lv_obj_set_width(mid, 0);
    lv_obj_set_flex_grow(mid, 1);
    lv_obj_remove_flag(mid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(mid, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    for (int g = 0; g < FTG_N; ++g) {
        lv_obj_t* c = box(mid, C_NAV_BG);
        lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
        lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(c, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(c, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
        lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
        s_ft_grp[g] = c;
    }
    /* main menu: advertise */
    ft_btn(s_ft_grp[FTG_HOME], LV_SYMBOL_WIFI, advert_cb, nullptr);
    /* Contacts: sort, filter, group (lit when not the default), advertise */
    s_tool_sort = ft_btn(s_ft_grp[FTG_CONTACTS], LV_SYMBOL_LIST, csort_open_cb, nullptr);
    s_tool_filter = ft_btn(s_ft_grp[FTG_CONTACTS], LV_SYMBOL_BARS, cfilter_open_cb, nullptr);
    s_tool_group = ft_btn(s_ft_grp[FTG_CONTACTS], LV_SYMBOL_DIRECTORY, cgroup_cb, nullptr);
    ft_btn(s_ft_grp[FTG_CONTACTS], LV_SYMBOL_WIFI, advert_cb, nullptr);
    /* Channels: add a channel, advertise */
    ft_btn(s_ft_grp[FTG_CHANNELS], LV_SYMBOL_PLUS, add_open_cb, nullptr);
    ft_btn(s_ft_grp[FTG_CHANNELS], LV_SYMBOL_WIFI, advert_cb, nullptr);
    /* Map: advertise, map source (the map's own controls float on it) */
    ft_btn(s_ft_grp[FTG_MAP], LV_SYMBOL_WIFI, advert_cb, nullptr);
    ft_layers_btn(s_ft_grp[FTG_MAP], 0);
    /* Find My: its action buttons, then the map source */
    {
        int mid_w = M_SCREEN_W - 2 * FT_SIDE_W - FT_BTN_W - 4; /* room between Back and the gear */
        int lw = M_LANDSCAPE ? FT_BTN_W : FT_LAYERS_W;
        int w = (mid_w - lw - 12) / 5;
        s_ft_fm_w = w < FM_FAB + 8 ? w : FM_FAB + 8;
    }
    ft_adopt_fm(&s_fc_grp, s_ft_grp[FTG_FIND]);
    ft_adopt_fm(&s_fc_req, s_ft_grp[FTG_FIND]);
    ft_adopt_fm(&s_fc_share, s_ft_grp[FTG_FIND]);
    ft_adopt_fm(&s_fc_auto, s_ft_grp[FTG_FIND]);
    ft_adopt_fm(&s_fc_mem, s_ft_grp[FTG_FIND]);
    ft_layers_btn(s_ft_grp[FTG_FIND], M_LANDSCAPE ? 0 : FT_LAYERS_W);
    if (s_fm_lcol) lv_obj_add_flag(s_fm_lcol, LV_OBJ_FLAG_HIDDEN); /* only its gear is left: the footer gear */
    if (s_fm_status) lv_obj_align(s_fm_status, LV_ALIGN_TOP_LEFT, 12, 12);
    if (s_fm_nomap) lv_obj_align(s_fm_nomap, LV_ALIGN_BOTTOM_LEFT, 12, -40);
    /* Packet tracer: Map, Flow, hop-limit (bunny), Clear. Hop cap applies to Map, Flow and the banner. */
    s_tr_map_btn = ft_btn(s_ft_grp[FTG_TRACER], LV_SYMBOL_GPS, tr_map_cb, nullptr);
    s_tr_flow_btn = ft_btn(s_ft_grp[FTG_TRACER], LV_SYMBOL_SHUFFLE, tr_flow_cb, nullptr);
    s_tr_hop_btn = ft_btn(s_ft_grp[FTG_TRACER], "", tr_hop_cb, nullptr);
    lv_obj_delete(lv_obj_get_child(s_tr_hop_btn, 0));
    lv_obj_set_style_text_color(s_tr_hop_btn, lv_color_hex(C_MID), 0);
    lv_obj_add_event_cb(s_tr_hop_btn, tr_bunny_draw_cb, LV_EVENT_DRAW_POST, nullptr);
    s_tr_hop_badge = ft_badge(s_tr_hop_btn);
    lv_obj_set_style_bg_color(s_tr_hop_badge, lv_color_hex(C_BLUE), 0);
    tr_hop_badge_set();
    ft_btn(s_ft_grp[FTG_TRACER], LV_SYMBOL_TRASH, tr_clear_cb, nullptr);

    /* Live View icons (+ - centre source hide-uncertain lock) are adopted
     * from the idle chrome into this group, same size and even spacing. */
    s_live_ft_slot = s_ft_grp[FTG_LIVE];

    s_ft_gear = ft_side(s_nav, false);
}

static int ft_group_of(int v)
{
    switch (v) {
    case V_CONTACTS: return FTG_CONTACTS;
    case V_CHANNELS: return FTG_CHANNELS;
    case V_MAP: return FTG_MAP;
    case V_FIND: return FTG_FIND;
    case V_TRACER: return FTG_TRACER;
    case V_LIVE: return FTG_LIVE;
    default: return FTG_HOME;
    }
}

/* Device battery in millivolts. 0 until that board's gauge has a reading. */
extern "C" int board_batt_mv(void);
/* 0–100, or -1 when no pack is present / the reading failed. Weak: falls back to a 1S curve. */
extern "C" int board_batt_pct(void) __attribute__((weak));
/* Milliamps into the pack. Weak and unset on a board with no current sense. */
extern "C" int board_charge_ma(void) __attribute__((weak));

/* ---------- top strip: device battery, radio battery, signal bars, clock (top right) ---------- */
#if UI_BIG
#define HUD_FONT    FONT_META
#define HUD_SIG_W   4
#define HUD_SIG_H   18
#else
#define HUD_FONT    FONT_BODY
#define HUD_SIG_W   3
#define HUD_SIG_H   16
#endif
#define HUD_SIG_GAP 2
#define HUD_SIG_N   4

static lv_obj_t* s_hud;
static lv_obj_t* s_hud_dev_tag;
static lv_obj_t* s_hud_dev_ico;
static lv_obj_t* s_hud_dev;
static lv_obj_t* s_hud_rad_tag;
static lv_obj_t* s_hud_rad_ico;
static lv_obj_t* s_hud_rad;
static int8_t    s_hud_dev_vis = -1; /* -1 unset, 0 hidden, 1 shown */
static int8_t    s_hud_rad_vis = -1;
static lv_obj_t* s_hud_sig;
static lv_obj_t* s_hud_gps_ico;
static lv_obj_t* s_hud_gps;
static lv_obj_t* s_hud_time;
static int       s_hud_bars = -2; /* -2 unset, -1 nothing heard yet, else 0..4 */

static void hud_txt_col(lv_obj_t* l, uint32_t hex)
{
    if (!l) return;
    lv_color_t c = lv_color_hex(hex);
    if (!lv_color_eq(lv_obj_get_style_text_color(l, LV_PART_MAIN), c)) lv_obj_set_style_text_color(l, c, 0);
}

/* Same steps as the Find My meter. snr4 is SNR times 4: 5 dB, 0 dB, -7 dB, -12 dB. */
static int hud_bars(int8_t snr4)
{
    return snr4 >= 20 ? 4 : snr4 >= 0 ? 3 : snr4 >= -28 ? 2 : snr4 >= -48 ? 1 : 0;
}

/* Bars keep their size. Only a colour change is painted, so the clock does not shift. */
static void hud_paint_sig(bool have, int8_t snr4)
{
    if (!s_hud_sig) return;
    int nb = have ? hud_bars(snr4) : -1;
    if (nb == s_hud_bars) return;
    s_hud_bars = nb;
    uint32_t on = nb >= 3 ? C_GREEN : nb == 2 ? 0xE0A020u : C_RED;
    for (int b = 0; b < HUD_SIG_N; ++b) {
        lv_obj_t* r = lv_obj_get_child(s_hud_sig, b);
        if (!r) continue;
        lv_color_t v = lv_color_hex(nb > b ? on : 0x3E4C5E);
        if (!lv_color_eq(lv_obj_get_style_bg_color(r, LV_PART_MAIN), v)) lv_obj_set_style_bg_color(r, v, 0);
    }
}

static lv_obj_t* hud_sig(lv_obj_t* parent)
{
    int icon_w = HUD_SIG_N * HUD_SIG_W + (HUD_SIG_N - 1) * HUD_SIG_GAP;
    lv_obj_t* ic = lv_obj_create(parent);
    lv_obj_remove_style_all(ic);
    lv_obj_set_size(ic, icon_w, HUD_SIG_H);
    lv_obj_remove_flag(ic, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ic, LV_OBJ_FLAG_SCROLLABLE);
    for (int b = 0; b < HUD_SIG_N; ++b) {
        lv_obj_t* r = lv_obj_create(ic);
        lv_obj_remove_style_all(r);
        int h = HUD_SIG_H * (b + 1) / HUD_SIG_N;
        lv_obj_set_size(r, HUD_SIG_W, h);
        lv_obj_set_pos(r, b * (HUD_SIG_W + HUD_SIG_GAP), HUD_SIG_H - h);
        lv_obj_set_style_radius(r, 1, 0);
        lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(r, lv_color_hex(0x3E4C5E), 0);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    }
    s_hud_sig = ic;
    return ic;
}

static void build_hud(lv_obj_t* scr)
{
    s_hud = box(scr, C_NAVY);
    lv_obj_set_size(s_hud, LV_PCT(100), M_HUD_H);
    lv_obj_set_flex_flow(s_hud, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_hud, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(s_hud, 12, 0);
    lv_obj_set_style_pad_right(s_hud, 14, 0);
    lv_obj_set_style_pad_column(s_hud, 8, 0);
    lv_obj_set_style_border_side(s_hud, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(s_hud, 1, 0);
    lv_obj_set_style_border_color(s_hud, lv_color_hex(C_LINE), 0);
    lv_obj_remove_flag(s_hud, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_hud, LV_OBJ_FLAG_SCROLLABLE);

    s_hud_dev_tag = label(s_hud, "DEV", HUD_FONT, C_NAVY_SUB);
    s_hud_dev_ico = label(s_hud, LV_SYMBOL_BATTERY_EMPTY, HUD_FONT, C_NAVY_SUB);
    s_hud_dev = label(s_hud, "", HUD_FONT, C_NAVY_SUB);
    lv_obj_set_style_margin_right(s_hud_dev, 10, 0);
    s_hud_rad_tag = label(s_hud, "RAD", HUD_FONT, C_NAVY_SUB);
    s_hud_rad_ico = label(s_hud, LV_SYMBOL_BATTERY_EMPTY, HUD_FONT, C_NAVY_SUB);
    s_hud_rad = label(s_hud, "", HUD_FONT, C_NAVY_SUB);
    lv_obj_set_style_margin_right(s_hud_rad, 10, 0);
    lv_obj_add_flag(s_hud_dev_tag, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_hud_dev_ico, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_hud_dev, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_hud_rad_tag, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_hud_rad_ico, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_hud_rad, LV_OBJ_FLAG_HIDDEN);
    s_hud_dev_vis = 0;
    s_hud_rad_vis = 0;
    /* GPS: icon + satellites (Tab5 M5 GPS module) or fix state (radio GPS); hidden when there is no GPS */
    s_hud_gps_ico = label(s_hud, LV_SYMBOL_GPS, HUD_FONT, C_NAVY_SUB);
    s_hud_gps = label(s_hud, "--", HUD_FONT, C_NAVY_SUB);
    lv_obj_set_style_margin_right(s_hud_gps, 10, 0);
    lv_obj_add_flag(s_hud_gps_ico, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_hud_gps, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t* sig = hud_sig(s_hud);
    lv_obj_set_style_margin_right(sig, 10, 0);
    s_hud_time = label(s_hud, "--:--", HUD_FONT, C_NAVY_TX);
}

/* Hide or show a DEV/RAD group (tag + icon + value). Only touch LV_OBJ_FLAG_HIDDEN when
 * visibility actually changes, so the flex row reflows without a per-tick invalidate. */
static void hud_batt_vis(lv_obj_t* tag, lv_obj_t* ico, lv_obj_t* txt, bool show, int8_t* state)
{
    int8_t v = show ? 1 : 0;
    if (*state == v) return;
    *state = v;
    auto set = [&](lv_obj_t* o) {
        if (!o) return;
        if (show) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    };
    set(tag);
    set(ico);
    set(txt);
}

static void hud_paint_batt(lv_obj_t* ico, lv_obj_t* txt, int p, bool charging)
{
    if (p < 0) return;
    const char* sym = LV_SYMBOL_BATTERY_EMPTY;
    uint32_t col = C_NAVY_SUB;
    char bt[16];
    snprintf(bt, sizeof(bt), "%d%%", p);
    if (p < 15) { sym = LV_SYMBOL_BATTERY_EMPTY; col = C_RED; }
    else if (p < 40) { sym = LV_SYMBOL_BATTERY_1; col = 0xE0A020; }
    else if (p < 65) { sym = LV_SYMBOL_BATTERY_2; col = C_GREEN; }
    else if (p < 90) { sym = LV_SYMBOL_BATTERY_3; col = C_GREEN; }
    else { sym = LV_SYMBOL_BATTERY_FULL; col = C_GREEN; }
    if (charging) { sym = LV_SYMBOL_CHARGE; col = C_GREEN; }
    set_lbl(ico, sym);
    hud_txt_col(ico, col);
    set_lbl(txt, bt);
    hud_txt_col(txt, col);
}

/* GPS state for the strip. Painted only when the text, colour or visibility changes. */
static void hud_paint_gps(const app_snapshot_t* s)
{
    if (!s_hud_gps) return;
    bool show = false;
    uint32_t col = C_NAVY_SUB;
    char t[16] = "--";
#ifdef UI_HAS_MBUS
    m5_gps_info_t st;
    if (m5_gps_source() != M5_GPS_SRC_COMPANION && m5_gps_get(&st) && st.present) {
        show = true;
        snprintf(t, sizeof(t), "%d", st.sats);
        col = st.fix ? C_GREEN : 0xE0A020u; /* green: fix; amber: searching */
    }
#endif
    if (!show && online(s) && s->self.gps != 0) {
        /* Radio GPS: the companion does not report satellites, only on/off and the fix. */
        show = true;
        bool fix = s->self.gps == 2 && s->self.tel_gps && (s->self.tel_lat_e6 || s->self.tel_lon_e6);
        snprintf(t, sizeof(t), "%s", s->self.gps == 1 ? "off" : fix ? "fix" : "--");
        col = s->self.gps == 1 ? C_NAVY_SUB : fix ? C_GREEN : 0xE0A020u;
    }
    static int8_t vis = -1;
    if (vis != (int8_t)show) {
        vis = (int8_t)show;
        if (show) { lv_obj_remove_flag(s_hud_gps_ico, LV_OBJ_FLAG_HIDDEN); lv_obj_remove_flag(s_hud_gps, LV_OBJ_FLAG_HIDDEN); }
        else { lv_obj_add_flag(s_hud_gps_ico, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(s_hud_gps, LV_OBJ_FLAG_HIDDEN); }
    }
    if (!show) return;
    set_lbl(s_hud_gps, t);
    hud_txt_col(s_hud_gps_ico, col);
    hud_txt_col(s_hud_gps, col);
}

static void hud_update(const app_snapshot_t* s)
{
    if (!s_hud || !s) return;
    int (*chg)(void) = board_charge_ma;
    int charge_ma = chg ? chg() : 0;
    int dev_p = -1;
    if (board_batt_pct) dev_p = board_batt_pct();
    else {
        int mv = board_batt_mv();
        dev_p = mv > 0 ? batt_pct((uint16_t)mv) : -1;
    }
    bool show_dev = dev_p >= 0;
    hud_batt_vis(s_hud_dev_tag, s_hud_dev_ico, s_hud_dev, show_dev, &s_hud_dev_vis);
    if (show_dev) hud_paint_batt(s_hud_dev_ico, s_hud_dev, dev_p, charge_ma > 50);

    /* RAD: only a companion radio over BLE or Serial reports a battery. The Tab5
     * local Wio-SX1262 has none, so hide the group in Local mode. */
    bool local_radio = false;
#ifdef RADIO_IF_LOCAL
    local_radio = ble_transport_radio_if() == RADIO_IF_LOCAL;
#endif
    int rad_p = (!local_radio && online(s) && s->self.batt_mv > 0) ? batt_pct(s->self.batt_mv) : -1;
    bool show_rad = rad_p >= 0;
    hud_batt_vis(s_hud_rad_tag, s_hud_rad_ico, s_hud_rad, show_rad, &s_hud_rad_vis);
    if (show_rad) hud_paint_batt(s_hud_rad_ico, s_hud_rad, rad_p, false);

    int8_t snr4 = 0;
    bool have = ble_transport_last_snr(&snr4);
    hud_paint_sig(have, snr4);
    hud_paint_gps(s);

    char tm[16];
    time_t now = time(nullptr);
    if (now < 1600000000) snprintf(tm, sizeof(tm), "--:--");
    else {
        struct tm tmv;
        localtime_r(&now, &tmv);
        strftime(tm, sizeof(tm), "%H:%M", &tmv);
    }
    set_lbl(s_hud_time, tm);
}

static void home_live(const app_snapshot_t* s);

/* end of update_chrome: this view's icons, Back badge (unread chats), gear state */
static void ft_update(const app_snapshot_t* s)
{
    static int last_g = -1, last_home = -1;
    int g = ft_group_of(s_view);
    if (g != last_g) {
        for (int i = 0; i < FTG_N; ++i) {
            if (i == g) lv_obj_remove_flag(s_ft_grp[i], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(s_ft_grp[i], LV_OBJ_FLAG_HIDDEN);
        }
        last_g = g;
    }
    int home = s_view == V_HOME;
    if (home != last_home) {
        if (home) lv_obj_add_flag(s_ft_back, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(s_ft_back, LV_OBJ_FLAG_HIDDEN);
        last_home = home;
    }
    ft_badge_set(s_ft_back_badge, s_unread_dm_total + s_unread_ch_total);
    lv_obj_t* gl = lv_obj_get_child(s_ft_gear, 0);
    set_lbl(gl, LV_SYMBOL_SETTINGS);
    if (!lv_color_eq(lv_obj_get_style_text_color(gl, LV_PART_MAIN), lv_color_hex(C_MID)))
        lv_obj_set_style_text_color(gl, lv_color_hex(C_MID), 0);
    hud_update(s);
    home_live(s);
    if (s_view == V_TRACER) ft_tr_paint();
}

/* ---------- main menu ---------- */
static void home_tile_cb(lv_event_t* e) { go((int)(intptr_t)lv_event_get_user_data(e)); }
static void home_card_cb(lv_event_t*) { go(V_DEVICE); }

static void home_status(const app_snapshot_t* s, char* t1, size_t n1, char* t2, size_t n2)
{
    int p = batt_pct(s->self.batt_mv);
    if (online(s)) {
        snprintf(t1, n1, "%s", s->self.name[0] ? s->self.name : "Radio");
        int k = snprintf(t2, n2, LV_SYMBOL_OK " Connected");
        if (p >= 0 && k < (int)n2) k += snprintf(t2 + k, n2 - k, "   " LV_SYMBOL_BATTERY_FULL " %d%%", p);
        if (k < (int)n2) k += snprintf(t2 + k, n2 - k, "   %d contacts", s->n_contacts);
        if (s_fm_share && k < (int)n2) snprintf(t2 + k, n2 - k, "   " LV_SYMBOL_GPS " sharing location");
    } else {
        snprintf(t1, n1, "No radio");
        snprintf(t2, n2, "%s", s->detail[0] ? s->detail : "Not connected - tap to connect");
    }
}

/* Status text and unread counts are painted onto the existing card.
 * Putting them in this hash cleared the whole home screen on every message. */
static uint32_t home_sig(const app_snapshot_t* s, uint32_t h)
{
    (void)s;
    int land = (int)M_LANDSCAPE;
    return fnv(h, &land, sizeof(land));
}

static lv_obj_t* s_home_t1;
static lv_obj_t* s_home_t2;
static lv_obj_t* s_home_dm;
static lv_obj_t* s_home_ch;

static void home_drop_cb(lv_event_t*)
{
    s_home_t1 = nullptr;
    s_home_t2 = nullptr;
    s_home_dm = nullptr;
    s_home_ch = nullptr;
}

static void home_live(const app_snapshot_t* s)
{
    if (s_view != V_HOME || !s || !s_home_t1) return;
    char t1[64], t2[160];
    home_status(s, t1, sizeof(t1), t2, sizeof(t2));
    set_lbl(s_home_t1, t1);
    set_lbl(s_home_t2, t2);
    uint32_t col = online(s) ? C_MID : C_RED;
    if (!lv_color_eq(lv_obj_get_style_text_color(s_home_t2, LV_PART_MAIN), lv_color_hex(col)))
        lv_obj_set_style_text_color(s_home_t2, lv_color_hex(col), 0);
    ft_badge_set(s_home_dm, s_unread_dm_total);
    ft_badge_set(s_home_ch, s_unread_ch_total);
}

static lv_obj_t* home_tile(lv_obj_t* grid, const char* sym, const lv_font_t* f, const char* name, int view, int badge,
                           lv_event_cb_t cb = nullptr)
{
    lv_obj_t* b = lv_button_create(grid);
    plain(b, C_SURF);
    /* 3 columns in both orientations so a 3x3 grid of 9 tiles fits without scrolling. */
    lv_obj_set_size(b, LV_PCT(31), FT_TILE_H);
    lv_obj_set_style_radius(b, 14, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_LINE), LV_STATE_PRESSED);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(b, 4, 0);
    lv_obj_set_style_pad_hor(b, 6, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* i = label(b, sym, f, C_BLUE);
    lv_obj_remove_flag(i, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* t = label(b, name, &g_font_24, C_INK);
    lv_obj_set_width(t, LV_PCT(100));
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_remove_flag(t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, cb ? cb : home_tile_cb, LV_EVENT_CLICKED, (void*)(intptr_t)view);
    lv_obj_t* bd = ft_badge(b);
    lv_obj_align(bd, LV_ALIGN_TOP_RIGHT, -6, 6);
    ft_badge_set(bd, badge);
    return bd;
}

static void view_home(const app_snapshot_t* s)
{
    char t1[64], t2[160];
    home_status(s, t1, sizeof(t1), t2, sizeof(t2));
    lv_obj_t* card = box(s_list, C_SURF);
    lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_set_style_pad_all(card, 12, 0);
    lv_obj_set_style_margin_top(card, 8, 0);
    lv_obj_set_style_margin_bottom(card, 8, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 4, 0);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(card, home_card_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* a = label(card, t1, FONT_TITLE, C_INK);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* b = label(card, t2, FONT_META, online(s) ? C_MID : C_RED);
    lv_obj_set_width(b, LV_PCT(100));
    lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
    s_home_t1 = a;
    s_home_t2 = b;
    lv_obj_add_event_cb(a, home_drop_cb, LV_EVENT_DELETE, nullptr);

    lv_obj_t* grid = box(s_list, C_BG);
    lv_obj_set_size(grid, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(grid, 8, 0);
    lv_obj_set_style_pad_column(grid, 8, 0);
    lv_obj_set_style_pad_bottom(grid, 8, 0);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    s_home_dm = home_tile(grid, LV_SYMBOL_HOME, FT_ICON_FONT, "Contacts", V_CONTACTS, s_unread_dm_total);
    s_home_ch = home_tile(grid, LV_SYMBOL_WIFI, FT_ICON_FONT, "Channels", V_CHANNELS, s_unread_ch_total);
    home_tile(grid, LV_SYMBOL_GPS, FT_ICON_FONT, "Map", V_MAP, 0);
    home_tile(grid, FMI_MYLOC, &FM_ICON_FONT_SYM, "Find My", V_FIND, 0);
    home_tile(grid, LV_SYMBOL_SHUFFLE, FT_ICON_FONT, "Activity", V_TRACER, 0);
    home_tile(grid, LV_SYMBOL_EYE_OPEN, FT_ICON_FONT, "Live View", V_LIVE, 0);
    home_tile(grid, LV_SYMBOL_SETTINGS, FT_ICON_FONT, "Settings", V_SETTINGS, 0);
}
