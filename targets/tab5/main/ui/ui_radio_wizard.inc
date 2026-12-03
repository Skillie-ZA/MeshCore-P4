// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Local SX1262 (native MeshCore) - status rows and the Radio Setup wizard. Tab5 native build only.
 *
 * The wizard is built only from the existing sheet and form overlays (no new screens, no timers):
 *   1. preset sheet (MeshCore app presets, api.meshcore.nz 2026-12-01)  -> fills every field
 *   2. LoRa form: frequency, bandwidth, SF, CR, TX power
 *   3. Hardware form: TCXO, DIO2 RF switch, RX-enable pin, sync word, preamble
 *   4. Mesh form: CRC, IQ invert, RX boosted gain, path hash size, node name
 *   5. summary sheet -> Apply saves to NVS and restarts (nothing is applied before that)
 * Redraws: every step is one overlay shown/hidden on a tap. Values are written once per step,
 * nothing polls, and Settings only rebuilds when the wizard closes.
 * TX is never touched here: use the separate "Transmit" switch (the choice is saved and kept after restarts).
 */
#include "native_node.h"
#include "esp_system.h"

typedef struct { const char* name; float f, bw; uint8_t sf, cr, hash; } wz_preset_t;
/* hash 0 = preset does not set a path hash size (keep 1). */
static const wz_preset_t k_wz_eu[] = {
    { "EU/UK (Narrow)",          869.618f,  62.5f, 8, 8, 0 },
    { "EU/UK (Deprecated, wide)", 869.525f, 250.0f, 11, 5, 0 },
    { "EU 433MHz (Narrow)",      433.650f,  62.5f, 8, 8, 0 },
    { "EU 433MHz (Long Range)",  433.650f, 250.0f, 11, 5, 0 },
    { "Czech Republic (Narrow)", 869.432f,  62.5f, 7, 5, 2 },
    { "Hungary",                 869.618f,  62.5f, 7, 5, 2 },
    { "Netherlands",             869.618f,  62.5f, 7, 5, 0 },
    { "Netherlands (Limburg)",   869.618f,  62.5f, 8, 8, 2 },
    { "Portugal 868",            869.618f,  62.5f, 7, 6, 0 },
    { "Portugal 433",            433.375f,  62.5f, 9, 6, 0 },
    { "Slovakia",                869.618f,  62.5f, 7, 5, 2 },
    { "Switzerland",             869.618f,  62.5f, 8, 8, 0 },
};
static const wz_preset_t k_wz_world[] = {
    { "USA",                     910.525f,  62.5f, 7, 5, 0 },
    { "USA - Southern Calif.",   927.875f,  62.5f, 7, 5, 3 },
    { "Canada",                  910.525f,  62.5f, 7, 5, 3 },
    { "Australia",               915.800f, 250.0f, 10, 5, 2 },
    { "Australia (Narrow)",      916.575f,  62.5f, 7, 7, 2 },
    { "Australia (Mid)",         915.075f, 125.0f, 9, 5, 2 },
    { "Australia: SA, WA",       923.125f,  62.5f, 8, 8, 2 },
    { "Australia: QLD",          923.125f,  62.5f, 8, 5, 2 },
    { "New Zealand (Narrow)",    917.375f,  62.5f, 7, 5, 2 },
    { "New Zealand (Gisborne)",  917.375f, 250.0f, 11, 5, 1 },
    { "Brazil",                  923.125f,  62.5f, 8, 8, 0 },
    { "Costa Rica",              910.525f, 125.0f, 11, 5, 0 },
    { "Thailand",                921.000f,  62.5f, 7, 5, 0 },
    { "Vietnam (Narrow)",        920.250f,  62.5f, 8, 5, 0 },
    { "Vietnam (Deprecated)",    920.250f, 250.0f, 11, 5, 0 },
};
#define WZ_N(a) ((int)(sizeof(a) / sizeof((a)[0])))

static native_radio_cfg_t s_wz;      /* the wizard's working copy; NVS is written only on Apply */
static char s_wz_preset[32];
static bool s_wz_offered;

static void wz_lora(void);
static void wz_hw(void);
static void wz_mesh(void);
static void wz_summary(void);
static void wz_presets_world(int);

static void wz_use_preset(const wz_preset_t* p)
{
    s_wz.freq_mhz = p->f;
    s_wz.bw_khz = p->bw;
    s_wz.sf = p->sf;
    s_wz.cr = p->cr;
    s_wz.path_hash_size = p->hash ? p->hash : 1;
    s_wz.preamble = 0; /* MeshCore auto preamble for that SF */
    snprintf(s_wz_preset, sizeof(s_wz_preset), "%s", p->name);
}
static void wz_pick_eu(int i) { wz_use_preset(&k_wz_eu[i]); wz_lora(); }
static void wz_pick_world(int i) { wz_use_preset(&k_wz_world[i]); wz_lora(); }
static void wz_pick_keep(int) { snprintf(s_wz_preset, sizeof(s_wz_preset), "Custom"); wz_lora(); }

static void wz_presets_eu(int)
{
    sheet_item_t it[18];
    int n = 0;
    for (int i = 0; i < WZ_N(k_wz_eu) && n < 15; ++i) {
        char l[40];
        snprintf(l, sizeof(l), "%s", k_wz_eu[i].name);
        it[n++] = item(l, wz_pick_eu, i, i == 0 ? C_BLUE : C_INK);
    }
    it[n++] = item(LV_SYMBOL_RIGHT "   Other regions...", wz_presets_world);
    it[n++] = item(LV_SYMBOL_EDIT "   Keep current values", wz_pick_keep);
    it[n++] = item("Cancel", nullptr);
    sheet_open("Radio setup 1/5: preset",
               "MeshCore's suggested presets. Picking one fills every field; you can still change them on the next pages.",
               it, n);
}
static void wz_presets_world(int)
{
    sheet_item_t it[18];
    int n = 0;
    for (int i = 0; i < WZ_N(k_wz_world) && n < 16; ++i) it[n++] = item(k_wz_world[i].name, wz_pick_world, i);
    it[n++] = item(LV_SYMBOL_LEFT "   Europe / UK", wz_presets_eu);
    it[n++] = item("Cancel", nullptr);
    sheet_open("Radio setup 1/5: other regions", nullptr, it, n);
}

static bool wz_int(int i, long lo, long hi, long* out)
{
    double d;
    if (!parse_num(gf_val(i), &d) || d != (long)d || d < lo || d > hi) return false;
    *out = (long)d;
    return true;
}

/* ---- 2. LoRa ---- */
static void wz_lora_save(void)
{
    double f, bw;
    long sf, cr, tx;
    if (!parse_num(gf_val(0), &f) || f < 150 || f > 960) { gf_msg("Frequency is 150 to 960 MHz, e.g. 869.618"); return; }
    if (!parse_num(gf_val(1), &bw)) { gf_msg("Bandwidth in kHz: 7.8 10.4 15.6 20.8 31.25 41.7 62.5 125 250 500"); return; }
    if (!wz_int(2, 5, 12, &sf)) { gf_msg("Spreading factor is a whole number 5 to 12"); return; }
    if (!wz_int(3, 5, 8, &cr)) { gf_msg("Coding rate is 5 to 8 (4/5 to 4/8)"); return; }
    if (!wz_int(4, NATIVE_TX_MIN_DBM, NATIVE_TX_MAX_DBM, &tx)) {
        char t[72];
        snprintf(t, sizeof(t), "TX power is %d to %d dBm (SX1262 / Wio-SX1262 limit)", NATIVE_TX_MIN_DBM, NATIVE_TX_MAX_DBM);
        gf_msg(t);
        return;
    }
    native_radio_cfg_t t = s_wz;
    t.freq_mhz = (float)f; t.bw_khz = (float)bw; t.sf = (uint8_t)sf; t.cr = (uint8_t)cr; t.tx_dbm = (int8_t)tx;
    const char* why = native_cfg_validate(&t);
    if (why) { gf_msg(why); return; }
    s_wz = t;
    wz_hw();
}
static void wz_back_presets(void) { wz_presets_eu(0); }
static void wz_lora(void)
{
    static char a[5][16];
    snprintf(a[0], 16, "%.3f", s_wz.freq_mhz);
    snprintf(a[1], 16, "%g", s_wz.bw_khz);
    snprintf(a[2], 16, "%u", s_wz.sf);
    snprintf(a[3], 16, "%u", s_wz.cr);
    snprintf(a[4], 16, "%d", s_wz.tx_dbm);
    static const char* l[5] = { "Frequency (MHz)", "Bandwidth (kHz)", "Spreading factor", "Coding rate (4/x)", "TX power (dBm)" };
    const char* v[5] = { a[0], a[1], a[2], a[3], a[4] };
    static char info[128];
    snprintf(info, sizeof(info), "Radio setup 2/5  -  preset: %s. TX is switched separately (Transmit).", s_wz_preset);
    gf_show("LoRa", info, 5, l, v, wz_lora_save);
    gf_button("Next");
    gf_cancel("Back", wz_back_presets);
}

/* ---- 3. hardware ---- */
static void wz_hw_save(void)
{
    double tc;
    long dio2, rxen, pre;
    if (!parse_num(gf_val(0), &tc) || !(tc == 0 || (tc >= 1.6 && tc <= 3.3))) { gf_msg("TCXO is 0 (crystal) or 1.6 to 3.3 V; Wio-SX1262 uses 1.8"); return; }
    if (!wz_int(1, 0, 1, &dio2)) { gf_msg("DIO2 RF switch: 1 = on (Wio-SX1262), 0 = off"); return; }
    if (!wz_int(2, -1, 45, &rxen) || (rxen != -1 && rxen != NATIVE_PIN_RXEN)) { gf_msg("RX-enable pin: 45 (Wio RF_SW on G45) or -1 for none"); return; }
    const char* sw = gf_val(3);
    char* end = nullptr;
    long sync = strtol(sw, &end, 16);
    if (!sw[0] || (end && *end) || sync < 0 || sync > 0xFF) { gf_msg("Sync word is one hex byte; MeshCore uses 12"); return; }
    const char* pt = gf_val(4);
    if (!strcasecmp(pt, "auto") || !pt[0]) pre = 0;
    else if (!wz_int(4, 6, 128, &pre)) { gf_msg("Preamble: auto, or 6 to 128 symbols"); return; }
    s_wz.tcxo_v = (float)tc;
    s_wz.dio2_rf_sw = (uint8_t)dio2;
    s_wz.rxen_gpio = (int8_t)rxen;
    s_wz.sync_word = (uint8_t)sync;
    s_wz.preamble = (uint16_t)pre;
    wz_mesh();
}
static void wz_hw(void)
{
    static char a[5][16];
    snprintf(a[0], 16, "%.1f", s_wz.tcxo_v);
    snprintf(a[1], 16, "%u", s_wz.dio2_rf_sw);
    snprintf(a[2], 16, "%d", s_wz.rxen_gpio);
    snprintf(a[3], 16, "%02X", s_wz.sync_word);
    if (s_wz.preamble) snprintf(a[4], 16, "%u", s_wz.preamble); else snprintf(a[4], 16, "auto");
    static const char* l[5] = { "TCXO (V, 0 = XTAL)", "DIO2 RF switch (1/0)", "RX-enable GPIO", "Sync word (hex)", "Preamble (symbols)" };
    const char* v[5] = { a[0], a[1], a[2], a[3], a[4] };
    gf_show("Radio hardware",
            "Radio setup 3/5  -  Wio-SX1262 defaults: TCXO 1.8 V, DIO2 on, RX-enable G45, sync 12, preamble auto.",
            5, l, v, wz_hw_save);
    gf_button("Next");
    gf_cancel("Back", wz_lora);
}

/* ---- 4. mesh ---- */
static void wz_mesh_save(void)
{
    long crc, iq, boost, hash;
    if (!wz_int(0, 0, 1, &crc)) { gf_msg("CRC: 1 = on (MeshCore), 0 = off"); return; }
    if (!wz_int(1, 0, 1, &iq)) { gf_msg("IQ invert: 0 = normal (MeshCore), 1 = inverted"); return; }
    if (!wz_int(2, 0, 1, &boost)) { gf_msg("RX boosted gain: 1 = on, 0 = power saving"); return; }
    if (!wz_int(3, 1, 3, &hash)) { gf_msg("Path hash size is 1, 2 or 3 bytes"); return; }
    s_wz.crc = (uint8_t)crc;
    s_wz.iq_inv = (uint8_t)iq;
    s_wz.rx_boost = (uint8_t)boost;
    s_wz.path_hash_size = (uint8_t)hash;
    snprintf(s_wz.name, sizeof(s_wz.name), "%s", gf_val(4));
    gf_close();
    wz_summary();
}
static void wz_mesh(void)
{
    static char a[4][8];
    snprintf(a[0], 8, "%u", s_wz.crc);
    snprintf(a[1], 8, "%u", s_wz.iq_inv);
    snprintf(a[2], 8, "%u", s_wz.rx_boost);
    snprintf(a[3], 8, "%u", s_wz.path_hash_size);
    static const char* l[5] = { "CRC (1/0)", "IQ invert (0/1)", "RX boosted gain (1/0)", "Path hash size (bytes)", "Node name" };
    const char* v[5] = { a[0], a[1], a[2], a[3], s_wz.name };
    gf_show("Mesh", "Radio setup 4/5  -  path hash: 1 byte unless your mesh uses 2 or 3. Empty name keeps the current one.",
            5, l, v, wz_mesh_save);
    gf_button("Next");
    gf_cancel("Back", wz_hw);
}

/* ---- 5. summary / apply ---- */
static void wz_restart_cb(lv_timer_t*) { esp_restart(); }
static void wz_apply(int)
{
    if (!native_cfg_save(&s_wz)) { toast("Not saved", "The settings did not pass validation or NVS refused them."); return; }
    flash("Radio settings saved - restarting");
    lv_timer_t* t = lv_timer_create(wz_restart_cb, 900, nullptr);
    lv_timer_set_repeat_count(t, 1);
}
static void wz_edit(int) { wz_lora(); }
static void wz_summary(void)
{
    static char b[400];
    char pre[16];
    if (s_wz.preamble) snprintf(pre, sizeof(pre), "%u", s_wz.preamble); else snprintf(pre, sizeof(pre), "auto");
    snprintf(b, sizeof(b),
             "Preset: %s\n%.3f MHz  BW %g kHz  SF%u  CR4/%u  %d dBm\n"
             "TCXO %.1f V  DIO2 RF switch %s  RX-enable %s  sync 0x%02X  preamble %s\n"
             "CRC %s  IQ %s  RX boost %s  path hash %u byte%s\nName: %s\n\n"
             "Apply saves this and restarts the Tab5. Transmit is not changed.",
             s_wz_preset, s_wz.freq_mhz, s_wz.bw_khz, s_wz.sf, s_wz.cr, s_wz.tx_dbm,
             s_wz.tcxo_v, s_wz.dio2_rf_sw ? "on" : "off", s_wz.rxen_gpio >= 0 ? "G45" : "none", s_wz.sync_word, pre,
             s_wz.crc ? "on" : "off", s_wz.iq_inv ? "inverted" : "normal", s_wz.rx_boost ? "on" : "off",
             s_wz.path_hash_size, s_wz.path_hash_size > 1 ? "s" : "", s_wz.name[0] ? s_wz.name : "(keep current)");
    sheet_item_t it[3] = { item(LV_SYMBOL_OK "   Apply and restart", wz_apply, 0, C_BLUE),
                           item(LV_SYMBOL_EDIT "   Edit again", wz_edit), item("Cancel", nullptr) };
    sheet_open("Radio setup 5/5: summary", b, it, 3);
}

static void wz_start(int)
{
    if (!native_cfg_load(&s_wz)) native_cfg_defaults(&s_wz);
    s_wz_preset[0] = 0;
    snprintf(s_wz_preset, sizeof(s_wz_preset), "Custom");
    wz_presets_eu(0);
}

/* ---- transmit switch (separate from the wizard; user action only) ---- */
static void lr_tx_on(int) { native_node_set_tx_enabled(true); native_node_set_tx_asked(); flash("Transmit ENABLED on the local radio (kept after restart)"); mark(); }
static void lr_tx(int)
{
    if (native_node_tx_enabled()) { native_node_set_tx_enabled(false); flash("Transmit off"); mark(); return; }
    sheet_item_t it[2] = { item(LV_SYMBOL_WARNING "   Antenna is on - enable TX", lr_tx_on, 0, C_RED), item("Cancel", nullptr) };
    sheet_open("Enable transmit?",
               "Only with the antenna connected: transmitting without one can damage the SX1262. "
               "Messages, adverts and replies you send will go out on the mesh. Stays on after a restart until you switch it off here.",
               it, 2);
}
/* Shown once when the local radio is first in use (first boot, or when switching to it from Bluetooth /
 * Serial) and TX is off. Nothing is enabled unless "enable TX" is tapped. */
static void lr_tx_prompt(void)
{
    native_node_set_tx_asked();
    sheet_item_t it[2] = { item(LV_SYMBOL_WARNING "   Antenna is on - enable TX", lr_tx_on, 0, C_RED), item("Keep TX off for now", nullptr) };
    sheet_open("Enable transmit on the local radio?",
               "Only with the antenna connected. If you enable TX, messages, adverts and replies go out on the mesh, "
               "and it stays on after restarts. You can change it later in Settings > Local radio > Transmit.",
               it, 2);
}

static void lr_redetect(int)
{
    ble_transport_set_radio_if(RADIO_IF_LOCAL);
    const native_probe_t* p = native_last_probe();
    flash(p->found ? "SX1262 found - local radio in use" : "No SX1262 found - using Bluetooth");
    mark();
}

/* Settings rows (built once per Settings rebuild; values are static text, nothing polls). */
static void lr_rows(void)
{
    const native_probe_t* p = native_last_probe();
    const bool active = ble_transport_radio_if() == RADIO_IF_LOCAL;
    char v[96];
    st_section("LOCAL RADIO (WIO-SX1262)");
    snprintf(v, sizeof(v), "%s", p->detail[0] ? p->detail : "Not probed yet");
    st_row(active ? "Detected" : "Detect", v, lr_redetect, 0, ST_GO, p->found ? C_INK : C_MID);
    if (p->found && p->version[0]) st_row("Chip", p->version, nullptr, 0, ST_INFO);
    native_radio_cfg_t c;
    bool saved = native_cfg_load(&c);
    snprintf(v, sizeof(v), "%.3f / %g / SF%u / CR%u  %d dBm%s", c.freq_mhz, c.bw_khz, c.sf, c.cr, c.tx_dbm, saved ? "" : "  (defaults)");
    st_row("Radio setup", v, wz_start);
    if (active) {
        native_stats_t s;
        native_node_get_stats(&s);
        st_row("Transmit", s.tx_enabled ? "ON" : "Off  -  RX only", lr_tx, 0, s.tx_enabled ? ST_ON : ST_OFF, s.tx_enabled ? C_RED : C_INK);
        snprintf(v, sizeof(v), "%s  -  %u rx, last %d dBm / %.1f dB, %u tx blocked", s.radio_ok ? "running" : "radio failed",
                 (unsigned)s.rx_packets, s.last_rssi, s.last_snr_x4 / 4.0f, (unsigned)s.tx_blocked);
        st_row("MeshCore node", v, nullptr, 0, ST_INFO);
        st_row("Firmware", native_node_version(), nullptr, 0, ST_INFO);
    }
}

/* First boot: radio found but never set up -> offer the wizard once (called from tick_cb). */
static void wz_first_boot_tick(void)
{
    if (s_wz_offered) return;
    if (esp_timer_get_time() < 6000000) return;  /* let the UI settle first */
    if (ble_transport_radio_if() != RADIO_IF_LOCAL) { s_wz_offered = true; return; }
    if (s_sheet || gf_open()) return;  /* try again once the open sheet is closed */
    if (!native_node_tx_asked()) {
        if (native_node_tx_enabled()) native_node_set_tx_asked();
        else { lr_tx_prompt(); return; }  /* wizard offer follows on a later tick */
    }
    s_wz_offered = true;
    native_radio_cfg_t c;
    if (native_cfg_load(&c)) return;
    sheet_item_t it[2] = { item(LV_SYMBOL_SETTINGS "   Start radio setup", wz_start, 0, C_BLUE), item("Later", nullptr) };
    sheet_open("Wio-SX1262 found",
               "A LoRa radio is on the M5-Bus. Set its region, LoRa and hardware options now? "
               "It is listening on EU/UK (Narrow) until you do.",
               it, 2);
}
