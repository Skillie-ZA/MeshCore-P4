// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * The Settings screen (footer gear). Shared by Tab5-Meshcore, Tab5-MeshCore-Native and
 * JC1060-Meshcore. Every row is the same widget: label left, value or control right.
 * Tabs (fixed strip under the app bar):
 *   Main:         Connection (+ local radio), Radio, Location & GPS, Privacy & sharing, Time, System, About
 *   Find My:      Group, My location, Members, Master, Data & maps
 *   Maps & Wi-Fi: Maps, Wi-Fi
 *   Display:      Screen, Lock
 * UI_HAS_DIM (Tab5): theme, dim timeout and large map labels exist.
 */
#include "esp_app_desc.h"
#include "esp_idf_version.h"
#include "temps.h"

#define ST_ROW_H (UI_BIG ? 76 : 60)
#define ST_MAX   80
enum { ST_GO = 0, ST_ON, ST_OFF, ST_INFO };
typedef struct { act_fn fn; int arg; } st_act_t;
static st_act_t  s_st_acts[ST_MAX];
static int       s_st_n;
static lv_obj_t* s_st_anchor; /* section to scroll to (s_st_focus) */
static bool      s_st_jumped; /* rebuild: do not restore the old scroll over the jump */
/* Settings tabs: Main (radio, GPS, system) plus one per app area. */
enum { STT_MAIN = 0, STT_FIND, STT_MAPS, STT_DISPLAY, STT_N };
static int       s_st_tab;    /* RAM only: Settings opens on Main after a restart */
static bool      s_st_top;    /* tab changed: next build starts at the top */

static void st_cb(lv_event_t* e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i >= 0 && i < s_st_n && s_st_acts[i].fn) s_st_acts[i].fn(s_st_acts[i].arg);
}

static lv_obj_t* st_section(const char* t)
{
    section(t);
    return lv_obj_get_child(s_list, -1);
}

static void st_switch(lv_obj_t* parent, bool on)
{
    int h = ST_ROW_H / 2 - 2, w = h * 9 / 5;
    lv_obj_t* sw = box(parent, on ? C_BLUE : C_LINE);
    lv_obj_set_size(sw, w, h);
    lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, 0);
    lv_obj_remove_flag(sw, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* k = box(sw, 0xFFFFFF);
    lv_obj_set_size(k, h - 6, h - 6);
    lv_obj_set_style_radius(k, LV_RADIUS_CIRCLE, 0);
    lv_obj_align(k, on ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, on ? -3 : 3, 0);
    lv_obj_remove_flag(k, LV_OBJ_FLAG_CLICKABLE);
}

/* label | value | chevron / switch */
static lv_obj_t* st_row(const char* title, const char* value, act_fn fn, int arg = 0, int kind = ST_GO, uint32_t tcol = C_INK)
{
    bool act = fn && s_st_n < ST_MAX;
    lv_obj_t* r = act ? lv_button_create(s_list) : lv_obj_create(s_list);
    plain(r, C_BG);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(r, ST_ROW_H, 0);
    lv_obj_set_style_pad_hor(r, 12, 0);
    lv_obj_set_style_pad_ver(r, 6, 0);
    lv_obj_set_style_pad_column(r, 12, 0);
    lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r, lv_color_hex(C_LINE), 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (act) lv_obj_set_style_bg_color(r, lv_color_hex(C_SURF), LV_STATE_PRESSED);
    else lv_obj_remove_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* t = label(r, title, FONT_ROW, tcol);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_width(t, 10);
    lv_obj_set_flex_grow(t, 1);
    if (value && value[0]) {
        lv_obj_t* v = label(r, value, FONT_META, C_MID);
        lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_width(v, LV_SIZE_CONTENT);
        lv_obj_set_style_max_width(v, LV_PCT(58), 0);
    }
    if (kind == ST_ON || kind == ST_OFF) st_switch(r, kind == ST_ON);
    else if (kind == ST_GO && act) label(r, LV_SYMBOL_RIGHT, FONT_META, C_MID);
    if (act) {
        s_st_acts[s_st_n].fn = fn;
        s_st_acts[s_st_n].arg = arg;
        lv_obj_add_event_cb(r, st_cb, LV_EVENT_CLICKED, (void*)(intptr_t)s_st_n);
        s_st_n++;
    }
    return r;
}

static void st_note(const char* t) { wrap_note(t); }
#ifdef UI_HAS_MBUS
#include "ui_radio_wizard.inc"
#endif

/* ---- actions that were lv_event callbacks ---- */
static void st_device(int) { go(V_DEVICE); }
#ifdef UI_HAS_MBUS
/* The radio link choices: Bluetooth, or a serial companion on Port A or on the M5-Bus. */
static const char* st_if_name(int v)
{
    return v == RADIO_IF_SERIAL ? "Serial  (Port A G54 TX / G53 RX)" :
           v == RADIO_IF_SERIAL_MBUS ? "Serial  (M5-Bus G37 TX / G38 RX)" :
           v == RADIO_IF_LOCAL ? "Local detect  (Wio-SX1262 on M5-Bus)" : "Bluetooth";
}
static void st_radio_if_set(int v)
{
    const int was = ble_transport_radio_if();
    ble_transport_set_radio_if(v);
    if (v == RADIO_IF_LOCAL) {
        const bool now_local = ble_transport_radio_if() == RADIO_IF_LOCAL;
        flash(now_local ? "Local SX1262 found and in use" : "No SX1262 answered - staying on the companion link");
        /* Switching from Bluetooth / Serial to the local radio: ask once about TX (kept on after that). */
        if (now_local && was != RADIO_IF_LOCAL && !native_node_tx_enabled()) lr_tx_prompt();
    } else if (radio_if_is_serial(v)) {
        settings_set_ext5v(true);
        board_ext5v_enable(true);
        flash(v == RADIO_IF_SERIAL_MBUS ? "Serial on the M5-Bus, External 5V on" : "Serial on Port A, External 5V on");
    } else {
        flash("Radio connection: Bluetooth");
    }
    mark();
}
static void st_radio_if(int)
{
    static const int ifs[4] = { RADIO_IF_LOCAL, RADIO_IF_BLE, RADIO_IF_SERIAL, RADIO_IF_SERIAL_MBUS };
    int cur = settings_get_radio_if();
    sheet_item_t it[5];
    for (int i = 0; i < 4; ++i) {
        char l[44];
        snprintf(l, sizeof(l), "%s%s", ifs[i] == cur ? LV_SYMBOL_OK "  " : "     ", st_if_name(ifs[i]));
        it[i] = item(l, st_radio_if_set, ifs[i], ifs[i] == cur ? C_BLUE : C_INK);
    }
    it[4] = item("Cancel", nullptr);
    sheet_open("Radio connection",
               "Local detect looks for a Wio-SX1262 on the M5-Bus SPI pins and runs MeshCore on the Tab5 itself "
               "(falls back to Bluetooth when none answers). Bluetooth uses a nearby MeshCore companion. Serial talks to a companion at 115200 baud on Port A "
               "(HY2.0-4P Grove: white G54 is Tab5 TX, yellow G53 is Tab5 RX) or on the M5-Bus (pin 14 G37 is Tab5 TX, "
               "pin 13 G38 is Tab5 RX). External 5V on both connectors is turned on automatically.",
               it, 5);
}
/* Connect screen row tap. Any row works, the ticked one too: a serial choice (re)connects and goes
 * straight to the main screen; Bluetooth stays here to scan / pair. */
static void st_conn_pick(int v)
{
    st_radio_if_set(v);
    if (radio_if_is_wired(ble_transport_radio_if()) && s_view == V_DEVICE) go(s_tab);
}
/* Connect screen (and Settings): pick the link right there. Active one has a tick. */
static void st_conn_choices(bool on)
{
    static const int ifs[4] = { RADIO_IF_LOCAL, RADIO_IF_BLE, RADIO_IF_SERIAL, RADIO_IF_SERIAL_MBUS };
    int cur = ble_transport_radio_if();
    st_section("CONNECTION TYPE");
    for (int i = 0; i < 4; ++i) {
        char t[64];
        bool act = ifs[i] == cur;
        snprintf(t, sizeof(t), "%s%s", act ? LV_SYMBOL_OK "  " : "", st_if_name(ifs[i]));
        st_row(t, act ? (on ? "Connected" : "Active  -  tap to connect") : "Use",
               st_conn_pick, ifs[i], ST_GO, act ? C_BLUE : C_INK);
    }
}
static void st_ext5v(int)
{
    bool on = !settings_get_ext5v();
    settings_set_ext5v(on);
    board_ext5v_enable(on);
    flash(on ? "External 5V on" : "External 5V off");
    mark();
}
#endif
static void st_gps_set(int on) { ble_transport_set_gps(on != 0); flash(on ? "GPS on requested" : "GPS off requested"); mark(); }
static void st_gps_ask(int on)
{
    sheet_item_t it[2] = { item(on ? LV_SYMBOL_GPS "   Turn GPS on" : LV_SYMBOL_GPS "   Turn GPS off", st_gps_set, on, C_BLUE),
                           item("Cancel", nullptr) };
    sheet_open(on ? "Turn the radio's GPS on?" : "Turn the radio's GPS off?",
               "Changes the radio's own gps setting over Bluetooth. Nothing is sent on the mesh.", it, 2);
}
static void st_gps_map(int)
{
    if (s_gps_lat || s_gps_lon) { map_focus(s_gps_lat / 1e6, s_gps_lon / 1e6); go(V_MAP); }
}
static void st_wifi(int a) { wf_act(a); }
#ifdef UI_HAS_DIM
static void st_theme(int) { theme_cb(nullptr); }
static void st_mapbig(int) { mapbig_cb(nullptr); }
static void st_dim_set(int s)
{
    s_dim_s = (uint16_t)s;
    dim_save();
    lv_display_trigger_activity(nullptr);
    mark();
}
static void st_dim_menu(int)
{
    static const struct { uint16_t s; const char* t; } o[] = {
        { 15, "15 seconds" }, { 30, "30 seconds" }, { 60, "1 minute" }, { 120, "2 minutes" }, { 300, "5 minutes" }, { 0, "Never" },
    };
    sheet_item_t it[7];
    for (int i = 0; i < 6; ++i) {
        char l[40];
        snprintf(l, sizeof(l), "%s%s", s_dim_s == o[i].s ? LV_SYMBOL_OK "   " : "      ", o[i].t);
        it[i] = item(l, st_dim_set, o[i].s, s_dim_s == o[i].s ? C_BLUE : C_INK);
    }
    it[6] = item("Cancel", nullptr);
    sheet_open("Dim the screen after", "No touch or typing for this long dims the light to 10%. Touch or a key lights it again. A new message leaves the screen dim.", it, 7);
}
#endif

static const char* st_dim_name(int s)
{
    switch (s) {
    case 0: return "Never";
    case 15: return "15 s";
    case 30: return "30 s";
    case 60: return "1 min";
    case 120: return "2 min";
    case 300: return "5 min";
    default: return "custom";
    }
}


static lv_obj_t*  s_st_die_lbl;
#ifdef UI_HAS_BMI270
static lv_obj_t*  s_st_imu_lbl;
#endif
#ifdef UI_HAS_MBUS
static lv_obj_t*  s_st_gps_lbl;
#endif
static lv_timer_t* s_st_temp_tm;

static lv_obj_t* st_row_value(lv_obj_t* row)
{
    return row ? lv_obj_get_child(row, 1) : nullptr;
}

static void st_temps_paint(void)
{
    char b[16];
    if (s_st_die_lbl) {
        temps_fmt_die(b, sizeof(b));
        lv_label_set_text(s_st_die_lbl, b);
    }
#ifdef UI_HAS_BMI270
    if (s_st_imu_lbl) {
        temps_fmt_imu(b, sizeof(b));
        lv_label_set_text(s_st_imu_lbl, b);
    }
#endif
}

static void st_temps_cb(lv_timer_t*)
{
    if (s_view != V_SETTINGS) return;
    temps_poll();
    st_temps_paint();
}

static void st_temps_arm(void)
{
    if (!s_st_temp_tm) s_st_temp_tm = lv_timer_create(st_temps_cb, 3000, nullptr);
}

/* ---------- tabs: a fixed strip under the app bar (built once; a tap repaints two buttons and rebuilds the list) ---------- */
static const char* const s_st_tab_name[STT_N] = { "Main", "Find My", "Maps & Wi-Fi", "Display" };
static lv_obj_t* s_st_tabbar;
static lv_obj_t* s_st_tabbtn[STT_N];

static void st_tabs_paint(void)
{
    for (int i = 0; i < STT_N; ++i) {
        lv_obj_t* b = s_st_tabbtn[i];
        if (!b) continue;
        bool on = i == s_st_tab;
        lv_color_t bg = lv_color_hex(on ? C_BLUE : C_SURF), fg = lv_color_hex(on ? 0xFFFFFF : C_INK);
        if (!lv_color_eq(lv_obj_get_style_bg_color(b, LV_PART_MAIN), bg)) lv_obj_set_style_bg_color(b, bg, 0);
        lv_obj_t* l = lv_obj_get_child(b, 0);
        if (l && !lv_color_eq(lv_obj_get_style_text_color(l, LV_PART_MAIN), fg)) lv_obj_set_style_text_color(l, fg, 0);
    }
}
static void st_tab_set(int t)
{
    if (t < 0 || t >= STT_N) return;
    if (t != s_st_tab) s_st_top = true;
    s_st_tab = t;
    st_tabs_paint();
}
static void st_tab_cb(lv_event_t* e)
{
    int t = (int)(intptr_t)lv_event_get_user_data(e);
    if (t == s_st_tab) return;
    st_tab_set(t);
    mark();
}
static void st_tabs_build(lv_obj_t* scr)
{
    s_st_tabbar = box(scr, C_BG);
    lv_obj_set_size(s_st_tabbar, LV_PCT(100), UI_BIG ? 68 : 54);
    lv_obj_set_style_pad_hor(s_st_tabbar, 16, 0);
    lv_obj_set_style_pad_ver(s_st_tabbar, 6, 0);
    lv_obj_set_style_pad_column(s_st_tabbar, 8, 0);
    lv_obj_set_flex_flow(s_st_tabbar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_st_tabbar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_border_side(s_st_tabbar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(s_st_tabbar, 1, 0);
    lv_obj_set_style_border_color(s_st_tabbar, lv_color_hex(C_LINE), 0);
    lv_obj_remove_flag(s_st_tabbar, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < STT_N; ++i) {
        lv_obj_t* b = lv_button_create(s_st_tabbar);
        plain(b, C_SURF);
        lv_obj_set_height(b, LV_PCT(100));
        lv_obj_set_width(b, 10);
        lv_obj_set_flex_grow(b, 1);
        lv_obj_set_style_radius(b, 12, 0);
        lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t* l = label(b, s_st_tab_name[i], FONT_ROW, C_INK);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, st_tab_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
        s_st_tabbtn[i] = b;
    }
    st_tabs_paint();
    lv_obj_add_flag(s_st_tabbar, LV_OBJ_FLAG_HIDDEN);
}
/* Only flips the flag when it changes (no invalidate on every chrome pass). */
static void st_tabs_show(bool on)
{
    if (!s_st_tabbar) return;
    bool hid = lv_obj_has_flag(s_st_tabbar, LV_OBJ_FLAG_HIDDEN);
    if (on && hid) lv_obj_remove_flag(s_st_tabbar, LV_OBJ_FLAG_HIDDEN);
    else if (!on && !hid) lv_obj_add_flag(s_st_tabbar, LV_OBJ_FLAG_HIDDEN);
}

#ifdef UI_HAS_MBUS
/* GPS source (Auto / Local M5 GPS / Companion radio): also on the GPS screen. */
static void st_gps_src_set(int src) { m5_gps_set_source(src); flash(m5_gps_source_name(src)); mark(); }
static void st_gps_src(int)
{
    static const int o[3] = { M5_GPS_SRC_AUTO, M5_GPS_SRC_LOCAL, M5_GPS_SRC_COMPANION };
    int cur = m5_gps_source();
    sheet_item_t it[4];
    for (int i = 0; i < 3; ++i) {
        char l[48];
        snprintf(l, sizeof(l), "%s%s", o[i] == cur ? LV_SYMBOL_OK "   " : "      ", m5_gps_source_name(o[i]));
        it[i] = item(l, st_gps_src_set, o[i], o[i] == cur ? C_BLUE : C_INK);
    }
    it[3] = item("Cancel", nullptr);
    sheet_open("GPS source", "Auto uses the Tab5's M5 GPS module while it has a fix, otherwise the radio's GPS. "
               "Local uses only the M5 GPS module (Port C). Companion uses only the radio's GPS.", it, 4);
}
#endif
static void st_fm_share(int) { fm_share_cb(nullptr); }

/* ---- Main: connection, radio, location, privacy, time, system, about ---- */
static void st_tab_main(const app_snapshot_t* s)
{
    const self_info_t* me = &s->self;
    bool on = online(s);
    char v[128], v2[96];

    st_section("CONNECTION");
#ifdef UI_HAS_MBUS
    st_row("Radio connection",
           st_if_name(settings_get_radio_if()),
           st_radio_if);
#endif
    if (on) snprintf(v, sizeof(v), "Connected  -  %s", me->name[0] ? me->name : "radio");
    else snprintf(v, sizeof(v), "%s", s->detail[0] ? s->detail : "Not connected");
#ifdef UI_HAS_MBUS
    {
        bool ser = radio_if_is_wired(ble_transport_radio_if());
        st_row(ser ? "Radio link" : LV_SYMBOL_BLUETOOTH "  Radio link", v, ser ? nullptr : st_device, 0, ser ? ST_INFO : ST_GO);
    }
    {
        bool five = settings_get_ext5v();
        st_row("External 5V (Port A / M5-Bus)", five ? "On" : "Off", st_ext5v, 0, five ? ST_ON : ST_OFF);
    }
    lr_rows();
#else
    st_row(LV_SYMBOL_BLUETOOTH "  Radio link", v, st_device);
#endif

    st_section("RADIO");
    if (!on) st_row("Not connected", "Connect a radio to change its settings", nullptr, 0, ST_INFO, C_MID);
    else {
        st_row("Name", me->name, my_name_form);
        snprintf(v, sizeof(v), "%.3f MHz  BW %.1f  SF%u  CR%u  -  %u dBm", me->freq_mhz, me->bw_khz, me->sf, me->cr, me->tx);
        st_row("Radio parameters", v, my_radio_form);
        int p = batt_pct(me->batt_mv);
        if (p >= 0) snprintf(v, sizeof(v), "%d%%  (%u mV)", p, me->batt_mv);
        else snprintf(v, sizeof(v), "-");
        st_row("Battery", v, nullptr, 0, ST_INFO);
    }

    st_section("LOCATION & GPS");
    int32_t la = me->tel_gps ? me->tel_lat_e6 : me->lat_e6, lo = me->tel_gps ? me->tel_lon_e6 : me->lon_e6;
    s_gps_lat = la;
    s_gps_lon = lo;
    if (la || lo) snprintf(v, sizeof(v), "%.5f, %.5f%s", la / 1e6, lo / 1e6, me->tel_gps ? "  (GPS)" : "");
    else snprintf(v, sizeof(v), "Not set");
    if (on) st_row("My position", v, my_pos_menu);
    else st_row("My position", v, nullptr, 0, ST_INFO);
#ifdef UI_HAS_MBUS
    st_row("GPS source", m5_gps_source_name(m5_gps_source()), st_gps_src);
    {
        char g[64];
        m5_gps_status_line(g, sizeof(g));
        s_st_gps_lbl = st_row_value(st_row("Tab5 GPS module", g, nullptr, 0, ST_INFO));
    }
#endif
    if (on && (me->gps == 1 || me->gps == 2)) st_row("Radio GPS", me->gps == 2 ? "On" : "Off", st_gps_ask, me->gps == 2 ? 0 : 1, me->gps == 2 ? ST_ON : ST_OFF);
    else st_row("Radio GPS", me->gps == 0 ? "Not fitted" : on ? "Checking..." : "-", nullptr, 0, ST_INFO);
    if (on) st_row("GPS screen", "Position, heading, send an advert", gps_open);
    if (la || lo) st_row("Show my position on the map", nullptr, st_gps_map);

    st_section("PRIVACY & SHARING");
    if (on && me->other_have) {
        snprintf(v, sizeof(v), "Telemetry %s  -  Location %s", perm_mode_name(me->tel_base), perm_mode_name(me->tel_loc));
        snprintf(v2, sizeof(v2), "Environment %s  -  Advert position %s", perm_mode_name(me->tel_env), me->adv_loc ? "shared" : "none");
    } else { snprintf(v, sizeof(v), on ? "Not read from the radio yet" : "-"); v2[0] = 0; }
    if (on) st_row("Telemetry & location", v, perm_sharing_menu);
    else st_row("Telemetry & location", v, nullptr, 0, ST_INFO);
    if (v2[0]) st_row("Also", v2, nullptr, 0, ST_INFO);
    st_note("Per person: the dots on a contact's row > Permissions. Find My members: Find My tab.");

    st_section("TIME");
    char ts[24] = "--:--";
    time_t now = time(nullptr);
    if (now > 1700000000) { struct tm lt; localtime_r(&now, &lt); strftime(ts, sizeof(ts), "%H:%M  %d %b %Y", &lt); }
    wifi_status_t ws;
    wifi_mgr_status(&ws);
    const char* src = me->time_src == 2 ? "GPS via radio" : me->time_src == 1 ? "radio clock" : ws.time_synced ? "internet" : "not set";
    snprintf(v, sizeof(v), "%s  (%s)", ts, src);
    st_row("Time", v, nullptr, 0, ST_INFO);
    st_row("Time zone", "UK (GMT / BST)", nullptr, 0, ST_INFO);
    if (me->time_sync > 1700000000) {
        time_t t = me->time_sync; struct tm lt; localtime_r(&t, &lt);
        strftime(v, sizeof(v), "%H:%M:%S", &lt);
        st_row("Last set from the radio", v, nullptr, 0, ST_INFO);
    }

    st_section("SYSTEM");
    st_row("Restart", nullptr, lk_restart_ask);
    st_row("Shut down", nullptr, lk_shutdown_ask, 0, ST_GO, C_RED);

    st_section("ABOUT");
    const esp_app_desc_t* d = esp_app_get_description();
    snprintf(v, sizeof(v), "%.24s  %.16s %.8s", d->version, d->date, d->time);
    st_row(UI_BOARD_NAME, v, nullptr, 0, ST_INFO);
    if (on) { snprintf(v, sizeof(v), "%.32s  %.20s", me->model[0] ? me->model : "MeshCore", me->ver); st_row("Radio", v, nullptr, 0, ST_INFO); }
    snprintf(v, sizeof(v), "ESP-IDF %s  -  LVGL %d.%d.%d", esp_get_idf_version(), LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);
    st_row("Software", v, nullptr, 0, ST_INFO);
    {
        char t[16];
        temps_poll();
        temps_fmt_die(t, sizeof(t));
        s_st_die_lbl = st_row_value(st_row("CPU temperature", t, nullptr, 0, ST_INFO));
#ifdef UI_HAS_BMI270
        temps_fmt_imu(t, sizeof(t));
        s_st_imu_lbl = st_row_value(st_row("IMU temperature", t, nullptr, 0, ST_INFO));
#endif
        st_temps_arm();
    }

    st_section("CREDITS & LICENCE");
    st_row("MeshCore", "MIT", nullptr, 0, ST_INFO);
    st_row("Tab5-Meshtastic (Adam Wien)", "GPL-3.0", nullptr, 0, ST_INFO);
    st_row("LVGL", "MIT", nullptr, 0, ST_INFO);
    st_row("RadioLib (Jan Gromes)", "MIT", nullptr, 0, ST_INFO);
    st_row("Twemoji (Twitter / X)", "CC BY 4.0", nullptr, 0, ST_INFO);
    st_row("\xC2\xA9 OpenStreetMap contributors", "ODbL", nullptr, 0, ST_INFO);
    st_row("M5Stack Tab5 support", "MIT", nullptr, 0, ST_INFO);
    st_row("ESP-IDF (Espressif)", "Apache-2.0", nullptr, 0, ST_INFO);
    st_note("MeshCore-P4 is free software: GPL-3.0-only, with source at " CONFIG_MCP4_REPO_URL ". No warranty. "
            "Full notices: THIRD_PARTY_NOTICES.md in the repository.");
}

/* ---- Find My: group, my sharing, members, Master, data ---- */
static void st_tab_findmy(const app_snapshot_t* s)
{
    char v[128];
    st_section("GROUP");
    if (s_fm_ch_idx > 0) snprintf(v, sizeof(v), "%.24s  (slot %d)", s_fm_ch, s_fm_ch_idx);
    else snprintf(v, sizeof(v), "None  -  pick or create");
    st_row("Group", v, fm_s_group, 0, ST_GO, s_fm_ch_idx > 0 ? C_INK : C_RED);
    if (s_fm_ch_idx > 0) {
        if (fm_joined()) st_row("Leave find-my / stop sharing", "Joined", fm_leave_prompt, 0, ST_GO, C_RED);
        else st_row("Join find-my & share", "Not joined", fm_s_join, 0, ST_GO, C_BLUE);
        st_row("Invite (QR code)", "DM invites: a contact's dots > Invite to Find My", fm_show_qr);
    }
    int ex = fm_named_slot();
    if (ex > 0 && ex != s_fm_ch_idx) { snprintf(v, sizeof(v), "slot %d", ex); st_row("Use existing find-my", v, fm_use_existing); }
    else if (ex <= 0 && s_fm_ready && !s_fm_pend && s_fm_online) st_row("Create private channel find-my", nullptr, fm_create);
    st_row("Rescan radio channels", nullptr, fm_rescan);

    st_section("MY LOCATION");
    if (s_fm_ch_idx > 0) st_row("Share my location", s_fm_share ? "Sharing" : "Off", st_fm_share, 0, s_fm_share ? ST_ON : ST_OFF);
    st_row("Check member permissions", "Telemetry + Location for every member", fm_allow_members);
    st_row("Why no answer? (permissions)", nullptr, fm_help);

    st_section("MEMBERS");
    int mem = 0;
    for (int i = 0; i < FM_MAX; ++i) if (s_fm && s_fm[i].used) mem++;
    snprintf(v, sizeof(v), "%d", mem);
    st_row("Members", v, fm_s_members);
    if (s_fm_ivl) snprintf(v, sizeof(v), "Every %u min", (unsigned)s_fm_ivl);
    else snprintf(v, sizeof(v), "Off");
    st_row("Auto-request positions", v, fm_s_auto);

    st_section("MASTER");
    st_row("Relay positions (Master)", s_fm_relay ? "On" : "Off", fm_relay_toggle, 0, s_fm_relay ? ST_ON : ST_OFF);
    snprintf(v, sizeof(v), "%.40s%s", s_fm_wt, strlen(s_fm_wt) > 40 ? "..." : "");
    st_row("Welcome notice text", v, fm_wt_edit);

    st_section("DATA & MAPS");
    { int nt = 0, np = fm_trk_points(&nt); snprintf(v, sizeof(v), "%d trail%s, %d pts", nt, nt == 1 ? "" : "s", np); }
    st_row("Export trails (GPX)", v, fm_gpx_export);
    st_row("Update maps for the Find My view", nullptr, wifi_update_maps_fm);
}

/* ---- Maps & Wi-Fi (Wi-Fi is only for map downloads and the clock) ---- */
static void st_tab_maps(const app_snapshot_t*)
{
    char v[128];
    st_section("MAPS");
    tile_prog_t tp;
    tile_net_progress(&tp);
    if (tp.running) snprintf(v, sizeof(v), "%s%lu of %lu checked, %lu new", tp.waiting_wifi ? "Waiting for Wi-Fi  -  " : "",
                             (unsigned long)tp.checked, (unsigned long)tp.total, (unsigned long)tp.fetched);
    else if (tp.finished) snprintf(v, sizeof(v), "Last: %lu new, %lu failed%s", (unsigned long)tp.fetched, (unsigned long)tp.failed,
                                   tp.cancelled ? " (stopped)" : "");
    else v[0] = 0;
    if (tp.running) st_row("Stop map download", v, st_wifi, 9, ST_GO, C_RED);
    else if (!tile_net_area_ok()) st_row("Update maps (area download)", tile_net_prov_is_osm() ? "Off for OpenStreetMap" : "Off for this source", nullptr, 0, ST_INFO);
    else st_row("Update maps (Map tab area)", v, st_wifi, 7);
    st_row("Map source (Map, Find My)", tile_net_prov_info(tile_net_prov())->name, st_wifi, 8);
    {
        char cu[160], hv[64];
        tile_net_get_custom_url(cu, sizeof(cu));
        const char* ph = strstr(cu, "://");
        snprintf(hv, sizeof(hv), "%.40s", cu[0] ? (ph ? ph + 3 : cu) : "Not set");
        st_row("Custom tile server URL", hv, st_wifi, 10);
    }
    bool od = tile_net_ondemand();
    st_row("Load missing tiles while panning", od ? "On" : tile_net_ondemand_forced() ? "On for this map source" : "Off", st_wifi, 6, od ? ST_ON : ST_OFF);
#ifdef UI_HAS_DIM
    st_row("Large map labels", s_map_big ? "On" : "Off", st_mapbig, 0, s_map_big ? ST_ON : ST_OFF);
#endif
    {
        char root[48];
        tile_net_root(root, sizeof(root));
        snprintf(v, sizeof(v), "SD card (%s)", root + 7 /* skip "/sdcard" */);
        st_row("Storage", map_sd_mounted() ? v : "No SD card", nullptr, 0, ST_INFO);
    }
    if (!tile_net_area_ok())
        st_note("OpenStreetMap's tile policy does not allow bulk or area downloads. Tiles you look at are saved on the SD card, "
                "kept for at least 7 days and shown offline. Area downloads are only for your own Custom URL tile server.");

    st_section("WI-FI");
    wifi_status_t ws;
    wifi_mgr_status(&ws);
    bool wconn = ws.state == WS_CONNECTED;
    if (wconn) snprintf(v, sizeof(v), "%.32s  -  %d dBm", ws.ssid, ws.rssi);
    else if (ws.state == WS_CONNECTING) snprintf(v, sizeof(v), "Connecting to %.32s", ws.ssid);
    else if (ws.err[0]) snprintf(v, sizeof(v), "%s  -  %.48s", wf_state_name(ws.state), ws.err);
    else snprintf(v, sizeof(v), "%s", ws.saved_ssid[0] ? wf_state_name(ws.state) : "No network saved");
    st_row("Network (scan & connect)", v, st_wifi, 1);
    if (wconn || ws.state == WS_CONNECTING) st_row("Disconnect", wconn ? ws.ip : nullptr, st_wifi, 2);
    else if (ws.saved_ssid[0]) { snprintf(v, sizeof(v), "%.32s", ws.saved_ssid); st_row("Connect to saved network", v, st_wifi, 3); }
    if (ws.saved_ssid[0]) {
        st_row("Reconnect at boot", ws.autoconn ? "On" : "Off", st_wifi, 5, ws.autoconn ? ST_ON : ST_OFF);
        st_row("Forget network", ws.saved_ssid, st_wifi, 4, ST_GO, C_RED);
    }
    st_note("Wi-Fi is used only for map downloads and the clock. Nothing from the mesh goes over it.");
}

/* ---- Display & lock ---- */
static void st_tab_display(const app_snapshot_t*)
{
    st_section("SCREEN");
#ifdef UI_HAS_DIM
    bool dark = theme_is_dark();
    st_row("Dark theme", dark ? "On" : "Off", st_theme, 0, dark ? ST_ON : ST_OFF);
    st_row("Dim the screen after", st_dim_name(s_dim_s), st_dim_menu);
#endif
    st_row("Screen orientation", lk_orient_name(g_orient), lk_rotate_menu);
    st_row("Blank screen now", "Light off until touched", lk_blank_a);

    st_section("LOCK");
    st_row("Lock screen now", "Travel mode: screen stays visible, touches do nothing", lk_lock_a);
    st_row("Lock PIN", lk_has_pin() ? "Set" : "Not set (hold to unlock only)", lk_pin_form);
    if (lk_has_pin()) st_row("Remove lock PIN", nullptr, lk_pin_clear, 0, ST_GO, C_RED);
}

static void view_settings(const app_snapshot_t* s)
{
    s_st_n = 0;
    s_st_anchor = nullptr;
    s_st_die_lbl = nullptr;
#ifdef UI_HAS_BMI270
    s_st_imu_lbl = nullptr;
#endif
#ifdef UI_HAS_MBUS
    s_st_gps_lbl = nullptr;
#endif
    (void)st_dim_name;
    if (s_st_focus == 1) st_tab_set(STT_FIND); /* Find My's gear opens its own tab */
    s_st_focus = 0;
    switch (s_st_tab) {
    case STT_FIND: st_tab_findmy(s); break;
    case STT_MAPS: st_tab_maps(s); break;
    case STT_DISPLAY: st_tab_display(s); break;
    default: st_tab_main(s); break;
    }
    if (s_st_top) { /* a new tab starts at its top */
        s_st_top = false;
        s_st_jumped = true;
        lv_obj_scroll_to_y(s_list, 0, LV_ANIM_OFF);
    }
}
