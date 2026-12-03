// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * ui_pages.inc - long-press / kebab menus and detail pages that follow the
 * MeshCore phone app: message actions, contact path tools, remote admin for
 * repeaters / rooms / sensors, channel info + QR, and "my radio" settings.
 * Included once from ui_shell.cpp (uses its static helpers).
 */

/* ---------- small helpers ---------- */

static lv_obj_t* s_flash;
static lv_timer_t* s_flash_tm;
static void flash_del_cb(lv_timer_t*)
{
    if (s_flash) { lv_obj_delete(s_flash); s_flash = nullptr; }
    s_flash_tm = nullptr; /* one-shot timer, LVGL deletes it */
}
/* Short message at the top of the screen that goes away by itself. */
static void flash(const char* t)
{
    if (s_flash) { lv_obj_delete(s_flash); s_flash = nullptr; }
    s_flash = box(lv_screen_active(), C_NAVY);
    lv_obj_add_flag(s_flash, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(s_flash, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(s_flash, 20, 0);
    lv_obj_set_style_pad_hor(s_flash, 20, 0);
    lv_obj_set_style_pad_ver(s_flash, 10, 0);
    label(s_flash, t, FONT_BODY, 0xFFFFFF);
    int y = M_HUD_H + 8;
    if (s_appbar && !lv_obj_has_flag(s_appbar, LV_OBJ_FLAG_HIDDEN)) y += M_APPBAR_H;
    lv_obj_align(s_flash, LV_ALIGN_TOP_MID, 0, y);
    lv_obj_remove_flag(s_flash, LV_OBJ_FLAG_CLICKABLE);
    if (s_flash_tm) lv_timer_reset(s_flash_tm);
    else {
        s_flash_tm = lv_timer_create(flash_del_cb, 1800, nullptr);
        lv_timer_set_repeat_count(s_flash_tm, 1);
    }
}

static lv_obj_t* kv(const char* k, const char* v, uint32_t vcol = C_INK)
{
    lv_obj_t* r = box(s_list, C_BG);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_ver(r, 8, 0);
    lv_obj_set_style_pad_hor(r, 8, 0);
    lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r, lv_color_hex(C_LINE), 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* a = label(r, k, FONT_META, C_MID);
    lv_label_set_long_mode(a, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(a, 360);
    lv_obj_t* b = label(r, v, FONT_ROW, vcol);
    lv_obj_set_style_text_align(b, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
    lv_obj_set_flex_grow(b, 1);
    return r;
}

static lv_obj_t* btn_row(void)
{
    lv_obj_t* row = box(s_list, C_BG);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_ver(row, 12, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(row, 10, 0);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return row;
}

static lv_obj_t* pill_btn(lv_obj_t* row, const char* t, lv_event_cb_t cb, intptr_t ud, bool primary = false,
                          uint32_t fg = C_INK, int w = 260)
{
    lv_obj_t* b = make_btn(row, t, w, 72, primary ? C_BLUE : C_SURF, primary ? 0xFFFFFF : fg, cb, (void*)ud);
    /* grows with its text (min w): long captions like "Every 5 min: off" are not cut */
    lv_obj_set_width(b, LV_SIZE_CONTENT);
    lv_obj_set_style_min_width(b, w, 0);
    lv_obj_set_style_max_width(b, LV_PCT(100), 0);
    lv_obj_set_style_pad_hor(b, 18, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_radius(b, 28, 0);
    return b;
}

static void wrap_note(const char* t, uint32_t col = C_MID)
{
    lv_obj_t* l = label(s_list, t, FONT_META, col);
    lv_obj_set_width(l, LV_PCT(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_pad_all(l, 10, 0);
}

static void fmt_secs(uint32_t s, char* out, size_t n)
{
    if (s >= 86400) snprintf(out, n, "%lud %luh %lum", (unsigned long)(s / 86400), (unsigned long)(s % 86400 / 3600), (unsigned long)(s % 3600 / 60));
    else if (s >= 3600) snprintf(out, n, "%luh %lum", (unsigned long)(s / 3600), (unsigned long)(s % 3600 / 60));
    else if (s >= 60) snprintf(out, n, "%lum %lus", (unsigned long)(s / 60), (unsigned long)(s % 60));
    else snprintf(out, n, "%lus", (unsigned long)s);
}

static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

/* Name of the contact whose key starts with these bytes ("?" if several). */
static void hop_name(const app_snapshot_t* s, const uint8_t* pre, int n, char* out, size_t cap)
{
    int hits = 0;
    for (int i = 0; i < s->n_contacts; ++i)
        if (memcmp(s->contacts[i].pubkey, pre, (size_t)n) == 0) {
            if (!hits) snprintf(out, cap, "%s", s->contacts[i].name);
            hits++;
        }
    if (s->self.have_key && memcmp(s->self.pubkey, pre, (size_t)n) == 0) { snprintf(out, cap, "You"); return; }
    if (!hits) {
        bool amb = false;
        if (route_cache_name(pre, n, out, (uint32_t)cap, &amb)) {
            if (amb && strlen(out) + 3 < cap) { size_t l = strlen(out); out[l] = ' '; out[l+1] = '?'; out[l+2] = 0; }
        } else {
            int k = 0;
            for (int i = 0; i < n && k + 3 < (int)cap; ++i) k += snprintf(out + k, cap - k, "%02x", pre[i]);
        }
    } else if (hits > 1) {
        size_t l = strlen(out);
        if (l + 3 < cap) { out[l] = ' '; out[l + 1] = '?'; out[l + 2] = 0; }
    }
}

/* ---------- local prefs: mute, saved passwords ---------- */

#define MAX_MUTE 64
static uint8_t  s_mute[MAX_MUTE][6];
static int      s_n_mute;
static uint32_t s_mute_ch[MC_MAX_CHANNELS + 8];
static int      s_n_mute_ch;

static uint32_t name_hash(const char* n) { return fnv(2166136261u, n, strlen(n)); }

static void mute_load(void)
{
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof(s_mute);
    if (nvs_get_blob(h, "mute", s_mute, &n) == ESP_OK) s_n_mute = (int)(n / 6);
    n = sizeof(s_mute_ch);
    if (nvs_get_blob(h, "mutec", s_mute_ch, &n) == ESP_OK) s_n_mute_ch = (int)(n / 4);
    nvs_close(h);
}

static void mute_save(void)
{
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READWRITE, &h) != ESP_OK) return;
    if (s_n_mute) nvs_set_blob(h, "mute", s_mute, 6 * (size_t)s_n_mute); else nvs_erase_key(h, "mute");
    if (s_n_mute_ch) nvs_set_blob(h, "mutec", s_mute_ch, 4 * (size_t)s_n_mute_ch); else nvs_erase_key(h, "mutec");
    nvs_commit(h);
    nvs_close(h);
}

static bool is_muted(const uint8_t* k)
{
    for (int i = 0; i < s_n_mute; ++i) if (memcmp(s_mute[i], k, 6) == 0) return true;
    return false;
}

static bool chan_muted(const char* name)
{
    if (!name || !name[0]) return false;
    uint32_t h = name_hash(name);
    for (int i = 0; i < s_n_mute_ch; ++i) if (s_mute_ch[i] == h) return true;
    return false;
}

static void toggle_mute(const uint8_t* k)
{
    for (int i = 0; i < s_n_mute; ++i)
        if (memcmp(s_mute[i], k, 6) == 0) {
            memmove(s_mute[i], s_mute[i + 1], 6 * (size_t)(s_n_mute - i - 1));
            s_n_mute--;
            mute_save();
            return;
        }
    if (s_n_mute < MAX_MUTE) memcpy(s_mute[s_n_mute++], k, 6);
    mute_save();
}

static void toggle_mute_ch(const char* name)
{
    uint32_t h = name_hash(name);
    for (int i = 0; i < s_n_mute_ch; ++i)
        if (s_mute_ch[i] == h) {
            memmove(&s_mute_ch[i], &s_mute_ch[i + 1], 4 * (size_t)(s_n_mute_ch - i - 1));
            s_n_mute_ch--;
            mute_save();
            return;
        }
    if (s_n_mute_ch < (int)(sizeof(s_mute_ch) / 4)) s_mute_ch[s_n_mute_ch++] = h;
    mute_save();
}

/* Saved remote passwords: only when the user ticks "Save". Never logged. */
static void pw_key(const uint8_t* k, char* out) { snprintf(out, 13, "%02x%02x%02x%02x%02x%02x", k[0], k[1], k[2], k[3], k[4], k[5]); }
static bool pw_get(const uint8_t* k, char* out, size_t cap)
{
    nvs_handle_t h;
    if (nvs_open("mcpw", NVS_READONLY, &h) != ESP_OK) return false;
    char key[13];
    pw_key(k, key);
    size_t n = cap;
    bool ok = nvs_get_str(h, key, out, &n) == ESP_OK;
    nvs_close(h);
    return ok;
}
static void pw_set(const uint8_t* k, const char* pw)
{
    nvs_handle_t h;
    if (nvs_open("mcpw", NVS_READWRITE, &h) != ESP_OK) return;
    char key[13];
    pw_key(k, key);
    if (pw) nvs_set_str(h, key, pw); else nvs_erase_key(h, key);
    nvs_commit(h);
    nvs_close(h);
}
static bool pw_saved(const uint8_t* k) { char t[24]; bool r = pw_get(k, t, sizeof(t)); memset(t, 0, sizeof(t)); return r; }

/* Logins this session (the radio forgets them on reboot too). */
typedef struct { uint8_t k[6]; bool admin; uint8_t perms; uint32_t ts; int32_t clock_diff; } login_t;
static login_t s_login[16];
static int     s_n_login;
static login_t* login_find(const uint8_t* k)
{
    for (int i = 0; i < s_n_login; ++i) if (memcmp(s_login[i].k, k, 6) == 0) return &s_login[i];
    return nullptr;
}

/* ---------- clipboard ---------- */
static char s_clip[MC_TEXT_LEN];

static void compose_paste_cb(lv_event_t*)
{
    if (!s_clip[0] || s_compose_mode == 2) return;
    lv_textarea_add_text(s_compose, s_clip);
    update_counter();
    flash("Pasted");
}

/* ---------- pages (generic detail screen drawn in the list) ---------- */

enum { P_HUB = 0, P_STATUS, P_TELEM, P_NEIGH, P_TRACE, P_PATH, P_LOGIN, P_CONSOLE, P_CHAN, P_AVG, P_HIST, P_MSG_ROUTE };
static int      s_page = P_HUB;
static int      s_page_from = V_CONTACTS; /* where Back goes from the hub / top page */
static bool     s_page_sub;               /* opened from the hub: Back returns there */
static uint8_t  s_page_key[32];
static uint8_t  s_page_chan;
static uint32_t s_page_req;               /* request shown on this page */
static int64_t  s_page_t0;
static bool     s_pw_save;                /* "save password" ticked */
static char     s_cli_next[2][48];        /* follow-up CLI commands (set lat, then lon) */

static bool page_input(void) { return s_view == V_PAGE && (s_page == P_CONSOLE || s_page == P_LOGIN); }

static void compose_setup(void)
{
    int mode = page_input() ? (s_page == P_LOGIN ? 2 : 1) : 0;
    if (mode == s_compose_mode) return;
    lv_textarea_set_text(s_compose, ""); /* never carry a password or command into the chat box */
    s_compose_mode = mode;
    lv_textarea_set_password_mode(s_compose, mode == 2);
    lv_textarea_set_placeholder_text(s_compose, mode == 2 ? "Password" : mode == 1 ? "Type a command, e.g. ver" : "Send a message...");
    lv_textarea_set_max_length(s_compose, compose_max());
    update_counter();
}

static int page_contact(const app_snapshot_t* s) { return find_contact(s, s_page_key); }

static void open_page(int page, const uint8_t* key, bool sub)
{
    if (s_view != V_PAGE) s_page_from = s_view == V_CHAT ? V_CHAT : s_view == V_DEVICE ? V_DEVICE : s_view == V_SETTINGS ? V_SETTINGS : s_tab;
    s_page = page;
    s_page_sub = sub;
    if (key) memcpy(s_page_key, key, 32);
    go(V_PAGE);
}

static void page_back(void)
{
    if (s_page_sub && s_page != P_HUB) { s_page = P_HUB; s_page_sub = false; go(V_PAGE); return; }
    go(s_page_from);
}

static void page_request(int kind, const void* arg, int len)
{
    s_page_req = ble_transport_request((uint8_t)kind, s_page_key, arg, len);
    s_page_t0 = esp_timer_get_time();
    if (!s_page_req) flash("Not connected to a radio");
    mark();
}

static void start_trace(void);
static void act_page_status(int)   { page_request(RQ_STATUS, nullptr, 0); }
static void act_page_telem(int)    { page_request(RQ_TELEMETRY, nullptr, 0); }
static void act_page_neigh(int)    { page_request(RQ_NEIGHBOURS, nullptr, 0); }
static void act_page_discover(int) { page_request(RQ_DISCOVER, nullptr, 0); }

/* Opens a page and starts its request straight away. */
static void run_page(int page, const uint8_t* key, bool sub)
{
    open_page(page, key, sub);
    switch (page) {
    case P_STATUS: act_page_status(0); break;
    case P_TELEM: act_page_telem(0); break;
    case P_NEIGH: act_page_neigh(0); break;
    case P_TRACE: start_trace(); break;
    default: s_page_req = 0; break;
    }
}

static void page_btn_cb(lv_event_t* e)
{
    int a = (int)(intptr_t)lv_event_get_user_data(e);
    switch (a) {
    case 1: act_page_status(0); break;
    case 2: act_page_telem(0); break;
    case 3: act_page_neigh(0); break;
    case 4: start_trace(); break;
    case 5: act_page_discover(0); break;
    default: break;
    }
}

/* Shows the request's progress. Returns the request when it has a reply. */
static const mc_req_t* req_block(const mc_req_t* r, const char* what)
{
    if (!s_page_req || r->id != s_page_req) return nullptr;
    char t[140];
    int secs = (int)((esp_timer_get_time() - s_page_t0) / 1000000);
    switch (r->state) {
    case RS_QUEUED:
        snprintf(t, sizeof(t), "Sending %s request...", what);
        wrap_note(t);
        return nullptr;
    case RS_WAITING:
        snprintf(t, sizeof(t), "Waiting for reply... %ds  (sent %s, radio expects about %lus)", secs,
                 r->flood ? "by flood" : "direct", (unsigned long)((r->est_ms + 999) / 1000));
        wrap_note(t);
        return nullptr;
    case RS_TIMEOUT:
        snprintf(t, sizeof(t), "No reply after %ds. It may be out of range, or need you to log in first.", secs);
        wrap_note(t, C_RED);
        return nullptr;
    case RS_FAILED:
        if (r->kind == RQ_LOGIN && r->len) snprintf(t, sizeof(t), "Login refused: wrong password?");
        else if (r->err == 2) snprintf(t, sizeof(t), "The radio does not know this contact.");
        else snprintf(t, sizeof(t), "The radio could not send this request.");
        wrap_note(t, C_RED);
        return nullptr;
    case RS_DONE:
        snprintf(t, sizeof(t), "Reply in %.1fs  (%s)", r->rtt_ms / 1000.0, r->flood ? "by flood" : "direct");
        wrap_note(t, C_GREEN);
        return r;
    default: return nullptr;
    }
}

/* ---- Cayenne LPP (telemetry) ---- */
static int lpp_size(uint8_t t)
{
    switch (t) {
    case 0: case 1: case 102: case 104: case 120: case 142: return 1;
    case 2: case 3: case 101: case 103: case 115: case 116: case 117: case 121: case 125: case 128: case 132: return 2;
    case 135: return 3;
    case 100: case 118: case 130: case 131: case 133: return 4;
    case 113: case 134: return 6;
    case 136: return 9;
    default: return -1;
    }
}
static int32_t be_s(const uint8_t* p, int n)
{
    int32_t v = 0;
    for (int i = 0; i < n; ++i) v = (int32_t)(((uint32_t)v << 8) | p[i]);
    if (n < 4 && (p[0] & 0x80)) v -= (int32_t)1 << (8 * n);
    return v;
}
static uint32_t be_u(const uint8_t* p, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) v = (v << 8) | p[i];
    return v;
}

#include "ui_charts.inc"

static int32_t s_tel_lat, s_tel_lon; /* GPS in the last remote telemetry */
static bool    s_tel_has_gps;

static void lpp_show(const app_snapshot_t* me, const uint8_t* p, int n)
{
    int i = 0, shown = 0;
    s_tel_has_gps = false;
    /* Position first, in its own block, so it is easy to spot. */
    for (int j = 0; j + 2 <= n;) {
        int sz = lpp_size(p[j + 1]);
        if (sz < 0 || j + 2 + sz > n) break;
        if (p[j + 1] == 136) {
            const uint8_t* v = p + j + 2;
            double la = be_s(v, 3) / 10000.0, lo = be_s(v + 3, 3) / 10000.0, al = be_s(v + 6, 3) / 100.0;
            section("POSITION");
            if (la == 0 && lo == 0) { wrap_note("The node has GPS but no fix yet.", C_RED); break; }
            char t[80];
            snprintf(t, sizeof(t), "%.5f, %.5f", la, lo);
            kv("Where", t, C_BLUE);
            snprintf(t, sizeof(t), "%.0f m", al);
            kv("Height", t);
            double ml, mo;
            if (my_position(me, &ml, &mo)) {
                double km = dist_km(ml, mo, la, lo);
                if (km < 1) snprintf(t, sizeof(t), "%.0f m %s of you", km * 1000, compass(ml, mo, la, lo));
                else snprintf(t, sizeof(t), "%.1f km %s of you", km, compass(ml, mo, la, lo));
                kv("Distance", t);
            }
            wrap_note("Accurate to about 10 m. Its pin on the map moves to here.");
            break;
        }
        j += 2 + sz;
    }
    section("READINGS");
    while (i + 2 <= n) {
        uint8_t ch = p[i], ty = p[i + 1];
        int sz = lpp_size(ty);
        if (sz < 0 || i + 2 + sz > n) break;
        const uint8_t* v = p + i + 2;
        char k[40], val[64];
        const char* nm = "Value";
        switch (ty) {
        case 0: nm = "Digital in"; snprintf(val, sizeof(val), "%u", v[0]); break;
        case 1: nm = "Digital out"; snprintf(val, sizeof(val), "%u", v[0]); break;
        case 2: nm = "Analog in"; snprintf(val, sizeof(val), "%.2f", be_s(v, 2) / 100.0); break;
        case 3: nm = "Analog out"; snprintf(val, sizeof(val), "%.2f", be_s(v, 2) / 100.0); break;
        case 100: snprintf(val, sizeof(val), "%lu", (unsigned long)be_u(v, 4)); break;
        case 101: nm = "Light"; snprintf(val, sizeof(val), "%lu lux", (unsigned long)be_u(v, 2)); break;
        case 102: nm = "Presence"; snprintf(val, sizeof(val), "%s", v[0] ? "yes" : "no"); break;
        case 103: nm = "Temperature"; snprintf(val, sizeof(val), "%.1f C", be_s(v, 2) / 10.0); break;
        case 104: nm = "Humidity"; snprintf(val, sizeof(val), "%.1f %%", v[0] / 2.0); break;
        case 113: nm = "Motion"; snprintf(val, sizeof(val), "%.2f %.2f %.2f g", be_s(v, 2) / 1000.0, be_s(v + 2, 2) / 1000.0, be_s(v + 4, 2) / 1000.0); break;
        case 115: nm = "Pressure"; snprintf(val, sizeof(val), "%.1f hPa", be_u(v, 2) / 10.0); break;
        case 116: nm = "Voltage"; snprintf(val, sizeof(val), "%.2f V", be_u(v, 2) / 100.0); break;
        case 117: nm = "Current"; snprintf(val, sizeof(val), "%.3f A", be_u(v, 2) / 1000.0); break;
        case 118: nm = "Frequency"; snprintf(val, sizeof(val), "%lu Hz", (unsigned long)be_u(v, 4)); break;
        case 120: nm = "Percent"; snprintf(val, sizeof(val), "%u %%", v[0]); break;
        case 121: nm = "Altitude"; snprintf(val, sizeof(val), "%ld m", (long)be_s(v, 2)); break;
        case 125: nm = "Gas level"; snprintf(val, sizeof(val), "%lu ppm", (unsigned long)be_u(v, 2)); break;
        case 128: nm = "Power"; snprintf(val, sizeof(val), "%lu W", (unsigned long)be_u(v, 2)); break;
        case 130: nm = "Distance"; snprintf(val, sizeof(val), "%.3f m", be_u(v, 4) / 1000.0); break;
        case 131: nm = "Energy"; snprintf(val, sizeof(val), "%.3f kWh", be_u(v, 4) / 1000.0); break;
        case 132: nm = "Direction"; snprintf(val, sizeof(val), "%lu deg", (unsigned long)be_u(v, 2)); break;
        case 133: { nm = "Time"; char tb[24]; fmt_time(be_u(v, 4), tb, sizeof(tb)); snprintf(val, sizeof(val), "%s", tb); break; }
        case 134: nm = "Rotation"; snprintf(val, sizeof(val), "%.2f %.2f %.2f", be_s(v, 2) / 100.0, be_s(v + 2, 2) / 100.0, be_s(v + 4, 2) / 100.0); break;
        case 135: nm = "Colour"; snprintf(val, sizeof(val), "#%02x%02x%02x", v[0], v[1], v[2]); break;
        case 136: {
            double la = be_s(v, 3) / 10000.0, lo = be_s(v + 3, 3) / 10000.0;
            s_tel_lat = (int32_t)(la * 1e6); s_tel_lon = (int32_t)(lo * 1e6); s_tel_has_gps = la != 0 || lo != 0;
            i += 2 + sz;
            continue; /* shown in the position block above */
        }
        case 142: nm = "Switch"; snprintf(val, sizeof(val), "%s", v[0] ? "on" : "off"); break;
        default: snprintf(val, sizeof(val), "-"); break;
        }
        if (ch == 1 && ty == 116) nm = "Battery";
        snprintf(k, sizeof(k), "%s (%u)", nm, ch);
        kv(k, val);
        shown++;
        i += 2 + sz;
    }
    if (!shown && !s_tel_has_gps) wrap_note("The reply had no readings. It may only share telemetry after you log in.");
}

/* ---- request result renderers ---- */

static void show_status(const app_snapshot_t* s, const mc_req_t* r)
{
    int ci = page_contact(s);
    bool room = ci >= 0 && s->contacts[ci].type == MC_ADV_ROOM;
    const uint8_t* d = r->data + 8;
    int n = (int)r->len - 8;
    if (n < 52) { wrap_note("Status reply was too short to read."); return; }
    char v[64];
    uint16_t mv = rd16(d);
    snprintf(v, sizeof(v), "%.2f V (%d%%)", mv / 1000.0, batt_pct(mv) < 0 ? 0 : batt_pct(mv)); kv("Battery", v);
    fmt_secs(rd32(d + 20), v, sizeof(v)); kv("Up time", v);
    snprintf(v, sizeof(v), "%u", rd16(d + 2)); kv("Waiting to send", v);
    snprintf(v, sizeof(v), "%d dBm", (int16_t)rd16(d + 4)); kv("Noise floor", v);
    snprintf(v, sizeof(v), "%d dBm  /  %.1f dB", (int16_t)rd16(d + 6), (int16_t)rd16(d + 42) / 4.0); kv("Last signal / SNR", v);
    snprintf(v, sizeof(v), "%lu  (flood %lu, direct %lu)", (unsigned long)rd32(d + 8), (unsigned long)rd32(d + 32), (unsigned long)rd32(d + 36)); kv("Packets heard", v);
    snprintf(v, sizeof(v), "%lu  (flood %lu, direct %lu)", (unsigned long)rd32(d + 12), (unsigned long)rd32(d + 24), (unsigned long)rd32(d + 28)); kv("Packets sent", v);
    fmt_secs(rd32(d + 16), v, sizeof(v)); kv("Time sending", v);
    snprintf(v, sizeof(v), "%u direct, %u flood", rd16(d + 44), rd16(d + 46)); kv("Duplicates", v);
    snprintf(v, sizeof(v), "%u", rd16(d + 40)); kv("Error events", v);
    if (room) {
        if (n >= 52) { snprintf(v, sizeof(v), "%u", rd16(d + 48)); kv("Posts", v); snprintf(v, sizeof(v), "%u", rd16(d + 50)); kv("Posts pushed", v); }
    } else if (n >= 56) {
        fmt_secs(rd32(d + 48), v, sizeof(v)); kv("Time receiving", v);
        snprintf(v, sizeof(v), "%lu", (unsigned long)rd32(d + 52)); kv("Receive errors", v);
    }
}

static void show_neigh(const app_snapshot_t* s, const mc_req_t* r)
{
    const uint8_t* d = r->data + 6; /* after code, reserved, tag */
    int n = (int)r->len - 6;
    if (n < 4) { wrap_note("Reply was too short to read."); return; }
    int total = (int16_t)rd16(d), cnt = (int16_t)rd16(d + 2);
    char t[64];
    snprintf(t, sizeof(t), "%d HEARD DIRECTLY%s", total, cnt < total ? " (strongest shown)" : "");
    section(t);
    const uint8_t* e = d + 4;
    for (int i = 0; i < cnt && (e + 9) <= d + n; ++i, e += 9) {
        char nm[48], v[48], ago[24];
        hop_name(s, e, 4, nm, sizeof(nm));
        fmt_secs(rd32(e + 4), ago, sizeof(ago));
        snprintf(v, sizeof(v), "SNR %.1f dB  -  %s ago", (int8_t)e[8] / 4.0, ago);
        kv(nm, v, (int8_t)e[8] >= 0 ? C_GREEN : C_INK);
    }
    if (!cnt) wrap_note("This repeater has not heard any other repeaters directly.");
}

static uint8_t s_trace_path[64];
static int     s_trace_n;

static void start_trace(void)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = page_contact(&snap);
    if (ci < 0) return;
    const contact_t* c = &snap.contacts[ci];
    if (c->path_len < 0) { s_page_req = 0; s_trace_n = -1; mark(); return; }
    int hs = c->hash_sz ? c->hash_sz : 1, n = 0;
    int hops = c->path_len;
    if (hops * hs > 16) hops = 16 / hs;
    for (int h = 0; h < hops; ++h) s_trace_path[n++] = c->path[h * hs]; /* 1-byte hop hashes */
    s_trace_path[n++] = c->pubkey[0];
    for (int h = hops - 1; h >= 0; --h) s_trace_path[n++] = c->path[h * hs];
    s_trace_n = n;
    page_request(RQ_TRACE, s_trace_path, n);
}

static void show_trace(const app_snapshot_t* s, const mc_req_t* r)
{
    const uint8_t* d = r->data;
    if (r->len < 12) return;
    int plen = d[2], sz = d[3] & 3;
    const uint8_t* hashes = d + 12;
    const uint8_t* snrs = hashes + plen;
    int nsnr = plen >> sz;
    if (12 + plen + nsnr + 1 > (int)r->len) { wrap_note("Trace reply was too short to read."); return; }
    section("SIGNAL AT EACH HOP");
    char from[48] = "You", to[48], k[100], v[32];
    for (int i = 0; i <= nsnr; ++i) {
        if (i < nsnr) hop_name(s, hashes + (i << sz), 1 << sz, to, sizeof(to));
        else snprintf(to, sizeof(to), "You");
        int8_t q = (int8_t)snrs[i];
        snprintf(k, sizeof(k), "%.18s " LV_SYMBOL_RIGHT " %.18s", from, to);
        snprintf(v, sizeof(v), "SNR %.1f dB", q / 4.0);
        kv(k, v, q >= 0 ? C_GREEN : C_INK);
        snprintf(from, sizeof(from), "%s", to);
    }
}

/* path byte: low 6 bits hop count, top 2 bits bytes-per-hop - 1 */
static void path_text(uint8_t pl, const uint8_t* p, char* out, size_t cap)
{
    int hops = pl & 63, hs = (pl >> 6) + 1;
    if (hops == 0) { snprintf(out, cap, "Direct (no hops)"); return; }
    int k = snprintf(out, cap, "%d hop%s:", hops, hops == 1 ? "" : "s");
    for (int h = 0; h < hops && k + 4 < (int)cap; ++h) {
        k += snprintf(out + k, cap - k, " ");
        for (int b = 0; b < hs && k + 3 < (int)cap; ++b) k += snprintf(out + k, cap - k, "%02x", p[h * hs + b]);
    }
}

static uint8_t s_found_pl, s_found_path[64];
static int     s_found_bytes;
static void use_path_yes(int)
{
    ble_transport_set_contact_path(s_page_key, s_found_pl, s_found_path, s_found_bytes);
    flash("Path saved on the radio");
}
static void use_path_cb(lv_event_t*)
{
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Use this path", use_path_yes), item("Cancel", nullptr) };
    sheet_open("Use the found path?", "Your radio will send to this contact along this route from now on.", it, 2);
}

static void show_found(const mc_req_t* r)
{
    const uint8_t* d = r->data;
    int n = r->len;
    if (n < 9) return;
    uint8_t ol = d[8];
    int ob = (ol & 63) * ((ol >> 6) + 1);
    if (9 + ob + 1 > n) return;
    uint8_t il = d[9 + ob];
    int ib = (il & 63) * ((il >> 6) + 1);
    char t[120];
    path_text(ol, d + 9, t, sizeof(t));
    kv("Route there", t);
    if (10 + ob + ib <= n) { path_text(il, d + 10 + ob, t, sizeof(t)); kv("Route back", t); }
    s_found_pl = ol;
    s_found_bytes = ob > 64 ? 64 : ob;
    memcpy(s_found_path, d + 9, (size_t)s_found_bytes);
    pill_btn(btn_row(), LV_SYMBOL_OK "  Use this path", use_path_cb, 0, true);
}

/* ---- remote commands (console + one-tap admin) ---- */

static bool cli_read_only(const char* c)
{
    static const char* exact[] = { "ver", "board", "clock", "neighbors", "power", "region", "gps", "gps diag", "log", "powersaving", "sensor list" };
    for (size_t i = 0; i < sizeof(exact) / sizeof(exact[0]); ++i) if (strcmp(c, exact[i]) == 0) return true;
    return strncmp(c, "get ", 4) == 0 || strncmp(c, "sensor get ", 11) == 0;
}

static char s_cli_pending[MC_TEXT_LEN];
static char s_cli_then[48];  /* second command of a confirmed pair */
static void cli_send(const char* cmd)
{
    if (!cmd || !cmd[0]) return;
    s_page_req = ble_transport_request(RQ_CLI, s_page_key, cmd, (int)strlen(cmd));
    s_page_t0 = esp_timer_get_time();
    if (!s_page_req) flash("Not connected to a radio");
    mark();
}
static void cli_yes(int)
{
    snprintf(s_cli_next[0], sizeof(s_cli_next[0]), "%s", s_cli_then);
    s_cli_then[0] = 0;
    cli_send(s_cli_pending);
}

/* Confirm everything except plain read commands. "then" is sent after the
 * first command answers, as part of the same confirmed change. */
static void cli_confirm(const char* cmd, const char* why, const char* then = nullptr)
{
    snprintf(s_cli_pending, sizeof(s_cli_pending), "%s", cmd);
    snprintf(s_cli_then, sizeof(s_cli_then), "%s", then ? then : "");
    s_cli_next[0][0] = 0;
    if (cli_read_only(cmd) && !then) { cli_send(cmd); return; }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = page_contact(&snap);
    static char t[96], b[240];
    snprintf(t, sizeof(t), "Send to %s?", ci >= 0 ? snap.contacts[ci].name : "this node");
    snprintf(b, sizeof(b), "Command: %s%s%s\n%s", cmd, then ? "\nthen: " : "", then ? then : "",
             why ? why : "This can change settings on the remote node.");
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Send command", cli_yes), item("Cancel", nullptr) };
    sheet_open(t, b, it, 2);
}

/* ---- generic form overlay (radio settings, names, positions) ---- */
#define GF_MAX 5
#define GF_ROW_H 72
static lv_obj_t* s_gf_box;
static lv_obj_t* s_gf_title;
static lv_obj_t* s_gf_info;
static lv_obj_t* s_gf_row[GF_MAX];
static lv_obj_t* s_gf_lbl[GF_MAX];
static lv_obj_t* s_gf_ta[GF_MAX];
static lv_obj_t* s_gf_cur;
static int       s_gf_n;
static void (*s_gf_save)(void);
static lv_obj_t* s_gf_btn_lbl; /* "Save", or "Send" for the ack preview */
static int       s_gf_wide = -1; /* row shown as a full-width multi-line text (ack preview) */

static bool gf_open(void) { return s_gf_box && !lv_obj_has_flag(s_gf_box, LV_OBJ_FLAG_HIDDEN); }
static void gf_close(void) { if (s_gf_box) lv_obj_add_flag(s_gf_box, LV_OBJ_FLAG_HIDDEN); s_gf_cur = nullptr; }
static void gf_focus(lv_obj_t* ta)
{
    s_gf_cur = ta;
    for (int i = 0; i < GF_MAX; ++i)
        lv_obj_set_style_border_color(s_gf_ta[i], lv_color_hex(s_gf_ta[i] == ta ? C_BLUE : C_LINE), 0);
}
static void gf_focus_cb(lv_event_t* e) { gf_focus((lv_obj_t*)lv_event_get_target(e)); }
static lv_obj_t* s_gf_cancel_lbl;   /* "Cancel", or e.g. "Don't save" */
static void (*s_gf_cancel)(void);   /* called when the Cancel button is tapped */
static void gf_cancel_cb(lv_event_t*) { void (*c)(void) = s_gf_cancel; s_gf_cancel = nullptr; gf_close(); if (c) c(); }
static void gf_cancel(const char* t, void (*cb)(void)) { if (s_gf_cancel_lbl) set_lbl(s_gf_cancel_lbl, t); s_gf_cancel = cb; }
static void gf_save_cb(lv_event_t*) { if (s_gf_save) s_gf_save(); }
static const char* gf_val(int i) { return lv_textarea_get_text(s_gf_ta[i]); }
static void gf_msg(const char* t) { set_lbl(s_gf_info, t); lv_obj_set_style_text_color(s_gf_info, lv_color_hex(C_RED), 0); }

static void gf_show(const char* title, const char* info, int n, const char* const* labels, const char* const* vals, void (*save)(void))
{
    set_lbl(s_gf_title, title);
    set_lbl(s_gf_info, info ? info : " ");
    lv_obj_set_style_text_color(s_gf_info, lv_color_hex(C_MID), 0);
    s_gf_n = n;
    if (s_gf_btn_lbl) set_lbl(s_gf_btn_lbl, "Save");
    if (s_gf_cancel_lbl) set_lbl(s_gf_cancel_lbl, "Cancel");
    s_gf_cancel = nullptr;
    if (s_gf_wide >= 0) { /* back to the normal label | field row */
        lv_obj_set_height(s_gf_row[s_gf_wide], GF_ROW_H);
        lv_obj_remove_flag(s_gf_lbl[s_gf_wide], LV_OBJ_FLAG_HIDDEN);
        lv_textarea_set_one_line(s_gf_ta[s_gf_wide], true);
        lv_obj_set_size(s_gf_ta[s_gf_wide], 330, GF_ROW_H);
        lv_obj_align(s_gf_ta[s_gf_wide], LV_ALIGN_RIGHT_MID, 0, 0);
        s_gf_wide = -1;
    }
    for (int i = 0; i < GF_MAX; ++i) {
        if (i < n) {
            lv_obj_remove_flag(s_gf_row[i], LV_OBJ_FLAG_HIDDEN);
            set_lbl(s_gf_lbl[i], labels[i]);
            lv_textarea_set_password_mode(s_gf_ta[i], false); /* Wi-Fi password form turns it on */
            /* LVGL applies max_length (character count) inside set_text. The
             * default 31 is for short fields; if it is set first, a longer
             * value (the ack preview) is silently cropped, and gf_wide can
             * only restore the cropped text. Accept the value in full, then
             * put the default 31 back. set_max_length alone does not trim
             * text already in the box. */
            lv_textarea_set_max_length(s_gf_ta[i], MC_TEXT_LEN);
            lv_textarea_set_accepted_chars(s_gf_ta[i], nullptr); /* the lock PIN form limits it to digits */
            lv_textarea_set_text(s_gf_ta[i], vals && vals[i] ? vals[i] : "");
            lv_textarea_set_max_length(s_gf_ta[i], 31);
        } else lv_obj_add_flag(s_gf_row[i], LV_OBJ_FLAG_HIDDEN);
    }
    s_gf_save = save;
    gf_focus(s_gf_ta[0]);
    lv_obj_remove_flag(s_gf_box, LV_OBJ_FLAG_HIDDEN);
    if (on_live_chrome()) lv_obj_set_parent(s_gf_box, lv_layer_top());
    lv_obj_move_foreground(s_gf_box);
}

/* row i becomes one full-width, multi-line text (call after gf_show) */
static void gf_wide(int i, int maxlen)
{
    s_gf_wide = i;
    lv_obj_set_height(s_gf_row[i], GF_ROW_H * 2);
    lv_obj_add_flag(s_gf_lbl[i], LV_OBJ_FLAG_HIDDEN);
    lv_textarea_set_one_line(s_gf_ta[i], false);
    lv_obj_set_size(s_gf_ta[i], LV_PCT(100), GF_ROW_H * 2);
    lv_obj_align(s_gf_ta[i], LV_ALIGN_LEFT_MID, 0, 0);
    char keep[MC_TEXT_LEN];
    strlcpy(keep, lv_textarea_get_text(s_gf_ta[i]), sizeof(keep));
    lv_textarea_set_max_length(s_gf_ta[i], maxlen);
    lv_textarea_set_text(s_gf_ta[i], keep);
    lv_textarea_set_cursor_pos(s_gf_ta[i], LV_TEXTAREA_CURSOR_LAST);
}
static void gf_button(const char* t) { if (s_gf_btn_lbl) set_lbl(s_gf_btn_lbl, t); }

static void gf_enter(void)
{
    if (s_gf_wide >= 0) return; /* Enter never sends from the ack preview: only the Send button does */
    for (int i = 0; i < s_gf_n; ++i)
        if (s_gf_ta[i] == s_gf_cur) {
            if (i + 1 < s_gf_n) gf_focus(s_gf_ta[i + 1]);
            else if (s_gf_save) s_gf_save();
            return;
        }
}

static void build_gf(lv_obj_t* scr)
{
    s_gf_box = box(scr, C_BG);
    lv_obj_set_size(s_gf_box, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_gf_box, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_pos(s_gf_box, 0, 0);
    lv_obj_set_flex_flow(s_gf_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_gf_box, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_gf_box, 8, 0);
    s_gf_title = label(s_gf_box, "", FONT_TITLE, C_INK);
    for (int i = 0; i < GF_MAX; ++i) {
        s_gf_row[i] = box(s_gf_box, C_BG);
        lv_obj_set_size(s_gf_row[i], 568, 72);
        s_gf_lbl[i] = label(s_gf_row[i], "", FONT_BODY, C_MID);
        lv_obj_align(s_gf_lbl[i], LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t* t = lv_textarea_create(s_gf_row[i]);
        lv_obj_set_size(t, 330, 72);
        lv_textarea_set_one_line(t, true);
        lv_textarea_set_max_length(t, 31);
        lv_obj_set_style_text_font(t, FONT_ROW, 0);
        lv_obj_set_style_border_color(t, lv_color_hex(C_LINE), 0);
        lv_obj_align(t, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_add_event_cb(t, gf_focus_cb, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_event_cb(t, byte_limit_cb, LV_EVENT_INSERT, nullptr);
        s_gf_ta[i] = t;
    }
    s_gf_info = label(s_gf_box, " ", FONT_META, C_MID);
    lv_obj_set_width(s_gf_info, 568);
    lv_label_set_long_mode(s_gf_info, LV_LABEL_LONG_WRAP);
    lv_obj_t* row = box(s_gf_box, C_BG);
    lv_obj_set_size(row, 568, 88);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* cb_ = make_btn(row, "Cancel", 260, 72, C_SURF, C_INK, gf_cancel_cb, nullptr, FONT_ROW);
    s_gf_cancel_lbl = lv_obj_get_child(cb_, 0);
    lv_obj_t* sv = make_btn(row, "Save", 260, 72, C_BLUE, 0xFFFFFF, gf_save_cb, nullptr, FONT_ROW);
    s_gf_btn_lbl = lv_obj_get_child(sv, 0);
    if (!kbd_present()) {
        lv_obj_t* kb = box(s_gf_box, C_KBD);
        lv_obj_set_size(kb, LV_PCT(100), LV_SIZE_CONTENT);
        build_keyboard(kb);
    }
    lv_obj_add_flag(s_gf_box, LV_OBJ_FLAG_HIDDEN);
}

static bool parse_num(const char* t, double* out)
{
    if (!t || !t[0]) return false;
    char* end = nullptr;
    double v = strtod(t, &end);
    while (end && *end == ' ') end++;
    if (!end || *end || end == t) return false;
    *out = v;
    return true;
}

/* ---------- my radio (E) ---------- */

static void my_advert_yes(int flood)
{
    ble_transport_advert_mode(flood != 0);
    flash(flood ? "Flood advert sent" : "Zero-hop advert sent");
}
static void my_advert_menu(int)
{
    sheet_item_t it[3] = {
        item(LV_SYMBOL_WIFI "   Zero-hop advert (nearby only)", my_advert_yes, 0),
        item(LV_SYMBOL_SHUFFLE "   Flood advert (whole mesh)", my_advert_yes, 1),
        item("Cancel", nullptr),
    };
    sheet_open("Send advert", "Zero-hop reaches radios in direct range. Flood is repeated across the mesh and uses more airtime.", it, 3);
}

static int32_t s_pos_lat, s_pos_lon;
static void my_pos_yes(int)
{
    ble_transport_set_position(s_pos_lat, s_pos_lon);
    flash("Position saved on the radio");
}
static void my_pos_confirm(int32_t la, int32_t lo)
{
    s_pos_lat = la; s_pos_lon = lo;
    static char b[140];
    if (la || lo) snprintf(b, sizeof(b), "Set your radio's position to %.5f, %.5f? It is shared in your next advert.", la / 1e6, lo / 1e6);
    else snprintf(b, sizeof(b), "Clear your radio's position? Adverts will no longer include a position.");
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Set position", my_pos_yes), item("Cancel", nullptr) };
    sheet_open("Set position", b, it, 2);
}
static void my_pos_picked(bool ok, double lat, double lon)
{
    if (!ok) return;
    my_pos_confirm((int32_t)(lat * 1e6), (int32_t)(lon * 1e6));
}
static void my_pos_map(int) { go(V_MAP); map_pick_begin(my_pos_picked); }
static void my_pos_gps(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (!snap.self.tel_gps) { ble_transport_refresh_gps(); toast("No GPS fix", "The radio has not reported a GPS position yet. Try again in a minute."); return; }
    uint32_t age = up_s() - snap.self.tel_up_s;
    if (age > 180) { ble_transport_refresh_gps(); flash("GPS reading is a few minutes old - asking for a fresh one"); }
    my_pos_confirm(snap.self.tel_lat_e6, snap.self.tel_lon_e6);
}
static void my_pos_clear(int) { my_pos_confirm(0, 0); }
static void my_pos_typed(void)
{
    double la, lo;
    if (!parse_num(gf_val(0), &la) || !parse_num(gf_val(1), &lo) || la < -90 || la > 90 || lo < -180 || lo > 180) {
        gf_msg("Enter latitude -90..90 and longitude -180..180, e.g. 51.50123 and -0.12345");
        return;
    }
    gf_close();
    my_pos_confirm((int32_t)(la * 1e6), (int32_t)(lo * 1e6));
}
static void my_pos_type(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    static char a[24], b[24];
    snprintf(a, sizeof(a), "%.5f", snap.self.lat_e6 / 1e6);
    snprintf(b, sizeof(b), "%.5f", snap.self.lon_e6 / 1e6);
    const char* l[2] = { "Latitude", "Longitude" };
    const char* v[2] = { a, b };
    gf_show("Your position", "Decimal degrees. West and south are negative.", 2, l, v, my_pos_typed);
}
static void my_pos_menu(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    ble_transport_refresh_gps(); /* fresh fix by the time an option is tapped */
    sheet_item_t it[5];
    int n = 0;
    if (snap.self.tel_gps || snap.self.gps == 2) it[n++] = item(LV_SYMBOL_GPS "   Use GPS position", my_pos_gps);
    it[n++] = item(LV_SYMBOL_IMAGE "   Pick on the map", my_pos_map);
    it[n++] = item(LV_SYMBOL_EDIT "   Type coordinates", my_pos_type);
    it[n++] = item(LV_SYMBOL_CLOSE "   Clear position", my_pos_clear, 0, C_RED);
    it[n++] = item("Cancel", nullptr);
    sheet_open("Set my position", "Your position goes out with your adverts.", it, n);
}

static uint32_t s_rs_freq, s_rs_bw; static uint8_t s_rs_sf, s_rs_cr; static int8_t s_rs_tx;
static void my_radio_yes(int)
{
    ble_transport_set_radio(s_rs_freq, s_rs_bw, s_rs_sf, s_rs_cr);
    ble_transport_set_tx_power(s_rs_tx);
    flash("Radio settings sent");
}
static void my_radio_save(void)
{
    double f, bw, sf, cr, tx;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int max_tx = snap.self.max_tx ? snap.self.max_tx : 22;
    if (!parse_num(gf_val(0), &f) || f < 150 || f > 2500) { gf_msg("Frequency must be in MHz, e.g. 869.525"); return; }
    if (!parse_num(gf_val(1), &bw) || bw < 7 || bw > 500) { gf_msg("Bandwidth in kHz, e.g. 62.5, 125, 250 or 500"); return; }
    if (!parse_num(gf_val(2), &sf) || sf < 5 || sf > 12 || sf != (int)sf) { gf_msg("Spreading factor is a whole number 5 to 12"); return; }
    if (!parse_num(gf_val(3), &cr) || cr < 5 || cr > 8 || cr != (int)cr) { gf_msg("Coding rate is 5 to 8"); return; }
    if (!parse_num(gf_val(4), &tx) || tx < -9 || tx > max_tx || tx != (int)tx) {
        char t[64]; snprintf(t, sizeof(t), "Power is a whole number -9 to %d dBm", max_tx); gf_msg(t); return;
    }
    s_rs_freq = (uint32_t)(f * 1000.0 + 0.5);
    s_rs_bw = (uint32_t)(bw * 1000.0 + 0.5);
    s_rs_sf = (uint8_t)sf; s_rs_cr = (uint8_t)cr; s_rs_tx = (int8_t)tx;
    gf_close();
    static char b[220];
    snprintf(b, sizeof(b), "%.3f MHz, BW %.1f kHz, SF%u, CR%u, %d dBm.\nEvery radio you talk to must use the same frequency, bandwidth, SF and CR.",
             f, bw, s_rs_sf, s_rs_cr, s_rs_tx);
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Apply to my radio", my_radio_yes), item("Cancel", nullptr) };
    sheet_open("Change radio settings?", b, it, 2);
}
static void my_radio_form(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    static char a[5][16];
    snprintf(a[0], 16, "%.3f", snap.self.freq_mhz);
    snprintf(a[1], 16, "%g", snap.self.bw_khz);
    snprintf(a[2], 16, "%u", snap.self.sf);
    snprintf(a[3], 16, "%u", snap.self.cr);
    snprintf(a[4], 16, "%u", snap.self.tx);
    const char* l[5] = { "Frequency (MHz)", "Bandwidth (kHz)", "Spreading factor", "Coding rate", "Power (dBm)" };
    const char* v[5] = { a[0], a[1], a[2], a[3], a[4] };
    gf_show("Radio settings", "Changing these can cut you off from the mesh.", 5, l, v, my_radio_save);
}

static char s_new_name[32];
static void my_name_yes(int) { ble_transport_set_name(s_new_name); flash("Name saved on the radio"); }
static void my_name_save(void)
{
    const char* t = gf_val(0);
    if (!t[0]) { gf_msg("Name cannot be empty"); return; }
    snprintf(s_new_name, sizeof(s_new_name), "%s", t);
    gf_close();
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Rename my radio", my_name_yes), item("Cancel", nullptr) };
    static char b[96];
    snprintf(b, sizeof(b), "New name: %s\nOthers see it after your next advert.", s_new_name);
    sheet_open("Rename radio?", b, it, 2);
}
static void my_name_form(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    const char* l[1] = { "Name" };
    const char* v[1] = { snap.self.name };
    gf_show("Radio name", nullptr, 1, l, v, my_name_save);
}
static void my_show_map(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int32_t la = snap.self.tel_gps ? snap.self.tel_lat_e6 : snap.self.lat_e6, lo = snap.self.tel_gps ? snap.self.tel_lon_e6 : snap.self.lon_e6;
    if (!la && !lo) { toast("No position", "Set a position first."); return; }
    map_focus(la / 1e6, lo / 1e6);
    go(V_MAP);
}

static void self_menu(void)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    sheet_item_t it[5];
    int n = 0;
    /* Rename / radio settings live in Settings (footer gear), adverts on the advert icon. */
    it[n++] = item(LV_SYMBOL_GPS "   Set my position...", my_pos_menu);
    if (s_view != V_MAP) it[n++] = item(LV_SYMBOL_IMAGE "   Show on map", my_show_map);
    it[n++] = item("Close", nullptr);
    sheet_open(snap.self.name[0] ? snap.self.name : "My radio", "This radio", it, n);
}

/* ---------- contacts (B) ---------- */

static void act_hub(int) { open_page(P_HUB, s_menu_key, false); }
static void act_status(int) { run_page(P_STATUS, s_menu_key, false); }
static void act_telem(int) { run_page(P_TELEM, s_menu_key, false); }
static void act_trace(int) { run_page(P_TRACE, s_menu_key, false); }
static void act_findpath(int) { open_page(P_PATH, s_menu_key, false); act_page_discover(0); }
static void act_pathinfo(int) { open_page(P_PATH, s_menu_key, false); s_page_req = 0; }
static void act_mute(int)
{
    toggle_mute(s_menu_key);
    flash(is_muted(s_menu_key) ? "Muted: left out of unread counts" : "Unmuted");
    mark();
}
static void act_clear_yes(int) { app_state_clear_chat(false, 0, s_menu_key); flash("Chat history cleared"); mark(); }
static void act_clear(int)
{
    sheet_item_t it[2] = { item(LV_SYMBOL_TRASH "   Clear history", act_clear_yes, 0, C_RED), item("Cancel", nullptr) };
    sheet_open("Clear chat history?", "Messages with this contact are removed from this screen only.", it, 2);
}
static void act_path_menu(int)
{
    const app_snapshot_t* s;
    int i = menu_contact(&s);
    if (i < 0) return;
    sheet_item_t it[5] = {
        item(LV_SYMBOL_LIST "   Path info", act_pathinfo),
        item(LV_SYMBOL_SHUFFLE "   Find path", act_findpath),
        item(LV_SYMBOL_REFRESH "   Reset path", act_reset),
        item(LV_SYMBOL_GPS "   Trace route (signal per hop)", act_trace),
        item("Cancel", nullptr),
    };
    sheet_open(s->contacts[i].name, "Path & route", it, 5);
}

/* Contact menu for a contact index (kebab, long-press, map pin). */
static void act_perms(int); /* ui_perms.inc */
static void msg_reply(int);
static void msg_ack(int);
static uint32_t s_msg_id;

static void contact_menu(int idx)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (idx < 0 || idx >= snap.n_contacts) return;
    const contact_t* c = &snap.contacts[idx];
    memcpy(s_menu_key, c->pubkey, 32);
    bool chatty = c->type == MC_ADV_CHAT || c->type == MC_ADV_ROOM || c->type == 0;
    sheet_item_t it[18];
    int n = 0;
    if (s_from_live_card && s_msg_id) {
        mc_msg_t m;
        if (app_state_get_msg(s_msg_id, &m) && is_in(&m)) {
            it[n++] = item(LV_SYMBOL_EDIT "   Reply", msg_reply);
            it[n++] = item(LV_SYMBOL_OK "   Ack (SNR / hops / route)", msg_ack, 0, C_BLUE);
        }
    }
    if (c->type == MC_ADV_REPEATER || c->type == MC_ADV_SENSOR) it[n++] = item(LV_SYMBOL_SETTINGS "   Open (log in, status...)", act_hub);
    else it[n++] = item(LV_SYMBOL_ENVELOPE "   Open chat", act_open);
    it[n++] = item(LV_SYMBOL_DOWN "   Details", act_details);
    if (c->type == MC_ADV_ROOM) it[n++] = item(LV_SYMBOL_SETTINGS "   Room tools (log in, status...)", act_hub);
    contact_pos_t mp;
    if (contact_best_pos(&snap, c->pubkey, &mp) && mp.has && s_view != V_MAP)
        it[n++] = item(LV_SYMBOL_GPS "   Show on map", act_map);
    if (n < 17) it[n++] = item(LV_SYMBOL_GPS "   Compass / Navigate", act_compass);
    if (n < 17) it[n++] = item(LV_SYMBOL_GPS "   Follow on map", act_follow_leader);
    it[n++] = item(is_fav(c->pubkey) ? LV_SYMBOL_MINUS "   Remove from favourites" : LV_SYMBOL_PLUS "   Add to favourites", act_fav);
    if (chatty) it[n++] = item(is_muted(c->pubkey) ? LV_SYMBOL_VOLUME_MAX "   Unmute" : LV_SYMBOL_MUTE "   Mute", act_mute);
    it[n++] = item(LV_SYMBOL_SHUFFLE "   Path & route...", act_path_menu);
    it[n++] = item(LV_SYMBOL_CHARGE "   Request telemetry", act_telem);
    if (c->type == MC_ADV_CHAT || c->type == 0) it[n++] = item(LV_SYMBOL_EYE_OPEN "   Permissions (telemetry, location)", act_perms);
    /* The sheet holds 18 rows and scrolls; the old "n < 9" cap hid these once Details / Compass /
     * Follow / Mute were added above them. */
    if ((c->type == MC_ADV_CHAT || c->type == MC_ADV_SENSOR) && fm_has_group() && n < 17)
        it[n++] = item(fm_is_member(c->pubkey) ? LV_SYMBOL_MINUS "   Remove from Find My" : LV_SYMBOL_PLUS "   Add to Find My group", act_fm_toggle);
    if (c->type == MC_ADV_CHAT && fm_has_group() && n < 17)
        it[n++] = item(LV_SYMBOL_UPLOAD "   Invite to Find My (DM)", act_fm_invite, 0, C_BLUE);
    if (c->type == MC_ADV_REPEATER || c->type == MC_ADV_ROOM) it[n++] = item(LV_SYMBOL_LIST "   Request status", act_status);
    it[n++] = item(LV_SYMBOL_UPLOAD "   Share contact", act_share);
    it[n++] = item(LV_SYMBOL_LIST "   Info", act_info);
    if (chatty && n < 17) it[n++] = item(LV_SYMBOL_TRASH "   Clear chat history", act_clear, 0, C_RED);
    if (n < 18) it[n++] = item(LV_SYMBOL_TRASH "   Remove contact", act_remove, 0, C_RED);
    sheet_open(c->name, type_label(c->type), it, n);
}

/* Unknown-sender menu: open this instead of a "not in contacts" toast. */
static bool      s_menu_have_key;
static bool      s_menu_have_pfx;
static bool      s_menu_pending_ok;
static bool      s_menu_have_chan;
static char      s_menu_name[MC_NAME_LEN];
static uint8_t   s_menu_pfx[6];
static contact_t s_menu_pending;

static bool pfx_nz(const uint8_t* p, int n)
{
    if (!p || n <= 0) return false;
    for (int i = 0; i < n; ++i) if (p[i]) return true;
    return false;
}

static int sender_ci(const app_snapshot_t* s, const uint8_t* pfx, int pfx_n, const char* name)
{
    if (!s) return -1;
    if (pfx_n < 0 || pfx_n > 32) pfx_n = 0;
    if (pfx_nz(pfx, pfx_n)) {
        int hit = -1, n = 0;
        for (int i = 0; i < s->n_contacts; ++i)
            if (memcmp(s->contacts[i].pubkey, pfx, (size_t)pfx_n) == 0) { hit = i; n++; }
        if (n == 1) return hit;
        if (n > 1 && name && name[0]) {
            int named = -1, nn = 0;
            for (int i = 0; i < s->n_contacts; ++i)
                if (memcmp(s->contacts[i].pubkey, pfx, (size_t)pfx_n) == 0 &&
                    s->contacts[i].name[0] && strcmp(s->contacts[i].name, name) == 0)
                    { named = i; nn++; }
            if (nn == 1) return named;
        }
        if (n > 1) return -1;
    }
    if (name && name[0]) {
        int hit = -1, n = 0;
        for (int i = 0; i < s->n_contacts; ++i)
            if (s->contacts[i].name[0] && strcmp(s->contacts[i].name, name) == 0) { hit = i; n++; }
        if (n == 1) return hit;
    }
    return -1;
}

static void act_need_contact(int)
{
    toast("Add to contacts first",
          s_menu_have_key
              ? "Tap Add to contacts, then you can message them, request a path, or ask for telemetry."
              : "This needs their full public key, which comes from an advert your radio has heard.");
}

static void act_add_contact(int)
{
    if (!s_menu_have_key) {
        toast("Can't add yet",
              "Adding a contact needs their full 32-byte public key (CMD_ADD_UPDATE_CONTACT). "
              "A channel message only carries a name, and a DM only a short prefix. "
              "When your radio hears their advert, open this menu again to add them.");
        return;
    }
    contact_t c = {};
    if (s_menu_pending_ok) c = s_menu_pending;
    else {
        memcpy(c.pubkey, s_menu_key, 32);
        snprintf(c.name, sizeof(c.name), "%s", s_menu_name[0] ? s_menu_name : "node");
        c.type = MC_ADV_CHAT;
        c.path_len = -1;
    }
    if (!c.type) c.type = MC_ADV_CHAT;
    if (!ble_transport_add_contact(&c)) {
        toast("Not connected", "Connect to a radio first, then try Add to contacts again.");
        return;
    }
    flash("Adding to contacts");
}

static void act_open_sender_chan(int) { open_channel(s_menu_chan); }

static void unknown_sender_menu(const char* name, const uint8_t* pfx, int pfx_n)
{
    memset(s_menu_key, 0, sizeof(s_menu_key));
    memset(s_menu_pfx, 0, sizeof(s_menu_pfx));
    memset(&s_menu_pending, 0, sizeof(s_menu_pending));
    s_menu_have_key = false;
    s_menu_pending_ok = false;
    s_menu_have_pfx = pfx_nz(pfx, pfx_n);
    s_menu_name[0] = 0;
    if (name && name[0]) snprintf(s_menu_name, sizeof(s_menu_name), "%s", name);
    if (s_menu_have_pfx) memcpy(s_menu_pfx, pfx, (size_t)(pfx_n > 6 ? 6 : pfx_n));

    bool ambig = false;
    contact_t disc = {};
    if (app_state_find_discovered(pfx, pfx_n, name, &disc, &ambig) && pfx_nz(disc.pubkey, 32)) {
        s_menu_pending = disc;
        s_menu_pending_ok = true;
        s_menu_have_key = true;
        memcpy(s_menu_key, disc.pubkey, 32);
        if (!s_menu_name[0] && disc.name[0]) snprintf(s_menu_name, sizeof(s_menu_name), "%s", disc.name);
    }

    const char* title = s_menu_name[0] ? s_menu_name : "Unknown sender";
    static char body[320];
    if (s_menu_pending_ok)
        snprintf(body, sizeof(body),
                 "Not in your contacts. Their advert was heard (%s). Add them to message, request a path, or ask for telemetry.",
                 type_label(s_menu_pending.type));
    else if (ambig)
        snprintf(body, sizeof(body),
                 "Not in your contacts. More than one heard advert matches, so they cannot be added until a unique advert is heard.");
    else
        snprintf(body, sizeof(body),
                 "Not in your contacts. Adding one needs their full public key from an advert. This screen only has %s.",
                 s_menu_have_pfx && s_menu_name[0] ? "a name and a short key prefix" :
                 s_menu_have_pfx ? "a short key prefix" : "a name");

    sheet_item_t it[12];
    int n = 0;
    if (s_from_live_card && s_msg_id) {
        mc_msg_t m;
        if (app_state_get_msg(s_msg_id, &m) && is_in(&m)) {
            it[n++] = item(LV_SYMBOL_EDIT "   Reply", msg_reply);
            it[n++] = item(LV_SYMBOL_OK "   Ack (SNR / hops / route)", msg_ack, 0, C_BLUE);
        }
    }
    it[n++] = item(LV_SYMBOL_PLUS "   Add to contacts", act_add_contact, 0, C_BLUE);
    if (s_menu_have_chan)
        it[n++] = item(LV_SYMBOL_DIRECTORY "   Open channel", act_open_sender_chan);
    it[n++] = item(LV_SYMBOL_ENVELOPE "   Open chat", act_need_contact, 0, C_MID);
    it[n++] = item(LV_SYMBOL_SHUFFLE "   Path & route...", act_need_contact, 0, C_MID);
    it[n++] = item(LV_SYMBOL_CHARGE "   Request telemetry", act_need_contact, 0, C_MID);
    it[n++] = item("Close", nullptr);
    sheet_open(title, body, it, n);
}

static void sender_menu(const char* name, const uint8_t* pfx, int pfx_n)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = sender_ci(&snap, pfx, pfx_n, name);
    if (ci >= 0) { contact_menu(ci); return; }
    unknown_sender_menu(name, pfx, pfx_n);
}

static void sender_menu_msg(const mc_msg_t* m)
{
    if (!m) return;
    s_menu_have_chan = (m->kind == MC_MSG_CHANNEL || m->kind == MC_MSG_CHAN_OUT) && m->chan < MC_MAX_CHANNELS;
    if (s_menu_have_chan) s_menu_chan = m->chan;
    sender_menu(m->who, m->prefix, 6);
}


/* ---------- channels (C) ---------- */

static void chan_mute(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    toggle_mute_ch(snap.channels[s_menu_chan].name);
    flash(chan_muted(snap.channels[s_menu_chan].name) ? "Muted: left out of unread counts" : "Unmuted");
    mark();
}
static void chan_clear_yes(int) { app_state_clear_chat(true, s_menu_chan, nullptr); flash("Channel history cleared"); mark(); }
static void chan_clear(int)
{
    sheet_item_t it[2] = { item(LV_SYMBOL_TRASH "   Clear history", chan_clear_yes, 0, C_RED), item("Cancel", nullptr) };
    sheet_open("Clear channel history?", "Messages are removed from this screen only. The channel stays.", it, 2);
}
static void chan_info(int)
{
    s_page_chan = s_menu_chan;
    open_page(P_CHAN, nullptr, false);
}

/* ---------- messages (A) ---------- */

static void msg_copy(int)
{
    mc_msg_t m;
    if (!app_state_get_msg(s_msg_id, &m)) return;
    snprintf(s_clip, sizeof(s_clip), "%s", m.text);
    flash("Copied - long-press the message box to paste");
}
static void msg_resend(int)
{
    mc_msg_t m;
    if (!app_state_get_msg(s_msg_id, &m)) return;
    if (m.kind == MC_MSG_DM_OUT) {
        if (m.status == MC_ST_FAILED) ble_transport_retry_dm(m.id, s_dm_key);
        else ble_transport_send_dm(s_dm_key, m.text);
    } else if (m.kind == MC_MSG_CHAN_OUT) ble_transport_send_channel(m.chan, m.text);
}
static void compose_prefill(const char* t)
{
    lv_textarea_set_text(s_compose, t);
    lv_textarea_set_cursor_pos(s_compose, LV_TEXTAREA_CURSOR_LAST);
    update_counter();
    if (s_kbd_target == s_compose) show_kb(nullptr); /* keyboard comes up only when the input box is tapped */
}

static void live_compose_from_msg(void)
{
    mc_msg_t m;
    if (!app_state_get_msg(s_msg_id, &m)) return;
    if (m.kind == MC_MSG_CHANNEL || m.kind == MC_MSG_CHAN_OUT) {
        char t[MC_TEXT_LEN];
        snprintf(t, sizeof(t), "@[%.32s] ", m.who);
        live_compose_open_channel(m.chan, t);
        return;
    }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = -1;
    for (int i = 0; i < snap.n_contacts; ++i)
        if (memcmp(snap.contacts[i].pubkey, m.prefix, 6) == 0) { ci = i; break; }
    if (ci < 0 && m.who[0])
        for (int i = 0; i < snap.n_contacts; ++i)
            if (snap.contacts[i].name[0] && strcmp(snap.contacts[i].name, m.who) == 0) { ci = i; break; }
    if (ci < 0) { const app_snapshot_t* s; ci = menu_contact(&s); }
    if (ci >= 0) live_compose_open_dm(ci, nullptr);
    else sender_menu_msg(&m);
}

static void msg_reply(int)
{
    if (on_live_chrome()) { live_compose_from_msg(); return; }
    mc_msg_t m;
    if (!app_state_get_msg(s_msg_id, &m)) return;
    char t[MC_TEXT_LEN];
    snprintf(t, sizeof(t), "@[%.32s] ", m.who);
    compose_prefill(t);
}
static void msg_quote(int)
{
    mc_msg_t m;
    if (!app_state_get_msg(s_msg_id, &m)) return;
    char t[MC_TEXT_LEN];
    bool in = is_in(&m);
    snprintf(t, sizeof(t), "> %.16s: \"%.40s%s\" ", in ? m.who : "Me", m.text, strlen(m.text) > 40 ? "..." : "");
    compose_prefill(t);
}
static void msg_delete_yes(int) { app_state_delete_msg(s_msg_id); flash("Message deleted"); mark(); }
static void msg_delete(int)
{
    sheet_item_t it[2] = { item(LV_SYMBOL_TRASH "   Delete message", msg_delete_yes, 0, C_RED), item("Cancel", nullptr) };
    sheet_open("Delete this message?", "Only removed from this screen. Others still have it.", it, 2);
}
static void ack_route_text(uint32_t id, int hops, char* out, size_t n); /* ui_ack.inc */
static void msg_details(int)
{
    mc_msg_t m;
    if (!app_state_get_msg(s_msg_id, &m)) return;
    static char b[360];
    char tm[32] = "-";
    if (m.ts > 1600000000u) { time_t t = m.ts; struct tm lt; localtime_r(&t, &lt); strftime(tm, sizeof(tm), "%d %b %Y %H:%M:%S", &lt); }
    int k = 0;
    bool in = is_in(&m);
    if (in) {
        k += snprintf(b + k, sizeof(b) - k, "From: %s\nSent: %s\n", m.who[0] ? m.who : "-", tm);
        if (MC_IN_KNOWN(m.rtt_ms)) {
            int h = MC_IN_HOPS(m.rtt_ms);
            if (h == 0xFF) k += snprintf(b + k, sizeof(b) - k, "Route: direct path\n");
            else if (h == 0) k += snprintf(b + k, sizeof(b) - k, "Route: heard directly (no hops)\n");
            else k += snprintf(b + k, sizeof(b) - k, "Route: flood, %d hop%s\n", h, h == 1 ? "" : "s");
            if (MC_IN_HAS_SNR(m.rtt_ms)) k += snprintf(b + k, sizeof(b) - k, "Signal (SNR) of last hop: %.2f dB\n", MC_IN_SNR4(m.rtt_ms) / 4.0);
            char rt[3 * MC_ROUTE_MAX + 8];
            ack_route_text(m.id, h, rt, sizeof(rt));
            if (k < (int)sizeof(b)) k += snprintf(b + k, sizeof(b) - k, "Repeaters (hop hashes): %s\n", rt);
        } else k += snprintf(b + k, sizeof(b) - k, "Route and signal: not recorded for older messages\n");
    } else {
        k += snprintf(b + k, sizeof(b) - k, "Sent: %s\n", tm);
        if (m.kind == MC_MSG_CHAN_OUT) {
            k += snprintf(b + k, sizeof(b) - k, "Status: %s\nChannels have no delivery receipts.\n",
                          m.status == MC_ST_FAILED ? "not sent" : m.status == MC_ST_SENDING ? "sending" : "sent");
        } else {
            const char* st = m.status == MC_ST_DELIVERED ? "delivered" : m.status == MC_ST_FAILED ? "failed" :
                             m.status == MC_ST_RETRYING ? "retrying" : m.status == MC_ST_SENDING ? "sending" : "sent, no receipt yet";
            k += snprintf(b + k, sizeof(b) - k, "Status: %s\nTries: %u of 3\n", st, m.attempt + 1);
            if (m.status == MC_ST_DELIVERED && m.rtt_ms > 1) k += snprintf(b + k, sizeof(b) - k, "Round trip: %.2f s\n", m.rtt_ms / 1000.0);
        }
    }
    if (k < (int)sizeof(b)) snprintf(b + k, sizeof(b) - k, "Length: %u of 160 bytes", (unsigned)strlen(m.text));
    toast("Message details", b);
}
static void msg_share_pos(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int32_t la = snap.self.tel_gps ? snap.self.tel_lat_e6 : snap.self.lat_e6, lo = snap.self.tel_gps ? snap.self.tel_lon_e6 : snap.self.lon_e6;
    if (!la && !lo) { toast("No position", "Your radio has no position yet. Set one on the Device page."); return; }
    char t[64];
    snprintf(t, sizeof(t), "My position: %.5f, %.5f", la / 1e6, lo / 1e6);
    compose_prefill(t);
    flash("Check the text, then tap send");
}
static void msg_dm_sender(int)
{
    mc_msg_t m;
    if (!app_state_get_msg(s_msg_id, &m)) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = sender_ci(&snap, m.prefix, 6, m.who);
    if (ci >= 0) { open_dm(ci); return; }
    s_from_live_card = false;
    sender_menu_msg(&m);
}

#include "ui_ack.inc"

static void msg_fm_invite(int) { fm_invite_open(s_msg_id); }
static void msg_ch_join(int) { ch_join_open(s_msg_id); }

static void msg_menu(uint32_t id)
{
    mc_msg_t m;
    if (!app_state_get_msg(id, &m)) return;
    s_msg_id = id;
    bool in = is_in(&m);
    bool chan = m.kind == MC_MSG_CHANNEL || m.kind == MC_MSG_CHAN_OUT;
    sheet_item_t it[12];
    int n = 0;
    it[n++] = item(LV_SYMBOL_COPY "   Copy text", msg_copy);
    if (in && !chan && fm_invite_is(&m))
        it[n++] = item(LV_SYMBOL_GPS "   Invite to Find My", msg_fm_invite, 0, C_BLUE);
    else if (in && ch_link_is(&m))
        it[n++] = item(LV_SYMBOL_OK "   Join channel", msg_ch_join, 0, C_BLUE);
    if (in) {
        if (chan || s_chat_room) it[n++] = item(LV_SYMBOL_EDIT "   Reply", msg_reply);
        if (chan && m.who[0]) it[n++] = item(LV_SYMBOL_ENVELOPE "   Message sender directly", msg_dm_sender);
        it[n++] = item(LV_SYMBOL_OK "   Ack (SNR / hops / route)", msg_ack, 0, C_BLUE);
        it[n++] = item(LV_SYMBOL_GPS "   Route (hops on the map)", msg_route, 0, C_BLUE);
    } else {
        it[n++] = item(LV_SYMBOL_REFRESH "   Send again", msg_resend);
        it[n++] = item(LV_SYMBOL_WIFI "   Heard by (repeaters)", msg_heard);
    }
    it[n++] = item(LV_SYMBOL_PASTE "   Quote", msg_quote);
    it[n++] = item(LV_SYMBOL_LIST "   Details", msg_details);
    it[n++] = item(LV_SYMBOL_GPS "   Share my position", msg_share_pos);
    it[n++] = item(LV_SYMBOL_TRASH "   Delete", msg_delete, 0, C_RED);
    char t[64];
    snprintf(t, sizeof(t), "%.48s", m.text);
    sheet_open(t, nullptr, it, n);
}

static void bubble_long_cb(lv_event_t* e) { if (s_kbd_target == s_compose) show_kb(nullptr); msg_menu((uint32_t)(uintptr_t)lv_event_get_user_data(e)); }

/* ---------- remote hub actions (F, G, H) ---------- */

enum { AD_LOGIN = 1, AD_STATUS, AD_TELEM, AD_NEIGH, AD_TRACE, AD_CONSOLE, AD_REBOOT, AD_CLOCK, AD_ADV_ZERO, AD_ADV_FLOOD,
       AD_NAME, AD_POS, AD_CHAT, AD_MAP, AD_PATH, AD_FORGET_PW, AD_SAVED_LOGIN, AD_GUEST, AD_SAVE_TOGGLE,
       AD_AVG, AD_HIST };

static void remote_name_save(void)
{
    const char* t = gf_val(0);
    if (!t[0]) { gf_msg("Name cannot be empty"); return; }
    char c[48];
    snprintf(c, sizeof(c), "set name %s", t);
    gf_close();
    cli_confirm(c, "Renames the remote node. Others see it after its next advert.");
}
static void remote_pos_save(void)
{
    double la, lo;
    if (!parse_num(gf_val(0), &la) || !parse_num(gf_val(1), &lo) || la < -90 || la > 90 || lo < -180 || lo > 180) {
        gf_msg("Enter latitude -90..90 and longitude -180..180");
        return;
    }
    gf_close();
    char c[48], c2[48];
    snprintf(c, sizeof(c), "set lat %.6f", la);
    snprintf(c2, sizeof(c2), "set lon %.6f", lo);
    cli_confirm(c, "Changes the node's advertised position.", c2);
}

static char s_login_pw[16]; /* held only until the reply, so "Save" can store it */

static void do_login(const char* pw)
{
    s_page_req = ble_transport_request(RQ_LOGIN, s_page_key, pw, (int)strlen(pw));
    s_page_t0 = esp_timer_get_time();
    if (!s_page_req) { flash("Not connected to a radio"); memset(s_login_pw, 0, sizeof(s_login_pw)); }
    mark();
}

static void forget_pw_yes(int) { pw_set(s_page_key, nullptr); flash("Saved password forgotten"); mark(); }

static void admin_cb(lv_event_t* e)
{
    int a = (int)(intptr_t)lv_event_get_user_data(e);
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = page_contact(&snap);
    switch (a) {
    case AD_LOGIN: s_pw_save = false; open_page(P_LOGIN, nullptr, true); s_page_req = 0; break;
    case AD_STATUS: run_page(P_STATUS, nullptr, true); break;
    case AD_TELEM: run_page(P_TELEM, nullptr, true); break;
    case AD_NEIGH: run_page(P_NEIGH, nullptr, true); break;
    case AD_TRACE: run_page(P_TRACE, nullptr, true); break;
    case AD_AVG: open_page(P_AVG, nullptr, true); s_page_req = 0; break;
    case AD_HIST: open_page(P_HIST, nullptr, true); s_page_req = 0; break;
    case AD_PATH: open_page(P_PATH, nullptr, s_view == V_PAGE ? true : false); s_page_req = 0; break;
    case AD_CONSOLE: open_page(P_CONSOLE, nullptr, true); s_page_req = 0; break;
    case AD_REBOOT: cli_confirm("reboot", "The node restarts and is offline for a few seconds."); break;
    case AD_CLOCK: cli_confirm("clock sync", "Sets the node's clock to this radio's time."); break;
    case AD_ADV_ZERO: cli_confirm("advert.zerohop", "The node adverts to radios in direct range."); break;
    case AD_ADV_FLOOD: cli_confirm("advert", "The node sends a flood advert across the mesh."); break;
    case AD_NAME: {
        const char* l[1] = { "New name" };
        const char* v[1] = { ci >= 0 ? snap.contacts[ci].name : "" };
        gf_show("Rename node", "Sent as a command. You must be logged in as admin.", 1, l, v, remote_name_save);
        break;
    }
    case AD_POS: {
        static char la[24], lo[24];
        snprintf(la, sizeof(la), "%.5f", ci >= 0 ? snap.contacts[ci].lat_e6 / 1e6 : 0.0);
        snprintf(lo, sizeof(lo), "%.5f", ci >= 0 ? snap.contacts[ci].lon_e6 / 1e6 : 0.0);
        const char* l[2] = { "Latitude", "Longitude" };
        const char* v[2] = { la, lo };
        gf_show("Node position", "Decimal degrees. West and south are negative. You must be logged in as admin.", 2, l, v, remote_pos_save);
        break;
    }
    case AD_CHAT: if (ci >= 0) open_dm(ci); break;
    case AD_MAP: {
        contact_pos_t hp;
        if (contact_best_pos(&snap, s_page_key, &hp) && hp.has) {
            map_focus(hp.lat_e6 / 1e6, hp.lon_e6 / 1e6);
            go(V_MAP);
        } else if (s_tel_has_gps) { map_focus(s_tel_lat / 1e6, s_tel_lon / 1e6); go(V_MAP); }
        else toast("No position", "This node has not shared a position.");
        break;
    }
    case AD_SAVED_LOGIN: {
        char pw[24];
        if (pw_get(s_page_key, pw, sizeof(pw))) { s_login_pw[0] = 0; s_pw_save = false; do_login(pw); }
        memset(pw, 0, sizeof(pw));
        break;
    }
    case AD_GUEST: s_login_pw[0] = 0; s_pw_save = false; do_login(""); break;
    case AD_SAVE_TOGGLE: s_pw_save = !s_pw_save; mark(); break;
    case AD_FORGET_PW: {
        sheet_item_t it[2] = { item(LV_SYMBOL_TRASH "   Forget password", forget_pw_yes, 0, C_RED), item("Cancel", nullptr) };
        sheet_open("Forget saved password?", "You will need to type it next time.", it, 2);
        break;
    }
    default: break;
    }
}

/* Typed into the compose bar on the login / console pages. */
static void page_send(const char* text)
{
    if (s_page == P_LOGIN) {
        snprintf(s_login_pw, sizeof(s_login_pw), "%s", text);
        lv_textarea_set_text(s_compose, "");
        do_login(s_login_pw);
    } else if (s_page == P_CONSOLE) {
        char c[MC_TEXT_LEN];
        snprintf(c, sizeof(c), "%s", text);
        lv_textarea_set_text(s_compose, "");
        cli_confirm(c, nullptr);
    }
    update_counter();
}

/* Every tick: finish logins, send the second command of a pair, refresh pages. */
static void page_tick(void)
{
    static uint32_t seen_seq, seen_cli;
    static int64_t last_sec;
    mc_req_t r;
    ble_transport_req_get(&r);
    if (s_view == V_PAGE) {
        int64_t sec = esp_timer_get_time() / 1000000;
        if ((r.state == RS_WAITING || r.state == RS_QUEUED) && r.id == s_page_req && sec != last_sec) { last_sec = sec; mark(); }
        uint32_t g = ble_transport_cli_gen();
        if (g != seen_cli) { seen_cli = g; if (s_page == P_CONSOLE) mark(); }
    }
    if (s_auto_ask) { /* "Every 5 min" only runs while its page is open */
        if (s_view != V_PAGE || (s_page != P_TELEM && s_page != P_STATUS)) s_auto_ask = false;
        else if (esp_timer_get_time() >= s_auto_next && r.state != RS_WAITING && r.state != RS_QUEUED) {
            s_auto_next = esp_timer_get_time() + (int64_t)AUTO_ASK_S * 1000000;
            page_request(s_page == P_TELEM ? RQ_TELEMETRY : RQ_STATUS, nullptr, 0);
            return;
        }
    }
    if (r.seq == seen_seq) return;
    seen_seq = r.seq;
    { /* keep every reply for the charts, wherever it was asked from */
        static uint32_t rec_id;
        if (r.state == RS_DONE && r.id != rec_id && r.len > 8) {
            if (r.kind == RQ_TELEMETRY) { rec_id = r.id; record_telem(r.key, r.data + 8, (int)r.len - 8); }
            else if (r.kind == RQ_STATUS) { rec_id = r.id; record_status(r.key, r.data + 8, (int)r.len - 8); }
        }
    }
    av_tick(&r);
    if (r.kind == RQ_LOGIN && r.id == s_page_req && (r.state == RS_DONE || r.state == RS_FAILED || r.state == RS_TIMEOUT)) {
        if (r.state == RS_DONE && r.len >= 8) {
            login_t* l = login_find(r.key);
            if (!l && s_n_login < 16) { l = &s_login[s_n_login++]; memcpy(l->k, r.key, 6); }
            if (l) {
                l->admin = r.data[1] != 0 || (r.len >= 13 && (r.data[12] & 3) == 3);
                l->perms = r.len >= 13 ? r.data[12] : (l->admin ? 3 : 0);
                l->ts = (uint32_t)time(nullptr);
                l->clock_diff = (r.len >= 12 && rd32(r.data + 8) > 1600000000u) ? (int32_t)(rd32(r.data + 8) - l->ts) : 0;
            }
            if (s_pw_save && s_login_pw[0]) pw_set(r.key, s_login_pw);
            flash(l && l->admin ? "Logged in as admin" : "Logged in as guest");
            if (s_view == V_PAGE && s_page == P_LOGIN) {
                if (s_page_from == V_CHAT && !s_page_sub) go(V_CHAT); /* came from a room chat */
                else { s_page = P_HUB; s_page_sub = false; go(V_PAGE); }
            }
        }
        memset(s_login_pw, 0, sizeof(s_login_pw));
        s_pw_save = false;
    }
    if (r.kind == RQ_CLI && r.id == s_page_req && r.state == RS_DONE && s_cli_next[0][0]) {
        char next[48];
        snprintf(next, sizeof(next), "%s", s_cli_next[0]);
        s_cli_next[0][0] = 0;
        cli_send(next); /* confirmed together with the first */
    }
    if (r.kind == RQ_CLI && r.id == s_page_req && (r.state == RS_FAILED || r.state == RS_TIMEOUT)) s_cli_next[0][0] = 0;
    if (s_view == V_PAGE) mark();
}

/* ---------- page rendering ---------- */

static const char* page_title(void)
{
    switch (s_page) {
    case P_STATUS: return "Status";
    case P_TELEM: return "Telemetry";
    case P_NEIGH: return "Neighbours";
    case P_TRACE: return "Trace route";
    case P_PATH: return "Path";
    case P_LOGIN: return "Log in";
    case P_CONSOLE: return "Command console";
    case P_CHAN: return "Channel info";
    case P_AVG: return "Averages over time";
    case P_HIST: return "Readings over time";
    case P_MSG_ROUTE: return "Message route";
    default: return nullptr; /* contact name */
    }
}

static void hub_row(const char* title, const char* sub, int act, uint8_t type = MC_ADV_SENSOR)
{
    list_row(type, title, sub, nullptr, 0, admin_cb, act, false);
}

static void view_hub(const contact_t* c)
{
    login_t* l = login_find(c->pubkey);
    char t[96];
    if (l) {
        char ago[24];
        fmt_secs((uint32_t)time(nullptr) - l->ts, ago, sizeof(ago));
        snprintf(t, sizeof(t), "Logged in as %s  -  %s ago", l->admin ? "admin" : "guest", ago);
        if (l->clock_diff > 120 || l->clock_diff < -120) {
            char d[160];
            long mins = (long)(l->clock_diff < 0 ? -l->clock_diff : l->clock_diff) / 60;
            snprintf(d, sizeof(d), "%s\nIts clock is %ld min %s - tap Set clock", t, mins, l->clock_diff < 0 ? "behind" : "ahead");
            wrap_note(d, C_BLUE);
        } else wrap_note(t, C_GREEN);
    } else wrap_note("Not logged in. Status and telemetry may still answer; changes need an admin login.");
    bool rep = c->type == MC_ADV_REPEATER, room = c->type == MC_ADV_ROOM, sensor = c->type == MC_ADV_SENSOR;
    section("ACCESS");
    hub_row(l ? "Log in again" : "Log in", "Admin or guest password", AD_LOGIN, MC_ADV_CHAT);
    if (room) hub_row("Open room chat", "Read and post in the room", AD_CHAT, MC_ADV_ROOM);
    section("INFO");
    if (!sensor) hub_row("Status", "Battery, up time, queue, noise, packets", AD_STATUS);
    hub_row("Telemetry", "Sensor readings, battery and GPS", AD_TELEM);
    if (sensor) hub_row("Averages over time", "Lowest, average and highest, hour to day", AD_AVG);
    hub_row("Readings over time", "Charts of what you asked this session", AD_HIST, MC_ADV_CHAT);
    if (rep) hub_row("Neighbours", "Repeaters heard directly, with signal", AD_NEIGH, MC_ADV_REPEATER);
    hub_row("Trace route", "Signal at each hop", AD_TRACE, MC_ADV_REPEATER);
    hub_row("Path", "Current route, find a better one", AD_PATH, MC_ADV_REPEATER);
    { contact_pos_t hp; if ((contact_best_pos(nullptr, c->pubkey, &hp) && hp.has) || sensor) hub_row("Show on map", nullptr, AD_MAP, MC_ADV_CHAT); }
    if (!sensor) {
        section("ADMIN  (asks before each change)");
        hub_row("Command console", "Type commands, see replies", AD_CONSOLE, MC_ADV_ROOM);
        hub_row("Set clock", "Copy this radio's time to the node", AD_CLOCK);
        hub_row("Send advert (zero-hop)", "Node adverts to radios in range", AD_ADV_ZERO, MC_ADV_REPEATER);
        hub_row("Send advert (flood)", "Node adverts across the mesh", AD_ADV_FLOOD, MC_ADV_REPEATER);
        hub_row("Rename", "Change the node's name", AD_NAME, MC_ADV_CHAT);
        hub_row("Set position", "Change the node's position", AD_POS, MC_ADV_CHAT);
        hub_row("Reboot", "Restart the node", AD_REBOOT);
    }
}

static void view_login(const contact_t* c)
{
    mc_req_t r;
    ble_transport_req_get(&r);
    char t[160];
    snprintf(t, sizeof(t), "Type the %s password in the box below and tap send. If your key is already on its access list, tap No password.",
             type_label(c->type));
    wrap_note(t);
    lv_obj_t* row = btn_row();
    pill_btn(row, s_pw_save ? LV_SYMBOL_OK "  Save password: on" : "Save password: off", admin_cb, AD_SAVE_TOGGLE, false,
             s_pw_save ? C_BLUE : C_INK, 270);
    pill_btn(row, "No password", admin_cb, AD_GUEST, false, C_INK, 230);
    if (pw_saved(c->pubkey)) {
        lv_obj_t* r2 = btn_row();
        pill_btn(r2, LV_SYMBOL_OK "  Use saved password", admin_cb, AD_SAVED_LOGIN, true, 0xFFFFFF, 290);
        pill_btn(r2, "Forget it", admin_cb, AD_FORGET_PW, false, C_RED, 200);
    }
    if (s_pw_save) wrap_note("If the login works, the password is stored on this device only, for this node.");
    req_block(&r, "login");
}

static void quick_cli_cb(lv_event_t* e) { cli_confirm((const char*)lv_event_get_user_data(e), nullptr); }

static void view_console(const contact_t* c)
{
    static cli_line_t lines[40];
    int n = ble_transport_cli_lines(c->pubkey, lines, 40);
    login_t* lg = login_find(c->pubkey);
    if (!lg || !lg->admin) wrap_note("Log in as admin first, or most commands are refused.", C_RED);
    lv_obj_t* row = btn_row();
    static const char* quick[] = { "ver", "clock", "board", "get name", "get radio", "neighbors" };
    for (size_t i = 0; i < sizeof(quick) / sizeof(quick[0]); ++i) {
        lv_obj_t* b = make_btn(row, quick[i], 220, 72, C_SURF, C_INK, quick_cli_cb, (void*)quick[i], FONT_BODY);
        lv_obj_set_style_radius(b, 24, 0);
    }
    if (!n) wrap_note("No replies yet. Read-only commands go at once; anything else asks first.");
    for (int i = 0; i < n; ++i) {
        lv_obj_t* l = label(s_list, "", FONT_BODY, lines[i].out ? C_BLUE : C_INK);
        lv_label_set_text_fmt(l, "%s%s", lines[i].out ? "> " : "", lines[i].text);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_pad_ver(l, 4, 0);
    }
    mc_req_t r;
    ble_transport_req_get(&r);
    if (r.id == s_page_req && r.kind == RQ_CLI && r.state != RS_DONE) req_block(&r, "command");
    lv_obj_update_layout(s_list);
    lv_obj_scroll_to_y(s_list, LV_COORD_MAX, LV_ANIM_OFF);
}

static void view_chan_info(const app_snapshot_t* s)
{
    if (s_page_chan >= MC_MAX_CHANNELS || !s->channels[s_page_chan].present) { note("This channel slot is empty."); return; }
    const channel_t* ch = &s->channels[s_page_chan];
    char v[64];
    kv("Name", ch->name);
    kv("Type", chan_kind_name(ch->kind));
    snprintf(v, sizeof(v), "%u", ch->idx);
    kv("Slot on radio", v);
    kv("Muted", chan_muted(ch->name) ? "yes" : "no");
    if (!ch->have_secret) { wrap_note("The key has not been read from the radio yet."); return; }
    char hex[40];
    to_hex(ch->secret, 16, hex);
    kv("Key", hex);
    static char url[160];
    int k = snprintf(url, sizeof(url), "meshcore://channel/add?name=");
    for (const char* p = ch->name; *p && k + 4 < (int)sizeof(url); ++p) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.') url[k++] = (char)c;
        else k += snprintf(url + k, sizeof(url) - k, "%%%02X", c);
    }
    snprintf(url + k, sizeof(url) - k, "&secret=%s", hex);
    section("SCAN WITH THE PHONE APP TO ADD THIS CHANNEL");
    lv_obj_t* holder = box(s_list, 0xFFFFFF);
    lv_obj_set_size(holder, LV_PCT(100), 360);
    lv_obj_t* qr = lv_qrcode_create(holder);
    lv_qrcode_set_size(qr, 320);
    lv_qrcode_set_dark_color(qr, lv_color_hex(0x000000));
    lv_qrcode_set_light_color(qr, lv_color_hex(0xFFFFFF));
    lv_qrcode_update(qr, url, (uint32_t)strlen(url));
    lv_obj_center(qr);
    if (ch->kind == MC_CHAN_PRIVATE) wrap_note("Anyone with this code can read and post in this private channel. Only show it to people you trust.", C_RED);
}

static void reset_from_page_cb(lv_event_t*) { memcpy(s_menu_key, s_page_key, 32); act_reset(0); }

static void view_page(const app_snapshot_t* s)
{
    if (s_page == P_MSG_ROUTE) { view_msg_route(s); return; }
    if (s_page == P_CHAN) { view_chan_info(s); return; }
    int ci = page_contact(s);
    if (ci < 0) { note("This contact is not on the radio any more."); return; }
    const contact_t* c = &s->contacts[ci];
    mc_req_t r;
    ble_transport_req_get(&r);
    switch (s_page) {
    case P_HUB: view_hub(c); break;
    case P_LOGIN: view_login(c); break;
    case P_CONSOLE: view_console(c); break;
    case P_STATUS: {
        const mc_req_t* d = req_block(&r, "status");
        if (d) show_status(s, d);
        lv_obj_t* row = btn_row();
        pill_btn(row, LV_SYMBOL_REFRESH "  Ask again", page_btn_cb, 1, true, 0xFFFFFF, 240);
        auto_btn(row);
        if (s_auto_ask) wrap_note("Each ask uses a little airtime. Stops when you leave this page.");
        hist_draw(c->pubkey, true);
        break;
    }
    case P_TELEM: {
        const mc_req_t* d = req_block(&r, "telemetry");
        if (d && d->len > 8) lpp_show(s, d->data + 8, d->len - 8);
        else if (d) wrap_note("The reply had no readings.");
        lv_obj_t* row = btn_row();
        pill_btn(row, LV_SYMBOL_REFRESH "  Ask again", page_btn_cb, 2, true, 0xFFFFFF, 240);
        { contact_pos_t hp;
          if ((d && s_tel_has_gps) || (contact_best_pos(nullptr, c->pubkey, &hp) && hp.has))
            pill_btn(row, LV_SYMBOL_GPS "  Show on map", admin_cb, AD_MAP, false, C_INK, 240); }
        auto_btn(row);
        if (s_auto_ask) wrap_note("Each ask uses a little airtime. Stops when you leave this page.");
        hist_draw(c->pubkey, false);
        break;
    }
    case P_AVG: {
        login_t* lg = login_find(c->pubkey);
        if (c->type != MC_ADV_SENSOR) wrap_note("Only sensor nodes keep averages. Repeaters do not - use Readings over time instead.", C_RED);
        else if (!lg || (lg->perms & 3) < 1) {
            wrap_note("The sensor only answers this after you log in with a read-only or admin password.", C_RED);
            pill_btn(btn_row(), "Log in", admin_cb, AD_LOGIN, true);
        } else wrap_note("The sensor sends its own lowest, average and highest values for six time slices.");
        lv_obj_t* row = btn_row();
        pill_btn(row, "Last hour", av_range_cb, 3600, s_av_range == 3600, s_av_range == 3600 ? 0xFFFFFF : C_INK, 200);
        pill_btn(row, "Last 6 hours", av_range_cb, 6 * 3600, s_av_range == 6 * 3600, s_av_range == 6 * 3600 ? 0xFFFFFF : C_INK, 220);
        pill_btn(row, "Last 24 hours", av_range_cb, 24 * 3600, s_av_range == 24 * 3600, s_av_range == 24 * 3600 ? 0xFFFFFF : C_INK, 230);
        if (s_av_range && memcmp(s_av_key, c->pubkey, 6) == 0) {
            if (s_av_run) {
                char t[64];
                snprintf(t, sizeof(t), "Asking slice %d of %d...", AV_B - s_av_i, AV_B);
                wrap_note(t, C_BLUE);
            }
            if (r.id == s_page_req && r.kind == RQ_AVG && r.state != RS_DONE) req_block(&r, "averages");
            av_draw();
        } else wrap_note("Pick a time span. Each one sends six small requests, one after another.");
        break;
    }
    case P_HIST: {
        int n = hist_draw(c->pubkey, false) + hist_draw(c->pubkey, true);
        if (!n) wrap_note("Nothing yet. Every time you ask for Telemetry or Status, the values are kept here (until restart) and drawn as charts.");
        lv_obj_t* row = btn_row();
        pill_btn(row, "Telemetry", admin_cb, AD_TELEM, true, 0xFFFFFF, 220);
        if (c->type != MC_ADV_SENSOR) pill_btn(row, "Status", admin_cb, AD_STATUS, false, C_INK, 200);
        break;
    }
    case P_NEIGH: {
        const mc_req_t* d = req_block(&r, "neighbours");
        if (d) show_neigh(s, d);
        pill_btn(btn_row(), LV_SYMBOL_REFRESH "  Ask again", page_btn_cb, 3, true);
        break;
    }
    case P_TRACE: {
        char t[200];
        if (c->path_len < 0) {
            wrap_note("No known route to trace yet. Use Find path, or wait until a message gets through.", C_RED);
            pill_btn(btn_row(), LV_SYMBOL_SHUFFLE "  Find path", admin_cb, AD_PATH, true);
            break;
        }
        path_text((uint8_t)((c->path_len & 63) | ((c->hash_sz > 1 ? c->hash_sz - 1 : 0) << 6)), c->path, t, sizeof(t));
        kv("Route", t);
        const mc_req_t* d = req_block(&r, "trace");
        if (d) show_trace(s, d);
        if (c->type == MC_ADV_CHAT) wrap_note("Companion radios may not answer traces; repeaters do.");
        pill_btn(btn_row(), LV_SYMBOL_REFRESH "  Trace again", page_btn_cb, 4, true);
        break;
    }
    case P_PATH: {
        char t[120];
        if (c->path_len < 0) snprintf(t, sizeof(t), "None yet - messages flood");
        else path_text((uint8_t)((c->path_len & 63) | ((c->hash_sz > 1 ? c->hash_sz - 1 : 0) << 6)), c->path, t, sizeof(t));
        kv("Current route", t);
        if (c->path_len > 0) {
            int hs = c->hash_sz ? c->hash_sz : 1;
            for (int h = 0; h < c->path_len && (h + 1) * hs <= 16; ++h) {
                char nm[48], k[16];
                hop_name(s, c->path + h * hs, hs, nm, sizeof(nm));
                snprintf(k, sizeof(k), "Hop %d", h + 1);
                kv(k, nm);
            }
        }
        if (s_page_req && r.id == s_page_req) {
            section("FIND PATH");
            const mc_req_t* d = req_block(&r, "path");
            if (d) show_found(d);
        }
        lv_obj_t* row = btn_row();
        pill_btn(row, LV_SYMBOL_SHUFFLE "  Find path", page_btn_cb, 5, true, 0xFFFFFF, 240);
        if (c->path_len >= 0) pill_btn(row, LV_SYMBOL_REFRESH "  Reset path", reset_from_page_cb, 0, false, C_INK, 240);
        wrap_note("Find path floods a request; the reply shows the route there and back. Your radio keeps its current route unless you tap Use this path.");
        break;
    }
    default: break;
    }
}

static uint32_t page_sig(const app_snapshot_t* s, uint32_t h)
{
    mc_req_t r;
    ble_transport_req_get(&r);
    h = fnv(h, &s_page, sizeof(s_page));
    h = fnv(h, &r.seq, sizeof(r.seq));
    uint32_t g = ble_transport_cli_gen();
    h = fnv(h, &g, sizeof(g));
    h = fnv(h, &s_pw_save, sizeof(s_pw_save));
    h = fnv(h, s_login, sizeof(s_login));
    if (r.state == RS_WAITING || r.state == RS_QUEUED) { int64_t sec = esp_timer_get_time() / 1000000; h = fnv(h, &sec, sizeof(sec)); }
    h = fnv(h, s->channels, sizeof(s->channels));
    int ci = find_contact(s, s_page_key);
    if (ci >= 0) h = fnv(h, &s->contacts[ci], sizeof(contact_t));
    h = fnv(h, &s->n_contacts, sizeof(s->n_contacts));
    h = fnv(h, &s_n_mute_ch, sizeof(s_n_mute_ch));
    h = fnv(h, &s_route_msg_id, sizeof(s_route_msg_id));
    return h;
}

/* Tap on a contact: repeaters and sensors open their tools, others the chat. */
static void open_contact(int idx)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (idx < 0 || idx >= snap.n_contacts) return;
    uint8_t t = snap.contacts[idx].type;
    if (t == MC_ADV_REPEATER || t == MC_ADV_SENSOR) { memcpy(s_menu_key, snap.contacts[idx].pubkey, 32); open_page(P_HUB, s_menu_key, false); }
    else open_dm(idx);
}

static void map_more(int idx)
{
    if (idx < 0) self_menu();
    else contact_menu(idx);
}

static void room_login_cb(lv_event_t*)
{
    memcpy(s_page_key, s_dm_key, 32);
    s_pw_save = false;
    s_page_req = 0;
    s_page_from = V_CHAT;
    s_page = P_LOGIN;
    s_page_sub = false;
    go(V_PAGE);
}
