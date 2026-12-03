// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * ui_wifi.inc - Wi-Fi settings (scan, connect, forget, reconnect at boot) and
 * the "Update maps" download (Map tab button, Find My gear, Settings). Shared
 * by Tab5-Meshcore and JC1060-Meshcore; included once from ui_shell.cpp after
 * ui_findmy.inc. No schedule: map downloads only start from a button.
 * WIFI_SETTINGS_VIEW is the page with the Wi-Fi section (Tab5: V_SETTINGS,
 * JC1060: V_DEVICE).
 */
#include "wifi_mgr.h"
#include "tile_net.h"

#define WF_PILL (UI_BIG ? 330 : 270)
#ifndef C_ON_ACCENT
#define C_ON_ACCENT 0xFFFFFFu
#endif

static char       s_wf_ssid[33];  /* network picked in the scan list */
static lv_timer_t* s_wf_scan_tm;
static int        s_wf_scan_ticks;
static lv_obj_t*  s_dl_bar;
static lv_obj_t*  s_dl_lbl;
static int64_t    s_dl_done_at;

static void wifi_update_maps(int src);

/* ---------- password / network forms ---------- */
static void wf_clear_form(void)
{
    for (int i = 0; i < GF_MAX; ++i) {
        lv_textarea_set_text(s_gf_ta[i], "");
        lv_textarea_set_password_mode(s_gf_ta[i], false);
    }
}

static void wf_pw_save(void)
{
    char pw[65];
    snprintf(pw, sizeof(pw), "%s", gf_val(0));
    size_t n = strlen(pw);
    if (n > 0 && n < 8) { gf_msg("A Wi-Fi password has at least 8 characters."); memset(pw, 0, sizeof(pw)); return; }
    wifi_mgr_connect(s_wf_ssid, pw, true);
    memset(pw, 0, sizeof(pw));
    wf_clear_form();
    gf_close();
    flash("Connecting to Wi-Fi...");
    mark();
}

static void wf_password_form(void)
{
    static const char* labels[1] = { "Password" };
    static const char* vals[1] = { "" };
    char title[64];
    snprintf(title, sizeof(title), "Wi-Fi: %.40s", s_wf_ssid);
    gf_show(title, "Kept on this device only (not shown, not logged). Reconnects at boot.", 1, labels, vals, wf_pw_save);
    lv_textarea_set_max_length(s_gf_ta[0], 63);
    lv_textarea_set_password_show_time(s_gf_ta[0], 0);
    lv_textarea_set_password_mode(s_gf_ta[0], true);
    lv_textarea_set_text(s_gf_ta[0], "");
}

static void wf_other_save(void)
{
    char ss[33], pw[65];
    snprintf(ss, sizeof(ss), "%s", gf_val(0));
    snprintf(pw, sizeof(pw), "%s", gf_val(1));
    if (!ss[0]) { gf_msg("Type the network name."); memset(pw, 0, sizeof(pw)); return; }
    size_t n = strlen(pw);
    if (n > 0 && n < 8) { gf_msg("A Wi-Fi password has at least 8 characters (or none for an open network)."); memset(pw, 0, sizeof(pw)); return; }
    snprintf(s_wf_ssid, sizeof(s_wf_ssid), "%s", ss);
    wifi_mgr_connect(ss, pw, true);
    memset(pw, 0, sizeof(pw));
    wf_clear_form();
    gf_close();
    flash("Connecting to Wi-Fi...");
    mark();
}

static void wf_other_form(int)
{
    static const char* labels[2] = { "Network name", "Password" };
    static const char* vals[2] = { "", "" };
    gf_show("Other Wi-Fi network", "For a hidden network. Leave the password empty for an open one.", 2, labels, vals, wf_other_save);
    lv_textarea_set_max_length(s_gf_ta[0], 32);
    lv_textarea_set_max_length(s_gf_ta[1], 63);
    lv_textarea_set_password_show_time(s_gf_ta[1], 0);
    lv_textarea_set_password_mode(s_gf_ta[1], true);
}

static void wf_open_yes(int) { wifi_mgr_connect(s_wf_ssid, "", true); flash("Connecting to Wi-Fi..."); mark(); }
static void wf_saved_yes(int) { wifi_mgr_connect_saved(); flash("Connecting to Wi-Fi..."); mark(); }
static void wf_new_pw(int) { wf_password_form(); }

static wifi_ap_t s_wf_aps[12];
static int       s_wf_n_aps;

static void wf_pick(int i)
{
    if (i < 0 || i >= s_wf_n_aps) return;
    snprintf(s_wf_ssid, sizeof(s_wf_ssid), "%s", s_wf_aps[i].ssid);
    wifi_status_t st;
    wifi_mgr_status(&st);
    if (st.saved_ssid[0] && strcmp(st.saved_ssid, s_wf_ssid) == 0) {
        sheet_item_t it[3] = { item(LV_SYMBOL_OK "   Connect (saved password)", wf_saved_yes, 0, C_BLUE),
                               item(LV_SYMBOL_EDIT "   Type a new password", wf_new_pw), item("Cancel", nullptr) };
        sheet_open(s_wf_ssid, "This network is saved on this device.", it, 3);
        return;
    }
    if (!s_wf_aps[i].secure) {
        sheet_item_t it[2] = { item(LV_SYMBOL_WIFI "   Connect", wf_open_yes, 0, C_BLUE), item("Cancel", nullptr) };
        sheet_open(s_wf_ssid, "Open network (no password). Traffic is not encrypted.", it, 2);
        return;
    }
    wf_password_form();
}

static void wf_show_list(void)
{
    s_wf_n_aps = wifi_mgr_scan_results(s_wf_aps, 12);
    if (s_wf_n_aps < 0) s_wf_n_aps = 0;
    sheet_item_t it[14];
    int n = 0;
    for (int i = 0; i < s_wf_n_aps && n < 12; ++i) {
        char l[40];
        snprintf(l, sizeof(l), "%s%.22s  %d dBm", s_wf_aps[i].secure ? LV_SYMBOL_WIFI " " : "  ", s_wf_aps[i].ssid, s_wf_aps[i].rssi);
        it[n++] = item(l, wf_pick, i);
    }
    it[n++] = item(LV_SYMBOL_EDIT "   Other network (type the name)...", wf_other_form, 0, C_BLUE);
    it[n++] = item("Close", nullptr);
    wifi_status_t st;
    wifi_mgr_status(&st);
    char body[96];
    if (st.state == WS_ERROR && st.err[0]) snprintf(body, sizeof(body), "%s", st.err);
    else snprintf(body, sizeof(body), s_wf_n_aps ? "Tap a network. Strongest first." : "No networks found.");
    sheet_open("Wi-Fi networks", body, it, n);
}

static void wf_scan_tick(lv_timer_t* t)
{
    if (!wifi_mgr_scan_busy() || ++s_wf_scan_ticks > 120) {
        lv_timer_delete(t);
        s_wf_scan_tm = nullptr;
        wf_show_list();
        mark();
    }
}

static void wf_scan(void)
{
    wifi_mgr_scan();
    flash("Looking for Wi-Fi networks...");
    s_wf_scan_ticks = 0;
    if (!s_wf_scan_tm) s_wf_scan_tm = lv_timer_create(wf_scan_tick, 400, nullptr);
    mark();
}

static void wf_forget_yes(int) { wifi_mgr_forget(); flash("Wi-Fi network forgotten"); mark(); }

static void tl_url_save(void)
{
    char u[160];
    snprintf(u, sizeof(u), "%s", gf_val(0));
    if (!tile_net_set_url(u)) { gf_msg("Needs http(s)://, {z}, {x} and {y}. Example: " TILE_NET_DEFAULT_URL); return; }
    gf_close();
    flash("Map source: Custom URL");
    mark();
}
static void tl_url_edit(int)
{
    static const char* labels[1] = { "URL" };
    static char cur[160];
    tile_net_get_custom_url(cur, sizeof(cur));
    if (!cur[0]) snprintf(cur, sizeof(cur), "https://");
    const char* vals[1] = { cur };
    gf_show("Custom map URL", "256 px tiles, PNG or JPEG. {z} {x} {y}, optional {s}. Example: https://tile.example.org/{z}/{x}/{y}.png "
            "Check that server's usage policy; add your key in the URL if it needs one.", 1, labels, vals, tl_url_save);
    lv_textarea_set_max_length(s_gf_ta[0], 150);
    lv_textarea_set_text(s_gf_ta[0], cur);
}
static void tl_source_menu(void);
static void tl_pick(int i)
{
    if (!tile_net_set_prov(i)) { tl_url_edit(0); return; } /* custom with no URL yet: ask for it */
    char m[64];
    snprintf(m, sizeof(m), "Map source: %s", tile_net_prov_info(i)->name);
    flash(m);
    mark();
}
static void tl_url_default(int) { tl_pick(0); }
/* One shared map source for the Map tab and Find My (layers button in their footers, Settings > Maps). */
static void tl_source_menu(void)
{
    int cur = tile_net_prov(), n = tile_net_prov_count();
    const tile_prov_t* pi = tile_net_prov_info(cur);
    char root[48];
    tile_net_root(root, sizeof(root));
    static char body[300];
    snprintf(body, sizeof(body), "%s\nTiles: %s (SD card first, then Wi-Fi). Shared by Map and Find My.",
             pi->note, root + 7 /* skip "/sdcard" */);
    sheet_item_t it[12];
    int k = 0;
    for (int i = 0; i < n && k < 10; ++i) {
        char l[44];
        const tile_prov_t* p = tile_net_prov_info(i);
        snprintf(l, sizeof(l), "%s%s", i == cur ? LV_SYMBOL_OK "  " : "      ", p->name);
        it[k++] = item(l, tl_pick, i, i == cur ? C_BLUE : C_INK);
    }
    it[k++] = item(LV_SYMBOL_EDIT "   Edit custom URL...", tl_url_edit);
    it[k++] = item("Close", nullptr);
    sheet_open("Map source", body, it, k);
}
static void tiles_layers_cb(lv_event_t*) { tl_source_menu(); } /* footer layers button: Map, Find My */

static void wf_act(int a)
{
    wifi_status_t st;
    wifi_mgr_status(&st);
    switch (a) {
    case 1: wf_scan(); break;
    case 2: wifi_mgr_disconnect(); flash("Wi-Fi disconnected"); break;
    case 3: wifi_mgr_connect_saved(); flash("Connecting to Wi-Fi..."); break;
    case 4: {
        sheet_item_t it[2] = { item(LV_SYMBOL_TRASH "   Forget network", wf_forget_yes, 0, C_RED), item("Cancel", nullptr) };
        sheet_open(st.saved_ssid, "Removes the saved name and password from this device and disconnects.", it, 2);
        break;
    }
    case 5: wifi_mgr_set_auto(!st.autoconn); break;
    case 6: tile_net_set_ondemand(!tile_net_ondemand()); break;
    case 7: wifi_update_maps(0); break;
    case 8: tl_source_menu(); break;
    case 9: tile_net_cancel(); flash("Stopping map download"); break;
    case 10: tl_url_edit(0); break;
    default: break;
    }
    mark();
}
static void wf_btn_cb(lv_event_t* e) { wf_act((int)(intptr_t)lv_event_get_user_data(e)); }

static const char* wf_state_name(int s)
{
    switch (s) {
    case WS_STARTING: return "Starting Wi-Fi...";
    case WS_IDLE: return "Not connected";
    case WS_SCANNING: return "Scanning...";
    case WS_CONNECTING: return "Connecting...";
    case WS_CONNECTED: return "Connected";
    case WS_ERROR: return "Error";
    default: return "Off";
    }
}

static uint32_t wifi_ui_sig(void)
{
    tile_prog_t p;
    tile_net_progress(&p);
    uint32_t h = wifi_mgr_gen() * 2654435761u;
    h ^= (uint32_t)tile_net_ondemand() << 1;
    h ^= (uint32_t)p.running << 2 ^ (uint32_t)p.finished << 3 ^ (p.checked / 25) << 4 ^ (uint32_t)p.waiting_wifi << 30;
    char u[160];
    tile_net_get_url(u, sizeof(u));
    h ^= tile_net_prov_gen() * 40503u;
    return fnv(h, u, strlen(u));
}

__attribute__((unused)) static void view_wifi_settings(void)
{
    wifi_status_t st;
    wifi_mgr_status(&st);
    section("WI-FI (MAP DOWNLOADS)");
    char t[64], a[96], b[96];
    bool conn = st.state == WS_CONNECTED;
    if (conn || st.state == WS_CONNECTING) snprintf(t, sizeof(t), "%s", st.ssid);
    else if (st.saved_ssid[0]) snprintf(t, sizeof(t), "Saved: %s", st.saved_ssid);
    else snprintf(t, sizeof(t), "No network saved");
    if (conn) snprintf(a, sizeof(a), "Connected  -  IP %s  -  %d dBm", st.ip, st.rssi);
    else if (st.err[0]) snprintf(a, sizeof(a), "%s  -  %s", wf_state_name(st.state), st.err);
    else snprintf(a, sizeof(a), "%s", wf_state_name(st.state));
    snprintf(b, sizeof(b), "Reconnect at boot: %s%s", st.autoconn ? "on" : "off", st.time_synced ? "  -  clock set from internet" : "");
    list_row(MC_ADV_CHAT, t, a, b, 0, nullptr, 0, false);
    lv_obj_t* r = btn_row();
    pill_btn(r, LV_SYMBOL_WIFI "  Scan & connect", wf_btn_cb, 1, true, C_INK, WF_PILL);
    if (conn || st.state == WS_CONNECTING) pill_btn(r, LV_SYMBOL_CLOSE "  Disconnect", wf_btn_cb, 2, false, C_INK, WF_PILL);
    else if (st.saved_ssid[0]) pill_btn(r, LV_SYMBOL_REFRESH "  Connect", wf_btn_cb, 3, false, C_INK, WF_PILL);
    if (st.saved_ssid[0]) {
        pill_btn(r, LV_SYMBOL_TRASH "  Forget", wf_btn_cb, 4, false, C_RED, WF_PILL);
        pill_btn(r, st.autoconn ? LV_SYMBOL_OK "  Reconnect at boot" : "Reconnect at boot: off", wf_btn_cb, 5, st.autoconn,
                 st.autoconn ? C_ON_ACCENT : C_INK, WF_PILL);
    }

    section("MAP TILES");
    char host[64];
    tile_net_host(host, sizeof(host));
    snprintf(a, sizeof(a), "Source %s", host);
    snprintf(b, sizeof(b), "Load missing while panning: %s", tile_net_ondemand() ? "on" : "off");
    list_row(MC_ADV_SENSOR, map_sd_mounted() ? "Saved to the SD card (/tiles)" : "No SD card", a, b, 0, nullptr, 0, false);
    tile_prog_t p;
    tile_net_progress(&p);
    if (p.running || p.finished) {
        char pl[240];
        if (p.running) snprintf(pl, sizeof(pl), "Updating maps%s: checked %lu of %lu, %lu new (%lu KB), %lu failed%s%s",
                                p.waiting_wifi ? " (waiting for Wi-Fi)" : "", (unsigned long)p.checked, (unsigned long)p.total,
                                (unsigned long)p.fetched, (unsigned long)(p.bytes / 1024), (unsigned long)p.failed,
                                p.err[0] ? ". " : "", p.err);
        else snprintf(pl, sizeof(pl), "Last update %s: %lu new (%lu KB), %lu already there, %lu failed%s%s",
                      p.cancelled ? "stopped" : "done", (unsigned long)p.fetched, (unsigned long)(p.bytes / 1024),
                      (unsigned long)p.present, (unsigned long)p.failed, p.err[0] ? ". " : "", p.err);
        wrap_note(pl, p.err[0] ? C_RED : C_MID);
    }
    lv_obj_t* r2 = btn_row();
    if (p.running) pill_btn(r2, LV_SYMBOL_STOP "  Stop download", wf_btn_cb, 9, false, C_RED, WF_PILL);
    else pill_btn(r2, LV_SYMBOL_DOWNLOAD "  Update maps", wf_btn_cb, 7, true, C_INK, WF_PILL);
    bool od = tile_net_ondemand();
    pill_btn(r2, od ? LV_SYMBOL_OK "  Load while panning" : "Load while panning: off", wf_btn_cb, 6, od, od ? C_ON_ACCENT : C_INK, WF_PILL);
    pill_btn(r2, LV_SYMBOL_IMAGE "  Map source", wf_btn_cb, 8, false, C_INK, WF_PILL);
    wrap_note("Update maps downloads the Map tab's area (+25%) for a zoom range you confirm, missing tiles only, "
              "at most 2 per second, zoom 16 at most. Nothing runs on a schedule.");
}

/* ---------- Update maps ---------- */
static tile_job_t s_uj;
static int        s_uj_tz;
static int        s_uj_opt;
static double     s_uj_n, s_uj_w, s_uj_s, s_uj_e;
static bool       s_uj_ov = true; /* region overview z5-8, ~900 km around the view */
#define UJ_OV_ZMIN 5
#define UJ_OV_ZMAX 8
#define UJ_OV_DLAT 8.0  /* ~890 km north / south: from the south coast this covers the UK to N Scotland */

static void uj_range(void)
{
    static const int lo[4] = { -2, -1, 0, -4 }, hi[4] = { 2, 1, 2, 2 };
    int zmin = s_uj_tz + lo[s_uj_opt], zmax = s_uj_tz + hi[s_uj_opt];
    int floor_z = s_uj_tz < 8 ? 5 : 8;
    if (zmin < floor_z) zmin = floor_z;
    if (zmax > TILE_NET_ZMAX_AREA) zmax = TILE_NET_ZMAX_AREA;
    if (zmax < zmin) zmin = zmax;
    s_uj.zmin = zmin;
    s_uj.zmax = zmax;
    s_uj.north = s_uj_n; s_uj.south = s_uj_s; s_uj.west = s_uj_w; s_uj.east = s_uj_e;
    /* Before: zoom 8 was the floor (5 only when viewing below z8), so z5-7 and anything outside the view were
     * never fetched ("41 new" for a z12 view). The overview adds z5-8 over a ~1800 km wide box around it. */
    s_uj.ov_zmax = 0;
    if (s_uj_ov) {
        double clat = (s_uj_n + s_uj_s) / 2, clon = (s_uj_w + s_uj_e) / 2;
        double dlon = UJ_OV_DLAT / cos(clat * M_PI / 180.0);
        s_uj.ov_zmax = UJ_OV_ZMAX;
        s_uj.ov_north = clat + UJ_OV_DLAT > 85.05 ? 85.05 : clat + UJ_OV_DLAT;
        s_uj.ov_south = clat - UJ_OV_DLAT < -85.05 ? -85.05 : clat - UJ_OV_DLAT;
        s_uj.ov_west = clon - dlon < -180 ? -180 : clon - dlon;
        s_uj.ov_east = clon + dlon > 179.999 ? 179.999 : clon + dlon;
        if (s_uj.zmin > UJ_OV_ZMIN) s_uj.zmin = UJ_OV_ZMIN;
    }
}

static void uj_open(void);
static void uj_go(int)
{
    if (!wifi_mgr_up()) { toast("Wi-Fi not connected", "Connect Wi-Fi first (Settings)."); return; }
    if (!tile_net_start(&s_uj)) { toast("Not started", "Another update is running, or the area is too big."); return; }
    s_dl_done_at = 0;
    flash("Downloading map tiles...");
    mark();
}
static void uj_opt(int o) { s_uj_opt = o; uj_range(); uj_open(); }
static void uj_ranges(int)
{
    sheet_item_t it[5];
    static const char* names[4] = { "2 out, 2 in", "1 out, 1 in", "this zoom and 2 in", "4 out, 2 in" };
    int keep = s_uj_opt;
    for (int o = 0; o < 4; ++o) {
        s_uj_opt = o;
        uj_range();
        char l[40];
        snprintf(l, sizeof(l), "%sz%d-%d (%s): %lu", o == keep ? LV_SYMBOL_OK " " : "", s_uj.zmin, s_uj.zmax, names[o], (unsigned long)tile_net_count(&s_uj));
        it[o] = item(l, uj_opt, o);
    }
    s_uj_opt = keep;
    uj_range();
    it[4] = item("Back", [](int) { uj_open(); });
    sheet_open("Zoom range (tiles to check)", "Counts include tiles already on the card; only missing ones are downloaded.", it, 5);
}
static void uj_refresh(int) { s_uj.refresh_old = !s_uj.refresh_old; uj_open(); }
static void uj_ovt(int) { s_uj_ov = !s_uj_ov; uj_range(); uj_open(); }

static void uj_open(void)
{
    if (!tile_net_area_ok()) {
        const tile_prov_t* pi = tile_net_prov_info(tile_net_prov());
        static char b[260];
        if (tile_net_prov_is_osm())
            snprintf(b, sizeof(b), "OpenStreetMap's tile usage policy does not allow bulk or area downloads, so Update maps is off for it.\n"
                     "Tiles you look at are saved on the SD card for at least 7 days and work offline. "
                     "For area downloads use your own tile server (Map source > Custom URL).");
        else
            snprintf(b, sizeof(b), "%s's usage policy does not allow area downloads, so Update maps is off for it. "
                     "Tiles you look at still load over Wi-Fi and stay on the SD card (at least 7 days) for offline use.", pi->name);
        sheet_item_t it[2] = { item(LV_SYMBOL_IMAGE "   Map source...", [](int) { tl_source_menu(); }, 0, C_BLUE), item("Close", nullptr) };
        sheet_open("Update maps", b, it, 2);
        return;
    }
    uint32_t n = tile_net_count(&s_uj);
    char host[64];
    tile_net_host(host, sizeof(host));
    static char body[360];
    double mb = n * 18.0 / 1024.0;
    snprintf(body, sizeof(body), "Area: the %s view + 25%% each side%s.\nZoom %d-%d: %lu tiles to check, up to ~%.1f MB if none are on the card yet. "
             "Only missing tiles are downloaded%s, max 2 per second (worst case ~%lu min).\nSource: %s",
             s_uj_tz == -1 ? "" : "current", s_uj.ov_zmax ? "; zoom 5-8 also ~900 km around" : "", s_uj.zmin, s_uj.zmax, (unsigned long)n, mb,
             s_uj.refresh_old ? " (and tiles older than 30 days)" : "", (unsigned long)(n / 120 + 1), host);
    sheet_item_t it[5];
    int k = 0;
    char l1[40], l2[40], l3[48], l4[48];
    if (n <= TILE_NET_MAX_JOB) {
        snprintf(l1, sizeof(l1), LV_SYMBOL_DOWNLOAD "   Download missing tiles");
        it[k++] = item(l1, uj_go, 0, C_BLUE);
    } else {
        snprintf(l1, sizeof(l1), "Too many (%lu > %d): zoom in", (unsigned long)n, TILE_NET_MAX_JOB);
        it[k++] = item(l1, nullptr, 0, C_RED);
    }
    snprintf(l2, sizeof(l2), LV_SYMBOL_SETTINGS "   Zoom %d-%d: change", s_uj.zmin, s_uj.zmax);
    it[k++] = item(l2, uj_ranges);
    snprintf(l3, sizeof(l3), "%s   Refresh older than 30 days: %s", LV_SYMBOL_REFRESH, s_uj.refresh_old ? "on" : "off");
    it[k++] = item(l3, uj_refresh);
    snprintf(l4, sizeof(l4), "%s   Region z5-8 (~900 km): %s", LV_SYMBOL_GPS, s_uj_ov ? "on" : "off");
    it[k++] = item(l4, uj_ovt);
    it[k++] = item("Cancel", nullptr);
    sheet_open("Update maps", body, it, k);
}

static void wf_goto_settings(int) { go(WIFI_SETTINGS_VIEW); }
static void uj_stop(int) { tile_net_cancel(); flash("Stopping map download"); }

static double wf_x2lon(double x, int z) { return x / (256.0 * (double)(1 << z)) * 360.0 - 180.0; }
static double wf_y2lat(double y, int z)
{
    double n = M_PI - 2.0 * M_PI * y / (256.0 * (double)(1 << z));
    return 180.0 / M_PI * atan(0.5 * (exp(n) - exp(-n)));
}

/* src 0: Map tab view, 1: Find My view */
static void wifi_update_maps(int src)
{
    tile_prog_t p;
    tile_net_progress(&p);
    if (p.running) {
        char b[160];
        snprintf(b, sizeof(b), "Checked %lu of %lu, %lu new (%lu KB), %lu failed%s", (unsigned long)p.checked, (unsigned long)p.total,
                 (unsigned long)p.fetched, (unsigned long)(p.bytes / 1024), (unsigned long)p.failed, p.waiting_wifi ? "\nWaiting for Wi-Fi" : "");
        sheet_item_t it[2] = { item(LV_SYMBOL_STOP "   Stop download", uj_stop, 0, C_RED), item("Close", nullptr) };
        sheet_open("Updating maps", b, it, 2);
        return;
    }
    if (!tile_net_area_ok()) { uj_open(); return; } /* OSM and other no-bulk sources: explain instead of offering a download */
    if (!map_sd_mounted()) { toast("No SD card", "Insert the map card. Tiles are saved in /tiles on it."); return; }
    if (!wifi_mgr_up()) {
        sheet_item_t it[2] = { item(LV_SYMBOL_WIFI "   Wi-Fi settings", wf_goto_settings, 0, C_BLUE), item("Close", nullptr) };
        sheet_open("Wi-Fi not connected", "Update maps needs Wi-Fi. Connect in Settings > Wi-Fi.", it, 2);
        return;
    }
    if (src == 1) {
        int z = s_fm_z;
        double l = s_fm_cx - s_fm_w / 2.0, r = s_fm_cx + s_fm_w / 2.0, t = s_fm_cy - s_fm_h / 2.0, bt = s_fm_cy + s_fm_h / 2.0;
        s_uj_n = wf_y2lat(t, z); s_uj_s = wf_y2lat(bt, z); s_uj_w = wf_x2lon(l, z); s_uj_e = wf_x2lon(r, z);
        s_uj_tz = map_tile_zoom(z);
    } else map_get_bounds(&s_uj_tz, &s_uj_n, &s_uj_w, &s_uj_s, &s_uj_e);
    double dla = (s_uj_n - s_uj_s) * 0.25, dlo = (s_uj_e - s_uj_w) * 0.25;
    s_uj_n += dla; s_uj_s -= dla; s_uj_w -= dlo; s_uj_e += dlo;
    if (s_uj_n > 85.05) s_uj_n = 85.05;
    if (s_uj_s < -85.05) s_uj_s = -85.05;
    if (s_uj_w < -180) s_uj_w = -180;
    if (s_uj_e > 179.999) s_uj_e = 179.999;
    s_uj_opt = 0;
    s_uj.refresh_old = false;
    uj_range();
    uj_open();
}
static void wifi_update_maps_fm(int) { wifi_update_maps(1); }
static void wifi_update_maps_map_cb(void) { wifi_update_maps(0); }

/* ---------- progress strip (any view) ---------- */
static void dl_stop_cb(lv_event_t*) { tile_net_cancel(); }
static void dl_tap_cb(lv_event_t*) { wifi_update_maps(0); }
static void dl_tick(lv_timer_t*)
{
    tile_prog_t p;
    tile_net_progress(&p);
    int64_t now = esp_timer_get_time();
    static char seen_err[72];
    if (p.err[0] && strcmp(seen_err, p.err)) { snprintf(seen_err, sizeof(seen_err), "%s", p.err); s_dl_done_at = 0; }
    if (!p.running && p.finished && !s_dl_done_at) s_dl_done_at = now;
    bool show = p.running || (p.finished && s_dl_done_at && now - s_dl_done_at < 6000000);
    if (!show) { if (!lv_obj_has_flag(s_dl_bar, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(s_dl_bar, LV_OBJ_FLAG_HIDDEN); return; }
    char b[220];
    const char* wifi = p.waiting_wifi ? "  (no Wi-Fi)" : "";
    /* Reason on the first line. On the 600px panel the old single line clipped it. */
    if (p.running) {
        if (p.err[0]) snprintf(b, sizeof(b), "%.71s\n" LV_SYMBOL_DOWNLOAD " Maps %lu/%lu  +%lu new, %lu failed%.16s",
                               p.err, (unsigned long)p.checked, (unsigned long)p.total, (unsigned long)p.fetched,
                               (unsigned long)p.failed, wifi);
        else snprintf(b, sizeof(b), LV_SYMBOL_DOWNLOAD " Maps %lu/%lu  +%lu new, %lu failed%.16s",
                      (unsigned long)p.checked, (unsigned long)p.total, (unsigned long)p.fetched, (unsigned long)p.failed, wifi);
    } else if (p.err[0]) snprintf(b, sizeof(b), "%.71s\n%s %lu new, %lu failed%s",
                                  p.err, LV_SYMBOL_WARNING, (unsigned long)p.fetched, (unsigned long)p.failed,
                                  p.cancelled ? " (stopped)" : "");
    else snprintf(b, sizeof(b), "%s Maps: %lu new, %lu failed%s", LV_SYMBOL_OK,
                  (unsigned long)p.fetched, (unsigned long)p.failed, p.cancelled ? " (stopped)" : "");
    set_lbl(s_dl_lbl, b);
    lv_obj_t* stop = lv_obj_get_child(s_dl_bar, 1);
    if (stop) { if (p.running) lv_obj_remove_flag(stop, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(stop, LV_OBJ_FLAG_HIDDEN); }
    if (lv_obj_has_flag(s_dl_bar, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(s_dl_bar, LV_OBJ_FLAG_HIDDEN);
}

static void wifi_ui_init(void)
{
    s_dl_bar = box(lv_layer_top(), C_NAVY);
    lv_obj_set_width(s_dl_bar, M_SCREEN_W - 16);
    lv_obj_set_height(s_dl_bar, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(s_dl_bar, 24, 0);
    lv_obj_set_style_pad_hor(s_dl_bar, 16, 0);
    lv_obj_set_style_pad_ver(s_dl_bar, 6, 0);
    lv_obj_set_style_pad_column(s_dl_bar, 14, 0);
    lv_obj_set_flex_flow(s_dl_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_dl_bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(s_dl_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_dl_bar, dl_tap_cb, LV_EVENT_CLICKED, nullptr);
    s_dl_lbl = label(s_dl_bar, "", FONT_META, 0xFFFFFF);
    lv_label_set_long_mode(s_dl_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_flex_grow(s_dl_lbl, 1);
    lv_obj_set_width(s_dl_lbl, M_SCREEN_W - 180);
    lv_obj_t* stop = make_btn(s_dl_bar, LV_SYMBOL_STOP " Stop", 120, 48, C_RED, 0xFFFFFF, dl_stop_cb, nullptr, FONT_META);
    lv_obj_set_style_radius(stop, 20, 0);
    lv_obj_align(s_dl_bar, LV_ALIGN_BOTTOM_MID, 0, -(M_NAV_H + 30));
    lv_obj_add_flag(s_dl_bar, LV_OBJ_FLAG_HIDDEN);
    lv_timer_create(dl_tick, 500, nullptr);
    map_set_download_cb(wifi_update_maps_map_cb);
}
