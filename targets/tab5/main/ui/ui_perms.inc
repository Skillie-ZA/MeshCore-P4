// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/* ---------- sharing permissions: what other people may read from MY radio ----------
 * Firmware (companion_radio MyMesh::onContactRequest): a telemetry request is answered only when the
 * Telemetry (base) permission is granted; Location and Environment are added on top. Each of the three has a
 * radio-wide mode (NodePrefs telemetry_mode_base/_loc/_env): 0 Deny, 1 Allow flagged contacts (use the
 * contact's flags), 2 Allow all. Contact flags: bit1 base, bit2 location, bit3 environment (bit0 = favourite).
 * Everything here is written to the paired radio over BLE only; nothing goes over the mesh. */

static const char* perm_mode_name(uint8_t m)
{
    return m == 0 ? "Deny" : m == 1 ? "Allow flagged" : m == 2 ? "Allow all" : "?";
}
static const char* perm_mode_long(uint8_t m)
{
    return m == 0 ? "Deny (nobody)" : m == 1 ? "Allow flagged contacts" : m == 2 ? "Allow all (everyone)" : "?";
}

/* result watcher: 1 = contact flag writes, 2 = radio-wide modes */
static lv_timer_t* s_perm_tm;
static int      s_perm_kind, s_perm_ticks, s_perm_max;
static uint32_t s_perm_gen0, s_perm_ok0, s_perm_fail0;
static void perm_watch_cb(lv_timer_t*)
{
    s_perm_ticks++;
    char t[80];
    if (s_perm_kind == 1) {
        uint32_t ok, fail, gen; int pend;
        ble_transport_flag_stats(&ok, &fail, &pend, &gen);
        if (pend > 0 && s_perm_ticks < s_perm_max) return;
        uint32_t dok = ok - s_perm_ok0, df = fail - s_perm_fail0;
        if (df == 0 && dok > 0) snprintf(t, sizeof(t), dok == 1 ? "Permissions saved on your radio" : "Saved for %lu contacts", (unsigned long)dok);
        else if (dok == 0 && df == 0) snprintf(t, sizeof(t), "No reply from the radio");
        else snprintf(t, sizeof(t), "Saved %lu, failed %lu (see log)", (unsigned long)dok, (unsigned long)df);
    } else {
        uint32_t gen;
        int r = ble_transport_op_result(&gen);
        if (gen == s_perm_gen0 && s_perm_ticks < s_perm_max) return;
        snprintf(t, sizeof(t), "%s", gen == s_perm_gen0 ? "No reply from the radio" : r ? "Sharing settings saved on your radio" : "Radio refused the change");
    }
    flash(t);
    lv_timer_delete(s_perm_tm);
    s_perm_tm = nullptr;
    mark();
}
static void perm_watch(int kind, int max_s)
{
    if (s_perm_tm) { lv_timer_delete(s_perm_tm); s_perm_tm = nullptr; }
    s_perm_kind = kind;
    s_perm_ticks = 0;
    s_perm_max = max_s * 2;
    uint32_t gen; int pend;
    ble_transport_flag_stats(&s_perm_ok0, &s_perm_fail0, &pend, &gen);
    ble_transport_op_result(&s_perm_gen0);
    s_perm_tm = lv_timer_create(perm_watch_cb, 500, nullptr);
}

/* radio-wide modes (staged until Save) */
static bool    s_ps_staged;
static uint8_t s_ps_m[4]; /* base, loc, env, advert location */
static void perm_sharing_menu(int);
static bool perm_read_self(self_info_t* out)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    *out = snap.self;
    if (snap.stage != CONN_ONLINE && snap.stage != CONN_SYNCING) { toast("Not connected", "Connect your radio first."); return false; }
    if (!snap.self.other_have) { toast("Not read yet", "The radio has not reported its sharing settings yet. Try again in a moment."); return false; }
    return true;
}
static void perm_stage_set(int arg) /* arg = which * 4 + mode */
{
    int w = arg / 4, m = arg % 4;
    if (w >= 0 && w < 4) s_ps_m[w] = (uint8_t)m;
    perm_sharing_menu(0);
}
static void perm_pick(int w)
{
    static const char* const ttl[3] = { "Telemetry (battery, base)", "Location (GPS)", "Environment sensors" };
    static const char* const why[3] = {
        "Base telemetry is needed for any answer: without it your radio ignores telemetry requests.",
        "Your GPS position (or the position set on the radio). Only sent together with base telemetry.",
        "Temperature, humidity and other sensors on your radio, if it has any." };
    sheet_item_t it[4];
    for (int m = 0; m < 3; ++m) {
        char l[40];
        snprintf(l, sizeof(l), "%s   %s", s_ps_m[w] == m ? LV_SYMBOL_OK : "     ", perm_mode_long((uint8_t)m));
        it[m] = item(l, perm_stage_set, w * 4 + m, s_ps_m[w] == m ? C_BLUE : C_INK);
    }
    it[3] = item("Back", perm_sharing_menu);
    sheet_open(ttl[w], why[w], it, 4);
}
static void perm_adv_toggle(int) { s_ps_m[3] = s_ps_m[3] ? 0 : 1; perm_sharing_menu(0); }
static void perm_sharing_close(int) { s_ps_staged = false; }
static void perm_sharing_yes(int)
{
    s_ps_staged = false;
    if (!ble_transport_set_sharing(s_ps_m[0], s_ps_m[1], s_ps_m[2], s_ps_m[3])) { flash("Not sent: radio offline or settings not read"); return; }
    ESP_LOGI("perms", "user set sharing: telemetry %u, location %u, environment %u, advert location %u", s_ps_m[0], s_ps_m[1], s_ps_m[2], s_ps_m[3]);
    flash("Saving on your radio...");
    perm_watch(2, 8);
}
static void perm_sharing_confirm(int)
{
    self_info_t self;
    if (!perm_read_self(&self)) return;
    const uint8_t cur[4] = { self.tel_base, self.tel_loc, self.tel_env, self.adv_loc };
    static const char* const nm[3] = { "Telemetry", "Location", "Environment" };
    static char b[400];
    int o = snprintf(b, sizeof(b), "Writes to your own radio (set other params). Nothing is sent over the mesh.\n");
    for (int w = 0; w < 3; ++w)
        if (cur[w] != s_ps_m[w] && o < (int)sizeof(b))
            o += snprintf(b + o, sizeof(b) - o, "%s: %s -> %s\n", nm[w], perm_mode_long(cur[w]), perm_mode_long(s_ps_m[w]));
    if (cur[3] != s_ps_m[3] && o < (int)sizeof(b))
        o += snprintf(b + o, sizeof(b) - o, "Position in adverts: %s -> %s\n", cur[3] ? "share" : "none", s_ps_m[3] ? "share" : "none");
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Apply to my radio", perm_sharing_yes, 0, C_BLUE), item("Back", perm_sharing_menu) };
    sheet_open("Change sharing settings?", b, it, 2);
}
static void perm_sharing_menu(int)
{
    self_info_t self;
    if (!perm_read_self(&self)) return;
    const uint8_t cur[4] = { self.tel_base, self.tel_loc, self.tel_env, self.adv_loc };
    if (!s_ps_staged) { memcpy(s_ps_m, cur, 4); s_ps_staged = true; }
    bool changed = memcmp(s_ps_m, cur, 4) != 0;
    sheet_item_t it[6];
    int n = 0;
    char l[48];
    snprintf(l, sizeof(l), LV_SYMBOL_CHARGE "   Telemetry: %s%s", perm_mode_name(s_ps_m[0]), s_ps_m[0] != cur[0] ? " *" : "");
    it[n++] = item(l, perm_pick, 0);
    snprintf(l, sizeof(l), LV_SYMBOL_GPS "   Location: %s%s", perm_mode_name(s_ps_m[1]), s_ps_m[1] != cur[1] ? " *" : "");
    it[n++] = item(l, perm_pick, 1);
    snprintf(l, sizeof(l), LV_SYMBOL_LIST "   Environment: %s%s", perm_mode_name(s_ps_m[2]), s_ps_m[2] != cur[2] ? " *" : "");
    it[n++] = item(l, perm_pick, 2);
    snprintf(l, sizeof(l), LV_SYMBOL_WIFI "   Advert position: %s%s", s_ps_m[3] ? "share" : "none", s_ps_m[3] != cur[3] ? " *" : "");
    it[n++] = item(l, perm_adv_toggle);
    if (changed) it[n++] = item(LV_SYMBOL_OK "   Save to my radio...", perm_sharing_confirm, 0, C_BLUE);
    it[n++] = item(changed ? "Discard changes" : "Close", perm_sharing_close);
    static char b[360];
    snprintf(b, sizeof(b), "Who may read your radio when they send a telemetry request. On the radio now: Telemetry %s, Location %s, "
             "Environment %s; adverts %s position.%s\n\"Allow flagged\" = only contacts you allow (contact menu > Permissions).",
             perm_mode_name(cur[0]), perm_mode_name(cur[1]), perm_mode_name(cur[2]), cur[3] ? "include your" : "carry no",
             changed ? " * = not saved yet." : "");
    sheet_open("Telemetry & location sharing", b, it, n);
}

/* per contact */
static uint8_t s_pc_key[32];
static char    s_pc_name[MC_NAME_LEN];
static uint8_t s_pc_flags, s_pc_orig;
static void perm_contact_sheet(int);
static void perm_toggle(int bit)
{
    s_pc_flags ^= (uint8_t)bit;
    if ((bit & (MC_CF_TLOC | MC_CF_TENV)) && (s_pc_flags & bit)) s_pc_flags |= MC_CF_TBASE; /* needs base to be answered */
    if (bit == MC_CF_TBASE && !(s_pc_flags & MC_CF_TBASE)) s_pc_flags &= (uint8_t)~(MC_CF_TLOC | MC_CF_TENV);
    perm_contact_sheet(0);
}
static void perm_contact_yes(int)
{
    if (!ble_transport_set_contact_flags(s_pc_key, MC_CF_PERMS, s_pc_flags)) { flash("Not sent: radio offline"); return; }
    ESP_LOGI("perms", "user set %s: telemetry %d, location %d, environment %d", s_pc_name, !!(s_pc_flags & MC_CF_TBASE),
             !!(s_pc_flags & MC_CF_TLOC), !!(s_pc_flags & MC_CF_TENV));
    s_pc_orig = s_pc_flags;
    flash("Saving on your radio...");
    perm_watch(1, 12);
}
static void perm_contact_confirm(int)
{
    static char b[300];
    snprintf(b, sizeof(b), "%.31s: Telemetry %s, Location %s, Environment %s.\nWritten to this contact on your own radio "
             "(contact flags; path, name and position are kept). Nothing is sent over the mesh.", s_pc_name,
             (s_pc_flags & MC_CF_TBASE) ? "allowed" : "off", (s_pc_flags & MC_CF_TLOC) ? "allowed" : "off",
             (s_pc_flags & MC_CF_TENV) ? "allowed" : "off");
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Save on my radio", perm_contact_yes, 0, C_BLUE), item("Back", perm_contact_sheet) };
    sheet_open("Save permissions?", b, it, 2);
}
static void perm_flagged_yes(int)
{
    self_info_t self;
    if (!perm_read_self(&self)) return;
    s_ps_staged = false;
    if (!ble_transport_set_sharing(1, 1, 1, self.adv_loc)) { flash("Not sent: radio offline"); return; }
    ESP_LOGI("perms", "user switched radio to allow flagged contacts (was %u/%u/%u)", self.tel_base, self.tel_loc, self.tel_env);
    flash("Saving on your radio...");
    perm_watch(2, 8);
}
static void perm_flagged_confirm(int)
{
    self_info_t self;
    if (!perm_read_self(&self)) return;
    const uint8_t cur[3] = { self.tel_base, self.tel_loc, self.tel_env };
    static const char* const nm[3] = { "Telemetry", "Location", "Environment" };
    static char b[420];
    int o = snprintf(b, sizeof(b), "Your radio then answers only contacts you allow (each contact's Permissions). Nothing is sent over the mesh.\n");
    for (int w = 0; w < 3; ++w) {
        if (cur[w] == 1 || o >= (int)sizeof(b)) continue;
        o += snprintf(b + o, sizeof(b) - o, "%s: %s -> Allow flagged contacts%s\n", nm[w], perm_mode_long(cur[w]),
                      cur[w] == 2 ? " (others lose access)" : "");
    }
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Switch my radio", perm_flagged_yes, 0, C_BLUE), item("Back", perm_contact_sheet) };
    sheet_open("Switch radio to Allow flagged contacts?", b, it, 2);
}
static void perm_contact_sheet(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    const self_info_t& self = snap.self;
    sheet_item_t it[7];
    int n = 0;
    char l[48];
    snprintf(l, sizeof(l), "%s   Telemetry (battery): %s", (s_pc_flags & MC_CF_TBASE) ? LV_SYMBOL_OK : LV_SYMBOL_CLOSE, (s_pc_flags & MC_CF_TBASE) ? "on" : "off");
    it[n++] = item(l, perm_toggle, MC_CF_TBASE, (s_pc_flags & MC_CF_TBASE) ? C_BLUE : C_INK);
    snprintf(l, sizeof(l), "%s   Location: %s", (s_pc_flags & MC_CF_TLOC) ? LV_SYMBOL_OK : LV_SYMBOL_CLOSE, (s_pc_flags & MC_CF_TLOC) ? "on" : "off");
    it[n++] = item(l, perm_toggle, MC_CF_TLOC, (s_pc_flags & MC_CF_TLOC) ? C_BLUE : C_INK);
    snprintf(l, sizeof(l), "%s   Environment: %s", (s_pc_flags & MC_CF_TENV) ? LV_SYMBOL_OK : LV_SYMBOL_CLOSE, (s_pc_flags & MC_CF_TENV) ? "on" : "off");
    it[n++] = item(l, perm_toggle, MC_CF_TENV, (s_pc_flags & MC_CF_TENV) ? C_BLUE : C_INK);
    bool all_flagged = self.other_have && self.tel_base == 1 && self.tel_loc == 1 && self.tel_env == 1;
    if (self.other_have && !all_flagged) it[n++] = item(LV_SYMBOL_SETTINGS "   Switch radio to Allow flagged", perm_flagged_confirm, 0, C_BLUE);
    if (s_pc_flags != s_pc_orig) it[n++] = item(LV_SYMBOL_OK "   Save...", perm_contact_confirm, 0, C_BLUE);
    it[n++] = item(LV_SYMBOL_SETTINGS "   Radio-wide sharing...", perm_sharing_menu);
    it[n++] = item(s_pc_flags != s_pc_orig ? "Discard" : "Close", nullptr);
    static char b[460];
    int o = snprintf(b, sizeof(b), "What %.31s may read from your radio when they request telemetry. Location and environment "
                     "need Telemetry too.", s_pc_name);
    if (!self.other_have) o += snprintf(b + o, sizeof(b) - o, "\nRadio-wide modes not read yet.");
    else {
        static const char* const nm[3] = { "Telemetry", "Location", "Environment" };
        const uint8_t md[3] = { self.tel_base, self.tel_loc, self.tel_env };
        for (int w = 0; w < 3 && o < (int)sizeof(b); ++w) {
            if (md[w] == 0) o += snprintf(b + o, sizeof(b) - o, "\n%s is Deny on your radio: nobody gets it, this toggle has no effect.", nm[w]);
            else if (md[w] == 2) o += snprintf(b + o, sizeof(b) - o, "\n%s is Allow all on your radio: everyone gets it, this toggle has no effect.", nm[w]);
        }
        if (all_flagged && o < (int)sizeof(b)) o += snprintf(b + o, sizeof(b) - o, "\nYour radio uses these per-contact settings (Allow flagged contacts).");
    }
    if (s_pc_flags != s_pc_orig && o < (int)sizeof(b)) snprintf(b + o, sizeof(b) - o, "\nChanged - tap Save to write it.");
    static char t[64];
    snprintf(t, sizeof(t), "Permissions: %.31s", s_pc_name);
    sheet_open(t, b, it, n);
}
static void perm_contact_open(const uint8_t key[32])
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = find_contact(&snap, key);
    if (ci < 0) { toast("Not a contact", "Permissions are stored per contact on your radio."); return; }
    memcpy(s_pc_key, key, 32);
    snprintf(s_pc_name, sizeof(s_pc_name), "%s", snap.contacts[ci].name);
    s_pc_orig = s_pc_flags = snap.contacts[ci].flags & MC_CF_PERMS;
    perm_contact_sheet(0);
}
static void act_perms(int) { perm_contact_open(s_menu_key); }
