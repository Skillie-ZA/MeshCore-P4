// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Screen lock, blank screen, restart and shut down (footer lock button).
 * Shared by Tab5-Meshcore and JC1060-Meshcore; included by ui_shell.cpp after
 * the board defines LK_KEY_W, LK_KEY_H, LK_SHUTDOWN_BODY, LK_RAISE_EXTRA()
 * and lk_backlight(bool).
 *
 *  - tap the footer lock: lock at once
 *  - hold it: menu with Lock screen / Blank screen / Rotate / Restart / Shut down
 *  - locked = travel mode: the screen the user was on stays visible and live,
 *    popups too, but a transparent layer on top swallows every touch (bumps
 *    and pockets cannot open menus). A small strip at the bottom holds the
 *    unlock ring: hold it 3 s, or, when a lock PIN is set (Settings > Lock &
 *    power; empty by default), touching it shows a keypad; a physical
 *    keyboard can type the PIN at any time.
 *  - Rotate screen: Settings > Display or this menu; saved in NVS, applied by
 *    restarting the display (the panels rotate at start-up).
 *  - blank: backlight off and touches ignored; the first touch or key turns
 *    the light back on (a lock stays locked).
 * The PIN lives in NVS "mcui"/"lkpin" and is never logged or shown.
 */
#include "esp_system.h"

extern "C" void board_power_off(void); /* main.cpp */

#define LK_PIN_MIN 4
#define LK_PIN_MAX 8
#define LK_HOLD_MS 3000
#define LK_BG      0x0B1220
#define LK_SRING   (M_NAV_H - 8) /* unlock ring in the strip */

static char        s_lk_pin[LK_PIN_MAX + 1];
static char        s_lk_in[LK_PIN_MAX + 1];
/* s_lk_on, s_lk_blank: declared at the top of ui_shell.cpp (the dim code reads them) */
static lv_obj_t*   s_lk_box;   /* transparent touch-swallowing layer (lv_layer_top) */
static lv_obj_t*   s_lk_strip; /* small bottom strip: unlock ring + status */
static lv_obj_t*   s_lk_pad;   /* PIN keypad card, only after touching the ring */
static lv_obj_t*   s_lk_stat;
static lv_obj_t*   s_lk_arc;
static lv_obj_t*   s_lk_hint;
static int64_t     s_lk_pad_t;
static int         s_lk_blink;
static lv_obj_t*   s_lk_dots;
static lv_obj_t*   s_lk_blank_box;
static lv_timer_t* s_lk_hold_tm;
static lv_timer_t* s_lk_clock_tm;
static int64_t     s_lk_hold_t0;

static bool lk_pin_valid(const char* p)
{
    size_t n = strlen(p);
    if (n < LK_PIN_MIN || n > LK_PIN_MAX) return false;
    for (size_t i = 0; i < n; ++i) if (p[i] < '0' || p[i] > '9') return false;
    return true;
}

static void lk_load(void)
{
    s_lk_pin[0] = 0;
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof(s_lk_pin);
    if (nvs_get_str(h, "lkpin", s_lk_pin, &n) != ESP_OK || !lk_pin_valid(s_lk_pin)) s_lk_pin[0] = 0;
    nvs_close(h);
}

static void lk_save(void)
{
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READWRITE, &h) != ESP_OK) return;
    if (s_lk_pin[0]) nvs_set_str(h, "lkpin", s_lk_pin);
    else nvs_erase_key(h, "lkpin");
    nvs_commit(h);
    nvs_close(h);
}

static bool lk_has_pin(void) { return s_lk_pin[0] != 0; }

/* lock icon drawn from two boxes (the symbol font has no padlock) */
static lv_obj_t* lk_icon(lv_obj_t* parent, int sz, uint32_t col)
{
    lv_obj_t* c = box(parent, C_BG);
    lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
    lv_obj_set_size(c, sz, sz);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* sh = box(c, C_BG);
    lv_obj_set_style_bg_opa(sh, LV_OPA_TRANSP, 0);
    int sw = sz * 52 / 100, bw = sz / 9 < 2 ? 2 : sz / 9;
    lv_obj_set_size(sh, sw, sz * 60 / 100);
    lv_obj_set_style_border_width(sh, bw, 0);
    lv_obj_set_style_border_color(sh, lv_color_hex(col), 0);
    lv_obj_set_style_radius(sh, sw / 2, 0);
    lv_obj_align(sh, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_remove_flag(sh, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* body = box(c, col);
    lv_obj_set_size(body, sz * 78 / 100, sz * 52 / 100);
    lv_obj_set_style_radius(body, sz / 10, 0);
    lv_obj_align(body, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_remove_flag(body, LV_OBJ_FLAG_CLICKABLE);
    return c;
}

static void lk_refresh(void)
{
    if (!s_lk_on || !s_lk_box) return;
    char t[16] = "--:--", st[96];
    time_t now = time(nullptr);
    if (now > 1700000000) {
        struct tm lt;
        localtime_r(&now, &lt);
        strftime(t, sizeof(t), "%H:%M", &lt);
    }
    int un = s_unread_dm_total + s_unread_ch_total;
    if (un > 0) snprintf(st, sizeof(st), "Locked   %s   |   %d unread", t, un);
    else snprintf(st, sizeof(st), "Locked   %s", t);
    set_lbl(s_lk_stat, st);
}

static void lk_clock_cb(lv_timer_t*) { lk_refresh(); }

static void lk_set_dots(void)
{
    if (!s_lk_dots) return;
    char t[3 * LK_PIN_MAX * 2 + 4] = "";
    size_t n = strlen(s_lk_in);
    for (size_t i = 0; i < n; ++i) strcat(t, LV_SYMBOL_BULLET " ");
    set_lbl(s_lk_dots, n ? t : "Type your PIN");
}

static void lk_hint(const char* t, uint32_t col)
{
    if (!s_lk_hint) return;
    set_lbl(s_lk_hint, t);
    lv_obj_set_style_text_color(s_lk_hint, lv_color_hex(col), 0);
}

static void lk_default_hint(void)
{
    lk_hint(lk_has_pin() ? "Hold the lock 3 s, or tap it for the PIN" : "Hold the lock 3 s to unlock", 0xB8C2D0);
}

static void lk_hold_stop(void)
{
    if (s_lk_hold_tm) { lv_timer_delete(s_lk_hold_tm); s_lk_hold_tm = nullptr; }
    if (s_lk_arc) lv_arc_set_value(s_lk_arc, 0);
}

/* keypad card: shown only after the lock control is touched (and a PIN is set); hides after 15 s idle */
static void lk_pad_show(bool on)
{
    if (!s_lk_pad) return;
    if (on) {
        s_lk_pad_t = esp_timer_get_time();
        if (lv_obj_has_flag(s_lk_pad, LV_OBJ_FLAG_HIDDEN)) { memset(s_lk_in, 0, sizeof(s_lk_in)); lk_set_dots(); }
        lv_obj_remove_flag(s_lk_pad, LV_OBJ_FLAG_HIDDEN);
    } else {
        memset(s_lk_in, 0, sizeof(s_lk_in));
        lk_set_dots();
        lv_obj_add_flag(s_lk_pad, LV_OBJ_FLAG_HIDDEN);
    }
}

static void lk_unlock(const char* how)
{
    if (!s_lk_on) return;
    if (s_lk_hold_tm) { lv_timer_delete(s_lk_hold_tm); s_lk_hold_tm = nullptr; }
    if (s_lk_clock_tm) { lv_timer_delete(s_lk_clock_tm); s_lk_clock_tm = nullptr; }
    s_lk_on = false;
    memset(s_lk_in, 0, sizeof(s_lk_in));
    lv_obj_t* b = s_lk_box;
    s_lk_box = s_lk_strip = s_lk_pad = s_lk_stat = s_lk_arc = s_lk_hint = s_lk_dots = nullptr;
    if (b) lv_obj_delete(b); /* resets the pointer input; the lifting finger reaches nothing */
    lv_display_trigger_activity(nullptr);
    ESP_LOGI("ui", "screen unlocked (%s)", how);
    mark();
}

static void lk_hold_tick(lv_timer_t*)
{
    int64_t el = (esp_timer_get_time() - s_lk_hold_t0) / 1000;
    lv_display_trigger_activity(nullptr); /* holding is not idle */
    if (el >= LK_HOLD_MS) { lk_unlock("held 3 s"); return; }
    if (s_lk_arc) lv_arc_set_value(s_lk_arc, (int32_t)(el * 1000 / LK_HOLD_MS));
}

static void lk_btn_cb(lv_event_t* e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_PRESSED) {
        s_lk_hold_t0 = esp_timer_get_time();
        if (!s_lk_hold_tm) s_lk_hold_tm = lv_timer_create(lk_hold_tick, 30, nullptr);
        lk_hint("Keep holding...", 0xFFFFFF);
        if (lk_has_pin()) lk_pad_show(true);
    } else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) {
        if (s_lk_on) { lk_hold_stop(); lk_default_hint(); }
    }
}

/* a touch anywhere else: nothing happens underneath; the strip blinks once as a reminder */
static void lk_box_cb(lv_event_t* e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c != LV_EVENT_PRESSED || !s_lk_strip) return;
    lv_obj_set_style_border_color(s_lk_strip, lv_color_hex(C_BLUE), 0);
    lk_default_hint();
    s_lk_blink = 2; /* clock ticks until the border goes back */
}

static void lk_key(char k)
{
    if (!s_lk_on || !lk_has_pin()) return;
    lk_pad_show(true);
    size_t n = strlen(s_lk_in);
    if (k == '<') { if (n) s_lk_in[n - 1] = 0; }
    else if (k == 'C') s_lk_in[0] = 0;
    else if (k == 'G') {
        if (n && strcmp(s_lk_in, s_lk_pin) != 0) { memset(s_lk_in, 0, sizeof(s_lk_in)); lk_hint("Wrong PIN", C_RED); lk_set_dots(); return; }
    } else if (k >= '0' && k <= '9' && n < LK_PIN_MAX) {
        s_lk_in[n] = k;
        s_lk_in[n + 1] = 0;
        if (strlen(s_lk_in) == strlen(s_lk_pin)) {
            if (strcmp(s_lk_in, s_lk_pin) == 0) { lk_unlock("PIN"); return; }
            memset(s_lk_in, 0, sizeof(s_lk_in));
            lk_set_dots();
            lk_hint("Wrong PIN", C_RED);
            return;
        }
    }
    lk_set_dots();
    lk_default_hint();
}

static void lk_key_cb(lv_event_t* e)
{
    const char* k = (const char*)lv_event_get_user_data(e);
    lv_display_trigger_activity(nullptr);
    if (k && k[0] == 'X') { lk_pad_show(false); return; }
    if (k) lk_key(k[0]);
}

static void lk_tick(lv_timer_t*)
{
    lk_refresh();
    if (s_lk_blink && --s_lk_blink == 0 && s_lk_strip) lv_obj_set_style_border_color(s_lk_strip, lv_color_hex(0x3A4A60), 0);
    if (s_lk_pad && !lv_obj_has_flag(s_lk_pad, LV_OBJ_FLAG_HIDDEN) && esp_timer_get_time() - s_lk_pad_t > 15000000LL) lk_pad_show(false);
}

/* Anything created on the top layer while locked (download bar, ...) goes under the lock;
 * the dim wake shield and the blank layer stay above it. */
static void lk_raise(void*)
{
    if (s_lk_box) lv_obj_move_foreground(s_lk_box);
    LK_RAISE_EXTRA();
    if (s_lk_blank_box) lv_obj_move_foreground(s_lk_blank_box);
}
static void lk_top_cb(lv_event_t* e)
{
    lv_obj_t* ch = (lv_obj_t*)lv_event_get_param(e);
    if (!s_lk_on || !ch || ch == s_lk_box || lv_obj_get_parent(ch) != lv_layer_top()) return;
    lv_async_call(lk_raise, nullptr);
}

/* Travel mode: the current screen stays visible and live (popups included) but every touch
 * lands on a transparent layer. A small strip at the bottom holds the unlock control. */
static void lk_lock(void)
{
    if (s_lk_on) return;
    static bool top_hooked;
    if (!top_hooked) { lv_obj_add_event_cb(lv_layer_top(), lk_top_cb, LV_EVENT_CHILD_CREATED, nullptr); top_hooked = true; }
    s_lk_on = true;
    memset(s_lk_in, 0, sizeof(s_lk_in));
    s_lk_box = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_lk_box);
    lv_obj_set_size(s_lk_box, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_lk_box, 0, 0);
    lv_obj_add_flag(s_lk_box, LV_OBJ_FLAG_CLICKABLE); /* swallow every touch */
    lv_obj_remove_flag(s_lk_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_lk_box, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(s_lk_box, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_event_cb(s_lk_box, lk_box_cb, LV_EVENT_PRESSED, nullptr);

    /* bottom strip: [ring with lock]  Locked 12:34 | 3 unread / hint */
    const int ring = LK_SRING;
    s_lk_strip = box(s_lk_box, LK_BG);
    lv_obj_set_style_bg_opa(s_lk_strip, LV_OPA_90, 0);
    lv_obj_set_size(s_lk_strip, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s_lk_strip, M_SCREEN_W - 24, 0);
    lv_obj_set_style_radius(s_lk_strip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_lk_strip, 2, 0);
    lv_obj_set_style_border_color(s_lk_strip, lv_color_hex(0x3A4A60), 0);
    lv_obj_set_style_pad_all(s_lk_strip, 6, 0);
    lv_obj_set_style_pad_right(s_lk_strip, 22, 0);
    lv_obj_set_style_pad_column(s_lk_strip, 14, 0);
    lv_obj_set_flex_flow(s_lk_strip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_lk_strip, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(s_lk_strip, LV_OBJ_FLAG_CLICKABLE); /* touches outside the ring hit the swallow layer */
    lv_obj_align(s_lk_strip, LV_ALIGN_BOTTOM_MID, 0, -8);

    lv_obj_t* rg = box(s_lk_strip, LK_BG);
    lv_obj_set_style_bg_opa(rg, LV_OPA_TRANSP, 0);
    lv_obj_set_size(rg, ring, ring);
    lv_obj_remove_flag(rg, LV_OBJ_FLAG_CLICKABLE);
    s_lk_arc = lv_arc_create(rg);
    lv_obj_set_size(s_lk_arc, ring, ring);
    lv_obj_center(s_lk_arc);
    lv_obj_remove_flag(s_lk_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_arc_set_rotation(s_lk_arc, 270);
    lv_arc_set_bg_angles(s_lk_arc, 0, 360);
    lv_arc_set_range(s_lk_arc, 0, 1000);
    lv_arc_set_value(s_lk_arc, 0);
    lv_obj_set_style_arc_width(s_lk_arc, ring / 12, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_lk_arc, ring / 12, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_lk_arc, lv_color_hex(0x2A3646), LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_lk_arc, lv_color_hex(C_BLUE), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_lk_arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_lk_arc, 0, LV_PART_KNOB);
    lv_obj_t* ub = lv_button_create(rg);
    plain(ub, 0x1E2A3A);
    lv_obj_set_size(ub, ring - ring / 4, ring - ring / 4);
    lv_obj_center(ub);
    lv_obj_set_style_radius(ub, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ub, lv_color_hex(0x2E3E52), LV_STATE_PRESSED);
    lv_obj_remove_flag(ub, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_ext_click_area(ub, ring / 4); /* the whole ring is the target */
    lv_obj_center(lk_icon(ub, ring * 2 / 5, 0xFFFFFF));
    lv_obj_add_event_cb(ub, lk_btn_cb, LV_EVENT_ALL, nullptr);

    lv_obj_t* tc = box(s_lk_strip, LK_BG);
    lv_obj_set_style_bg_opa(tc, LV_OPA_TRANSP, 0);
    lv_obj_set_size(tc, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(tc, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(tc, 2, 0);
    lv_obj_remove_flag(tc, LV_OBJ_FLAG_CLICKABLE);
    s_lk_stat = label(tc, "Locked", FONT_ROW, 0xFFFFFF);
    s_lk_hint = label(tc, " ", FONT_META, 0xB8C2D0);

    /* PIN keypad card, hidden until the lock control is touched */
    if (lk_has_pin()) {
        int gap = LK_KEY_H / 7;
        s_lk_pad = box(s_lk_box, LK_BG);
        lv_obj_set_style_bg_opa(s_lk_pad, LV_OPA_90, 0);
        lv_obj_set_size(s_lk_pad, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_radius(s_lk_pad, 20, 0);
        lv_obj_set_style_pad_all(s_lk_pad, gap * 2, 0);
        lv_obj_set_style_pad_row(s_lk_pad, gap, 0);
        lv_obj_set_flex_flow(s_lk_pad, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(s_lk_pad, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(s_lk_pad, LV_OBJ_FLAG_CLICKABLE); /* gaps between keys still hit the swallow layer */
        s_lk_dots = label(s_lk_pad, " ", FONT_ROW, 0xFFFFFF);
        lv_obj_t* grid = box(s_lk_pad, LK_BG);
        lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
        lv_obj_set_size(grid, 3 * LK_KEY_W + 2 * gap, 4 * LK_KEY_H + 3 * gap);
        lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_column(grid, gap, 0);
        lv_obj_set_style_pad_row(grid, gap, 0);
        lv_obj_remove_flag(grid, LV_OBJ_FLAG_CLICKABLE);
        static const char* keys[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "X", "0", "<" };
        static const char* lbls[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", LV_SYMBOL_CLOSE, "0", LV_SYMBOL_BACKSPACE };
        for (int i = 0; i < 12; ++i) {
            lv_obj_t* k = make_btn(grid, lbls[i], LK_KEY_W, LK_KEY_H, 0x1E2A3A, 0xFFFFFF, lk_key_cb, (void*)keys[i], FONT_ROW);
            lv_obj_set_style_bg_color(k, lv_color_hex(0x2E3E52), LV_STATE_PRESSED);
            lv_obj_remove_flag(k, LV_OBJ_FLAG_GESTURE_BUBBLE);
        }
        /* centred in the space above the strip */
        lv_obj_align(s_lk_pad, LV_ALIGN_CENTER, 0, -(ring + 20) / 2);
        lv_obj_add_flag(s_lk_pad, LV_OBJ_FLAG_HIDDEN);
    }
    lk_default_hint();
    lk_set_dots();
    lk_refresh();
    s_lk_blink = 0;
    s_lk_clock_tm = lv_timer_create(lk_tick, 1000, nullptr);
    LK_RAISE_EXTRA();
    ESP_LOGI("ui", "screen locked, travel mode%s", lk_has_pin() ? " (PIN or hold to unlock)" : " (hold to unlock)");
}

/* ---- blank: backlight off, first touch or key turns it back on ---- */
static void lk_unblank(void)
{
    if (!s_lk_blank) return;
    s_lk_blank = false;
    lk_backlight(true);
    lv_display_trigger_activity(nullptr);
    ESP_LOGI("ui", "screen on again%s", s_lk_on ? " (still locked)" : "");
}

static void lk_blank_cb(lv_event_t* e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_PRESSED) lk_unblank();
    else if ((c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) && s_lk_blank_box && !s_lk_blank) {
        lv_obj_delete_async(s_lk_blank_box);
        s_lk_blank_box = nullptr;
    }
}

/* key or other non-touch wake */
static void lk_wake_key(void)
{
    lk_unblank();
    if (s_lk_blank_box) { lv_obj_delete_async(s_lk_blank_box); s_lk_blank_box = nullptr; }
}

static void lk_blank(void)
{
    if (s_lk_blank) return;
    sheet_close();
    s_lk_blank = true;
    if (!s_lk_blank_box) {
        s_lk_blank_box = box(lv_layer_top(), 0x000000);
        lv_obj_set_size(s_lk_blank_box, LV_PCT(100), LV_PCT(100));
        lv_obj_set_pos(s_lk_blank_box, 0, 0);
        lv_obj_add_flag(s_lk_blank_box, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(s_lk_blank_box, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_remove_flag(s_lk_blank_box, LV_OBJ_FLAG_SCROLL_CHAIN);
        lv_obj_add_event_cb(s_lk_blank_box, lk_blank_cb, LV_EVENT_ALL, nullptr);
    }
    lk_backlight(false);
    ESP_LOGI("ui", "screen blanked (backlight off)");
}

/* ---- restart / shut down ---- */
static int s_lk_power_what; /* 1 restart, 2 shut down, 3 restart to rotate */
static void lk_power_fire(lv_timer_t* t)
{
    lv_timer_delete(t);
    if (s_lk_power_what != 2) {
        ESP_LOGI("ui", "restarting now");
        esp_restart();
    } else {
        lk_backlight(false);
        board_power_off();
    }
}

static void lk_power_go(int what)
{
    s_lk_power_what = what;
    ESP_LOGI("ui", "%s confirmed", what == 1 ? "restart" : what == 3 ? "rotate" : "shut down");
    sheet_close();
    ble_transport_power_down();
    lv_obj_t* o = box(lv_layer_top(), LK_BG);
    lv_obj_set_size(o, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(o, 0, 0);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(label(o, what == 1 ? "Restarting..." : what == 3 ? "Rotating the screen..." : "Shutting down...", FONT_TITLE, 0xFFFFFF));
    lv_timer_create(lk_power_fire, 900, nullptr); /* time for the BLE disconnect to go out */
}

static void lk_restart_ask(int)
{
    sheet_item_t it[2] = { item(LV_SYMBOL_REFRESH "   Restart now", lk_power_go, 1, C_RED), item("Cancel", nullptr) };
    sheet_open("Restart?", "Closes the Bluetooth link to the radio, then restarts this display. Chats and settings are kept. "
               "Nothing is sent on the mesh.", it, 2);
}

static void lk_shutdown_ask(int)
{
    sheet_item_t it[2] = { item(LV_SYMBOL_POWER "   Shut down now", lk_power_go, 2, C_RED), item("Cancel", nullptr) };
    sheet_open("Shut down?", LK_SHUTDOWN_BODY, it, 2);
}

/* ---- rotate: Settings > Display > Screen orientation, or the lock menu ---- */
static const char* lk_orient_name(int o)
{
    switch (o) {
    case ORIENT_LANDSCAPE: return "Landscape";
    case ORIENT_PORTRAIT: return "Portrait";
    case ORIENT_LANDSCAPE_FLIP: return "Landscape, upside down";
    default: return "Portrait, upside down";
    }
}

static int s_lk_rot_to;
static void lk_rotate_go(int)
{
    orient_save((uint8_t)s_lk_rot_to);
    ESP_LOGI("ui", "orientation %d (%s) saved, restarting the display", s_lk_rot_to, lk_orient_name(s_lk_rot_to));
    lk_power_go(3);
}

static void lk_rotate_ask(int o)
{
    if (o == g_orient) return;
    s_lk_rot_to = o;
    static char t[48];
    snprintf(t, sizeof(t), "Rotate to %s?", lk_orient_name(o));
    sheet_item_t it[2] = { item(LV_SYMBOL_LOOP "   Rotate now", lk_rotate_go, 0, C_BLUE), item("Cancel", nullptr) };
    sheet_open(t, "The screen turns at start-up, so the display restarts (about 10 s). The Bluetooth link to the radio "
               "closes and reconnects; chats and settings are kept. Nothing is sent on the mesh.", it, 2);
}

static void lk_rotate_menu(int)
{
    static char l[4][56];
    sheet_item_t it[5];
    for (int o = 0; o < 4; ++o) {
        snprintf(l[o], sizeof(l[o]), "%s   %s%s", o == g_orient ? LV_SYMBOL_OK : "     ", lk_orient_name(o),
                 o == ORIENT_DEFAULT ? " (default)" : "");
        it[o] = item(l[o], lk_rotate_ask, o, o == g_orient ? C_BLUE : C_INK);
    }
    it[4] = item("Cancel", nullptr);
    sheet_open("Screen orientation", "Turn the screen to suit how the device is held or mounted.", it, 5);
}

static void lk_lock_a(int) { lk_lock(); }
static void lk_blank_a(int) { lk_blank(); }

static void lk_menu(int)
{
    sheet_item_t it[6] = {
        item(LV_SYMBOL_EYE_CLOSE "   Lock screen (travel mode)", lk_lock_a),
        item(LV_SYMBOL_MINUS "   Blank screen (light off)", lk_blank_a),
        item(LV_SYMBOL_LOOP "   Rotate screen...", lk_rotate_menu),
        item(LV_SYMBOL_REFRESH "   Restart...", lk_restart_ask),
        item(LV_SYMBOL_POWER "   Shut down...", lk_shutdown_ask, 0, C_RED),
        item("Cancel", nullptr),
    };
    sheet_open("Screen & power", lk_has_pin() ? "Hold the lock 0.5 s and let go to lock (a quick tap does nothing): the screen stays visible but "
                                                "touches do nothing. Keep holding 1.5 s for this menu. Unlock: hold the lock 3 s or type your PIN."
                                              : "Hold the lock 0.5 s and let go to lock (a quick tap does nothing): the screen stays visible but "
                                                "touches do nothing. Keep holding 1.5 s for this menu. Unlock: hold the lock 3 s (a PIN can be set in Settings).",
               it, 6);
}

/* footer lock button. A quick tap does nothing (pocket / stray touches): hold it 0.5 s and let go to
 * lock (the button turns blue when that point is reached); keep holding 1.5 s for the power menu. */
#define LK_NAV_LOCK_MS 500
#define LK_NAV_MENU_MS 1500
static void lk_nav_cb(lv_event_t* e)
{
    static int64_t s_down_us;
    static bool s_armed, s_menu_done, s_down;
    lv_event_code_t c = lv_event_get_code(e);
    lv_obj_t* b = (lv_obj_t*)lv_event_get_current_target(e);
    if (c == LV_EVENT_PRESSED) {
        s_down_us = esp_timer_get_time();
        s_down = true;
        s_armed = false;
        s_menu_done = false;
    } else if (c == LV_EVENT_PRESSING && s_down) {
        int64_t ms = (esp_timer_get_time() - s_down_us) / 1000;
        if (!s_armed && ms >= LK_NAV_LOCK_MS) {
            s_armed = true;
            lv_obj_set_style_bg_color(b, lv_color_hex(C_BLUE), LV_STATE_PRESSED);
        }
        if (!s_menu_done && ms >= LK_NAV_MENU_MS) {
            s_menu_done = true;
            lv_obj_set_style_bg_color(b, lv_color_hex(C_SURF), LV_STATE_PRESSED);
            lk_menu(0);
        }
    } else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) {
        bool lock = c == LV_EVENT_RELEASED && s_down && s_armed && !s_menu_done &&
                    (esp_timer_get_time() - s_down_us) / 1000 >= LK_NAV_LOCK_MS;
        s_down = false;
        s_armed = false;
        lv_obj_set_style_bg_color(b, lv_color_hex(C_SURF), LV_STATE_PRESSED);
        if (lock) lk_lock();
    }
}

/* Physical keyboard while locked or blank. Returns true when the key was used. */
static bool lk_kbd(char digit, bool back, bool enter)
{
    if (s_lk_blank) { lk_wake_key(); return true; }
    if (!s_lk_on) return false;
    if (back) lk_key('<');
    else if (enter) lk_key('G');
    else if (digit >= '0' && digit <= '9') lk_key(digit);
    return true;
}

/* ---- Settings: lock PIN ---- */
static void lk_pin_save(void)
{
    char a[LK_PIN_MAX + 2], b[LK_PIN_MAX + 2];
    strlcpy(a, gf_val(0), sizeof(a)); /* one spare byte: a 9th digit fails the check */
    strlcpy(b, gf_val(1), sizeof(b));
    bool ok = lk_pin_valid(a) && strcmp(a, b) == 0;
    if (!lk_pin_valid(a)) gf_msg("Use 4 to 8 digits.");
    else if (strcmp(a, b) != 0) gf_msg("The two PINs differ.");
    if (ok) {
        strlcpy(s_lk_pin, a, sizeof(s_lk_pin)); /* valid: at most 8 digits */
        lk_save();
        lv_textarea_set_text(s_gf_ta[0], "");
        lv_textarea_set_text(s_gf_ta[1], "");
        gf_close();
        ESP_LOGI("ui", "lock PIN changed");
        flash("Lock PIN saved");
        mark();
    }
    memset(a, 0, sizeof(a));
    memset(b, 0, sizeof(b));
}

static void lk_pin_form(int)
{
    static const char* labels[2] = { "New PIN", "Repeat" };
    static const char* vals[2] = { "", "" };
    gf_show("Lock screen PIN", "4 to 8 digits, typed twice. Kept on this device only, never shown or logged. "
            "Holding Unlock for 3 s keeps working too.", 2, labels, vals, lk_pin_save);
    for (int i = 0; i < 2; ++i) {
        lv_textarea_set_max_length(s_gf_ta[i], LK_PIN_MAX);
        lv_textarea_set_accepted_chars(s_gf_ta[i], "0123456789");
        lv_textarea_set_password_show_time(s_gf_ta[i], 0);
        lv_textarea_set_password_mode(s_gf_ta[i], true);
        lv_textarea_set_text(s_gf_ta[i], "");
    }
}

static void lk_pin_clear_yes(int)
{
    memset(s_lk_pin, 0, sizeof(s_lk_pin));
    lk_save();
    ESP_LOGI("ui", "lock PIN removed");
    flash("Lock PIN removed");
    mark();
}

static void lk_pin_clear(int)
{
    sheet_item_t it[2] = { item(LV_SYMBOL_TRASH "   Remove PIN", lk_pin_clear_yes, 0, C_RED), item("Cancel", nullptr) };
    sheet_open("Remove the lock PIN?", "The lock screen then unlocks only by holding Unlock for 3 s.", it, 2);
}
