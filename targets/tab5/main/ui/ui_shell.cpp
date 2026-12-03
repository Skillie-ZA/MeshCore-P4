// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
/*
 * JC1060-Meshcore UI, styled after the MeshCore phone app.
 * Landscape 1280x720. Light theme, navy app bar, bottom tabs
 * Contacts | Channels | Map, chat bubbles. BLE/protocol untouched.
 */
#include "ui_shell.h"
#include "sdkconfig.h"
#include "contact_pos.h"
#include "fm_invite.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "esp_log.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"

#include "app_state.h"
#include "ble_transport.h"
#include "settings.h"
#ifdef UI_HAS_MBUS
#include "ext_power.h"
#include "m5_gps.h"
#endif
#include "keyboard.h"
#include "lcd_tools.h"
#include "mc_proto.h"
#include "theme.h"
#include "backlight.h"
#include "map_view.h"
#include "route_resolve.h"
#include "route_cache.h"
#include "pkt_tracer.h"
#include "msg_store.h"
#include "emoji.h"
#include "emoji_data.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "esp_random.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <sys/stat.h>
#include "esp_vfs_fat.h"

#define MSG_MAX 133
#define LIST_MAX 80 /* rows drawn at once; search reaches the rest */

#include "esp_heap_caps.h"
/* Snapshots are ~40 KB with 350 contacts: keep them off the stack. */
static app_snapshot_t* snapbuf(void)
{
    static app_snapshot_t* p = nullptr;
    if (!p) p = (app_snapshot_t*)heap_caps_calloc(1, sizeof(app_snapshot_t), MALLOC_CAP_SPIRAM);
    return p;
}

/* V_DEVICE is the Bluetooth page (connection, scan, pair); V_SETTINGS is the footer gear. */
enum { V_CONTACTS = 0, V_CHANNELS = 1, V_MAP = 2, V_FIND = 3, V_TRACER = 4, V_CHAT = 5, V_DEVICE = 6, V_PAGE = 7, V_SETTINGS = 8, V_HOME = 9, V_LIVE = 10, V_GPS = 11, V_COMPASS = 12 };
#define N_TABS 6
#define UI_HAS_DIM 1
#define UI_BOARD_NAME "Tab5-Meshcore"
static int  s_st_focus;  /* 1: Settings at Find My */
static bool s_lk_on;     /* screen locked (ui_lock.inc) */
static bool s_lk_blank;  /* backlight off by the power menu (ui_lock.inc) */
static bool s_idl_view_lock; /* Live View / screensaver padlock: RAM only */
static void act_details(int);
static void act_compass(int);
static void act_follow_leader(int);
static void gps_open(int);
static void heading_feed(const app_snapshot_t* s);
static void gps_fast_tick(const app_snapshot_t* s);
static void gps_advert_tick(void);
static void compass_tick(const app_snapshot_t* s);
static void compass_set_visible(bool on);
static void exp_compass_cb(lv_event_t* e);
static void exp_lead_cb(lv_event_t* e);
static void chan_details(int);

static lv_obj_t* s_appbar;
static lv_obj_t* s_title;
static lv_obj_t* s_sub;
static lv_obj_t* s_back;
static lv_obj_t* s_actions;
static lv_obj_t* s_tool_sort;
static lv_obj_t* s_tool_filter;
static lv_obj_t* s_tool_group;
static lv_obj_t* s_chat_kebab; /* chat header dots: the contact / channel menu */
static lv_obj_t* s_search_wrap;
static lv_obj_t* s_search;
static lv_obj_t* s_list;
static lv_obj_t* s_map;
static lv_obj_t* s_input;
static lv_obj_t* s_compose;
static bool      s_compose_overlay; /* compose over Live View / screensaver */
static lv_obj_t* s_compose_dim;
static lv_obj_t* s_compose_home_in;
static lv_obj_t* s_compose_home_kb;
static int       s_compose_idx_in, s_compose_idx_kb;
static lv_obj_t* s_counter;
static lv_obj_t* s_kb;
static lv_obj_t* s_emoji_key_row;
static lv_obj_t* s_nav;
static lv_obj_t* s_pin_box;
static lv_obj_t* s_pin_lbl;
static lv_obj_t* s_pin_ok;
static lv_obj_t* s_add_box;
static lv_obj_t* s_add_ta;
static lv_obj_t* s_add_msg;
static lv_obj_t* s_kbd_target;
#ifdef UI_SELFTEST
static bool s_st_osk; /* self-test: show the on-screen keyboard even with a hardware keyboard, to measure it */
#define OSK_FORCED s_st_osk
#else
#define OSK_FORCED false
#endif

static int      s_view = V_HOME;
static int      s_tab = V_HOME;
static bool     s_dirty = true;
static bool     s_auto_device = true;
static uint32_t s_gen = 0xffffffffu;
static bool     s_pin_for_connect;
static char     s_digits[8];
static uint8_t  s_pick_addr[6];
static uint8_t  s_pick_type;
static char     s_pick_name[MC_NAME_LEN];
static int      s_dm = -1;
static uint8_t  s_channel;
static bool     s_shift;      /* next letter upper case */
static bool     s_caps;       /* caps lock */
static int64_t  s_shift_tap_us;
#define MAX_KBDS 3
static lv_obj_t* s_kb_letters[MAX_KBDS][26];
static lv_obj_t* s_kb_shift[MAX_KBDS];
static int      s_n_kbds;
/* ts is the newest message time that was on screen. id is that message's local id.
 * The id is what "unread" uses: a radio with no clock sends ts 0, and opening a
 * chat used to store "now", so a real message was never newer than seen. */
typedef struct { uint8_t k[6]; uint32_t ts; uint32_t id; } seen_t;
static seen_t   s_seen[MC_MAX_CONTACTS];
static int      s_n_seen;
static uint32_t s_seen_ch[MC_MAX_CHANNELS];
static uint32_t s_seen_ch_id[MC_MAX_CHANNELS];
enum { CS_RECENT = 0, CS_NAME = 1, CS_TYPE = 2, CS_DIST = 3, CS_SNR = 4 };
enum { CF_ALL = 0, CF_CHAT = 1, CF_REP = 2, CF_ROOM = 3, CF_SENS = 4, CF_FAV = 5 };
static uint8_t  s_csort;   /* contacts list order */
static uint8_t  s_cgroup;  /* 1: section headers by type */
static uint8_t  s_cfilter; /* CF_*: which contacts the list shows */
static bool     s_seen_dirty;
static int64_t  s_seen_saved_us;
#define MAX_FAV 64
static uint8_t  s_fav[MAX_FAV][6];
static int      s_n_fav;
static uint8_t  s_dm_key[32];      /* contact of the open chat (index can move) */
static int      s_unread_dm_total, s_unread_ch_total;
static int      s_msg_max = 160;
static int      s_compose_mode;     /* 0 chat, 1 remote console, 2 password */
static bool     s_chat_room;        /* open chat is a room server */
static int compose_max(void) { return s_compose_mode == 2 ? 15 : s_compose_mode == 1 ? 150 : s_msg_max; }

/* defined in ui_pages.inc */
static void compose_setup(void);
static void idle_dismiss(void);
static bool idle_up(void);
static bool on_live_chrome(void);
static bool gf_open(void);
static void compose_overlay_close(void);
static void compose_overlay_place(void);
static void live_compose_open_dm(int idx, const char* prefill);
static void live_compose_open_channel(uint8_t ch, const char* prefill);
static void live_compose_from_msg(void);
static void compose_prefill(const char* t);
static bool page_input(void);
static void page_back(void);
static void page_send(const char* text);
static void my_advert_menu(int);
static void flash(const char* t);
static bool gf_open(void);
static lv_obj_t* gf_target(void);
static void gf_enter(void);
static bool is_muted(const uint8_t* k);
static bool chan_muted(const char* name);
/* Find My (ui_findmy.inc) */
static bool fm_has_group(void);
static bool fm_is_member(const uint8_t* k);
static void act_fm_toggle(int);
static void act_fm_invite(int);
static void fm_on_channel_added(const char* name, const uint8_t* key, uint8_t kind, uint8_t idx);
static bool fm_invite_is(const mc_msg_t* m);
static void fm_invite_open(uint32_t id);
static void fm_invite_btn_cb(lv_event_t* e);
static bool ch_link_is(const mc_msg_t* m);
static void ch_join_open(uint32_t id);
static bool online(const app_snapshot_t* s);
static bool s_fm_share;                      /* sharing my location (RAM only) */
static char s_fm_ch[MC_NAME_LEN] = "find-my"; /* Find My group channel name */
static uint32_t fnv(uint32_t h, const void* p, size_t n);
static const char* chan_kind_name(uint8_t kind);

static void pin_key_cb_digit(char c);
static void add_confirm(void);
static void show_kb(lv_obj_t* target);
static void map_nav_badges(void);

/* ---------- helpers ---------- */

/* Only touch a label when its text really changes: lv_label_set_text always
 * re-renders, and the top bar was being redrawn every 300 ms tick. */
static void set_lbl(lv_obj_t* l, const char* t)
{
    if (!l || !t) return;
    const char* cur = lv_label_get_text(l);
    if (cur && strcmp(cur, t) == 0) return;
    lv_label_set_text(l, t);
}

static void plain(lv_obj_t* o, uint32_t bg)
{
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_text_color(o, lv_color_hex(C_INK), 0);
    lv_obj_set_style_text_font(o, FONT_BODY, 0);
}

static lv_obj_t* box(lv_obj_t* parent, uint32_t bg)
{
    lv_obj_t* o = lv_obj_create(parent);
    plain(o, bg);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t* label(lv_obj_t* parent, const char* t, const lv_font_t* f, uint32_t col)
{
    lv_obj_t* l = lv_label_create(parent);
    set_lbl(l, t);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    return l;
}

static lv_obj_t* make_btn(lv_obj_t* parent, const char* text, int w, int h, uint32_t bg, uint32_t fg,
                          lv_event_cb_t cb, void* ud, const lv_font_t* f = FONT_BODY)
{
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    plain(b, bg);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_t* l = label(b, text, f, fg);
    lv_obj_center(l);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}

static void hexkey(const uint8_t* k, char* out, size_t n)
{
    snprintf(out, n, "<%02x%02x%02x%02x...%02x%02x%02x%02x>", k[0], k[1], k[2], k[3], k[28], k[29], k[30], k[31]);
}

static void fmt_time(uint32_t ts, char* out, size_t n)
{
    if (ts < 1600000000u) { snprintf(out, n, "-"); return; }
    time_t t = (time_t)ts;
    time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&t, &tm);
    if (now > 1600000000 && now - t > 86400) strftime(out, n, "%d %b %H:%M", &tm);
    else strftime(out, n, "%H:%M", &tm);
}

static int batt_pct(uint16_t mv)
{
    if (!mv) return -1;
    int p = ((int)mv - 3300) * 100 / (4200 - 3300);
    return p < 0 ? 0 : p > 100 ? 100 : p;
}

static void mark(void) { s_dirty = true; }

static bool is_in(const mc_msg_t* m) { return m->kind == MC_MSG_CHANNEL || m->kind == MC_MSG_DM_IN; }

/* Last-read time per contact (keyed by key prefix) and per channel slot, kept in NVS. */
typedef struct { uint8_t k[6]; uint32_t ts; } seen_v1_t; /* NVS "seen" from older builds: 6 + pad + ts */
static_assert(sizeof(seen_v1_t) == 12, "old seen record");
static_assert(sizeof(seen_t) == 16, "seen record");

static void seen_pair(const uint8_t* k, uint32_t* ts, uint32_t* id)
{
    *ts = 0;
    *id = 0;
    if (!k) return;
    for (int i = 0; i < s_n_seen; ++i)
        if (memcmp(s_seen[i].k, k, 6) == 0) { *ts = s_seen[i].ts; *id = s_seen[i].id; return; }
}

static void seen_set(const uint8_t* k, uint32_t ts, uint32_t id)
{
    for (int i = 0; i < s_n_seen; ++i)
        if (memcmp(s_seen[i].k, k, 6) == 0) {
            if (s_seen[i].ts != ts || s_seen[i].id != id) { s_seen[i].ts = ts; s_seen[i].id = id; s_seen_dirty = true; }
            return;
        }
    if (s_n_seen >= MC_MAX_CONTACTS) { memmove(&s_seen[0], &s_seen[1], sizeof(seen_t) * (MC_MAX_CONTACTS - 1)); s_n_seen--; }
    memcpy(s_seen[s_n_seen].k, k, 6);
    s_seen[s_n_seen].ts = ts;
    s_seen[s_n_seen].id = id;
    s_n_seen++;
    s_seen_dirty = true;
}

/* seen_id set: anything with a greater local id is new, even when the radio clock is 0.
 * No id yet (older firmware): a timestamp of 0 still counts, because it can never be
 * greater than the wall-clock value opening the chat used to store. */
static bool is_unread(uint32_t ts, uint32_t id, uint32_t seen_ts, uint32_t seen_id)
{
    if (!id) return false;
    if (seen_id) return id > seen_id;
    if (!ts) return true;
    return ts > seen_ts;
}

static void prefs_load(void)
{
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof(s_seen);
    if (nvs_get_blob(h, "seen2", s_seen, &n) == ESP_OK && n >= sizeof(seen_t) && n % sizeof(seen_t) == 0)
        s_n_seen = (int)(n / sizeof(seen_t));
    else {
        /* 350 records is 4 KB. app_main's stack is 3584 bytes, so this must not be a local:
         * the first boot of this image has no "seen2" yet and would overflow into a blue screen. */
        static seen_v1_t old[MC_MAX_CONTACTS];
        n = sizeof(old);
        if (nvs_get_blob(h, "seen", old, &n) == ESP_OK) {
            int c = (int)(n / sizeof(seen_v1_t));
            if (c > MC_MAX_CONTACTS) c = MC_MAX_CONTACTS;
            for (int i = 0; i < c; ++i) {
                if (!old[i].ts && !old[i].k[0]) continue;
                memcpy(s_seen[s_n_seen].k, old[i].k, 6);
                s_seen[s_n_seen].ts = old[i].ts;
                s_seen[s_n_seen].id = 0;
                s_n_seen++;
            }
        }
    }
    n = sizeof(s_seen_ch);
    nvs_get_blob(h, "seen_ch", s_seen_ch, &n);
    n = sizeof(s_seen_ch_id);
    nvs_get_blob(h, "chid", s_seen_ch_id, &n);
    n = sizeof(s_fav);
    if (nvs_get_blob(h, "fav", s_fav, &n) == ESP_OK) s_n_fav = (int)(n / 6);
    uint8_t u = 0;
    if (nvs_get_u8(h, "csort", &u) == ESP_OK && u <= CS_SNR) s_csort = u;
    u = 0;
    if (nvs_get_u8(h, "cgrp", &u) == ESP_OK) s_cgroup = u ? 1 : 0;
    u = 0;
    if (nvs_get_u8(h, "cflt", &u) == ESP_OK && u <= CF_FAV) s_cfilter = u;
    nvs_close(h);
}

static void prefs_save(void)
{
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READWRITE, &h) != ESP_OK) return;
    if (s_n_seen) nvs_set_blob(h, "seen2", s_seen, sizeof(seen_t) * s_n_seen);
    nvs_set_blob(h, "seen_ch", s_seen_ch, sizeof(s_seen_ch));
    nvs_set_blob(h, "chid", s_seen_ch_id, sizeof(s_seen_ch_id));
    nvs_set_blob(h, "fav", s_fav, 6 * (s_n_fav ? s_n_fav : 0) + (s_n_fav ? 0 : 1));
    nvs_set_u8(h, "csort", s_csort);
    nvs_set_u8(h, "cgrp", s_cgroup);
    nvs_set_u8(h, "cflt", s_cfilter);
    nvs_commit(h);
    nvs_close(h);
    s_seen_dirty = false;
    s_seen_saved_us = esp_timer_get_time();
}

static bool is_fav(const uint8_t* k)
{
    for (int i = 0; i < s_n_fav; ++i) if (memcmp(s_fav[i], k, 6) == 0) return true;
    return false;
}

static void toggle_fav(const uint8_t* k)
{
    for (int i = 0; i < s_n_fav; ++i)
        if (memcmp(s_fav[i], k, 6) == 0) {
            memmove(s_fav[i], s_fav[i + 1], 6 * (s_n_fav - i - 1));
            s_n_fav--;
            prefs_save();
            return;
        }
    if (s_n_fav < MAX_FAV) memcpy(s_fav[s_n_fav++], k, 6);
    prefs_save();
}

static int unread_dm(const app_snapshot_t* s, int ci)
{
    uint32_t st, sid;
    seen_pair(s->contacts[ci].pubkey, &st, &sid);
    int n = 0;
    for (int i = 0; i < s->n_msgs; ++i) {
        const mc_msg_t* m = &s->msgs[i];
        if (m->kind == MC_MSG_DM_IN && memcmp(m->prefix, s->contacts[ci].pubkey, 6) == 0 && is_unread(m->ts, m->id, st, sid)) n++;
    }
    return n;
}

static void count_unread(const app_snapshot_t* s)
{
    int dm = 0, ch = 0;
    for (int i = 0; i < s->n_msgs; ++i) {
        const mc_msg_t* m = &s->msgs[i];
        if (m->kind == MC_MSG_DM_IN && !is_muted(m->prefix)) {
            uint32_t st, sid;
            seen_pair(m->prefix, &st, &sid);
            if (is_unread(m->ts, m->id, st, sid)) dm++;
        } else if (m->kind == MC_MSG_CHANNEL && m->chan < MC_MAX_CHANNELS && s->channels[m->chan].present &&
                   is_unread(m->ts, m->id, s_seen_ch[m->chan], s_seen_ch_id[m->chan]) &&
                   !chan_muted(s->channels[m->chan].name)) ch++;
    }
    s_unread_dm_total = dm;
    s_unread_ch_total = ch;
}

static int find_contact(const app_snapshot_t* s, const uint8_t* key)
{
    for (int i = 0; i < s->n_contacts; ++i) if (memcmp(s->contacts[i].pubkey, key, 32) == 0) return i;
    return -1;
}

static int unread_ch(const app_snapshot_t* s, uint8_t ch)
{
    int n = 0;
    for (int i = 0; i < s->n_msgs; ++i) {
        const mc_msg_t* m = &s->msgs[i];
        if (m->kind == MC_MSG_CHANNEL && m->chan == ch && is_unread(m->ts, m->id, s_seen_ch[ch], s_seen_ch_id[ch])) n++;
    }
    return n;
}

/* ---------- PIN pad (unchanged behaviour, light look) ---------- */

static void set_digits(const char* s)
{
    snprintf(s_digits, sizeof(s_digits), "%s", s ? s : "");
    if (s_pin_lbl) set_lbl(s_pin_lbl, s_digits[0] ? s_digits : "------");
    if (s_pin_ok) {
        bool full = strlen(s_digits) == 6;
        lv_obj_set_style_bg_color(s_pin_ok, lv_color_hex(full ? C_BLUE : C_KBD), 0);
    }
}

static void show_pin(bool on, bool for_connect)
{
    if (on) s_pin_for_connect = for_connect;
    if (!s_pin_box) return;
    if (on) {
        if (lv_obj_has_flag(s_pin_box, LV_OBJ_FLAG_HIDDEN)) set_digits("");
        lv_obj_remove_flag(s_pin_box, LV_OBJ_FLAG_HIDDEN);
    } else lv_obj_add_flag(s_pin_box, LV_OBJ_FLAG_HIDDEN);
}

static void pin_accept(void)
{
    if (strlen(s_digits) != 6) return;
    uint32_t pin = 0;
    for (const char* p = s_digits; *p; ++p)
        if (*p >= '0' && *p <= '9') pin = pin * 10u + (uint32_t)(*p - '0');
    bool for_connect = s_pin_for_connect;
    ESP_LOGI("ui", "pin ok connect=%d", (int)for_connect);
    show_pin(false, false);
    if (for_connect) ble_transport_connect(s_pick_addr, s_pick_type, pin, s_pick_name);
    else ble_transport_submit_pin(pin);
}

static void pin_key_cb(lv_event_t* e)
{
    const char* k = (const char*)lv_event_get_user_data(e);
    if (!k) return;
    if (k[0] == 'X') { show_pin(false, false); return; }
    if (k[0] == 'C') { set_digits(""); return; }
    pin_key_cb_digit(k[0]);
}

/* ---------- navigation ---------- */

static void contacts_fill_stop(void);
static void list_drop_arm(void);

static void go(int v)
{
    if (s_idl_view_lock && v != s_view) {
        flash("Hold the padlock to unlock");
        return;
    }
    /* The row filler runs every 20 ms. Leave it going and a tab change keeps
     * building contact rows under the next screen. Dropping starts here and
     * finishes on that timer, so a tap on a row is not deleted mid-event. */
    if (v != s_view) list_drop_arm();
    if (v != V_CONTACTS) contacts_fill_stop();
    if (idle_up() && v != s_view) idle_dismiss();
    if (s_compose_overlay && v != s_view) compose_overlay_close();
    s_view = v;
    if (v <= V_FIND || v == V_HOME || v == V_TRACER || v == V_LIVE) s_tab = v; /* Back from a chat / page returns here */
    compose_setup();
    /* Chats open with the keyboard hidden so the messages can be read; it comes up only when the input box
     * is tapped (compose_cb). Remote console / password pages still open ready to type. */
    if (!s_compose_overlay && !page_input() && s_kbd_target == s_compose) s_kbd_target = nullptr;
    if (page_input()) s_kbd_target = s_compose;
    else if (s_kbd_target == s_search && v != V_CONTACTS) s_kbd_target = nullptr;
    s_auto_device = false;
    mark();
}

static void nav_cb(lv_event_t* e) { go((int)(intptr_t)lv_event_get_user_data(e)); }
static void back_cb(lv_event_t*) { if (s_view == V_PAGE) page_back(); else go(s_tab); }
static void settings_cb(lv_event_t*) { go(V_SETTINGS); }
static void advert_cb(lv_event_t*) { my_advert_menu(0); }
static void scan_cb(lv_event_t*) { ble_transport_scan(); }
static void forget_cb(lv_event_t*)
{
    uint8_t addr[6] = {};
    ble_transport_forget(addr);
}

static void open_dm(int idx)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (idx < 0 || idx >= snap.n_contacts) return;
    s_dm = idx;
    memcpy(s_dm_key, snap.contacts[idx].pubkey, 32);
    s_msg_max = MC_MAX_TEXT;
    lv_textarea_set_max_length(s_compose, s_msg_max);
    go(V_CHAT);
}

static void open_channel(uint8_t ch)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    s_channel = ch;
    s_dm = -1;
    /* the radio sends "<name>: <text>" inside the same 160 bytes */
    s_msg_max = MC_MAX_TEXT - (int)strlen(snap.self.name) - 2;
    if (s_msg_max < 40) s_msg_max = 40;
    lv_textarea_set_max_length(s_compose, s_msg_max);
    go(V_CHAT);
}

static void open_contact(int idx);
static void contact_pick_cb(lv_event_t* e) { open_contact((int)(intptr_t)lv_event_get_user_data(e)); }

static void channel_pick_cb(lv_event_t* e) { open_channel((uint8_t)(intptr_t)lv_event_get_user_data(e)); }

static void scan_pick_cb(lv_event_t* e)
{
    intptr_t idx = (intptr_t)lv_event_get_user_data(e);
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (idx < 0 || idx >= snap.n_scan) return;
    memcpy(s_pick_addr, snap.scan[idx].addr, 6);
    s_pick_type = snap.scan[idx].addr_type;
    snprintf(s_pick_name, sizeof(s_pick_name), "%s", snap.scan[idx].name);
    set_digits("");
    show_pin(true, true);
}

/* ---------- channel form (add / edit) ---------- */

static const uint8_t k_public_key[16] = { 0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd, 0xea, 0x6a,
                                          0xc9, 0xe5, 0xed, 0xba, 0xa1, 0x15, 0xcd, 0x72 };
static lv_obj_t* s_form_title;
static lv_obj_t* s_form_name;
static lv_obj_t* s_form_key;
static lv_obj_t* s_form_keyrow;
static lv_obj_t* s_form_keyinfo;
static lv_obj_t* s_form_seg[3];
static lv_obj_t* s_form_del;
static int       s_form_idx = -1;  /* -1 = new */
static int       s_form_kind = 1;  /* 0 public, 1 hashtag, 2 private */

static void to_hex(const uint8_t* b, int n, char* out)
{
    static const char* hx = "0123456789abcdef";
    for (int i = 0; i < n; ++i) { out[2 * i] = hx[b[i] >> 4]; out[2 * i + 1] = hx[b[i] & 15]; }
    out[2 * n] = 0;
}

static bool from_hex(const char* s, uint8_t* out, int n)
{
    int j = 0;
    for (const char* p = s; *p && j < 2 * n; ++p) {
        char c = *p;
        int v;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else if (c == ' ' || c == ':') continue;
        else return false;
        if (j & 1) out[j / 2] |= (uint8_t)v; else out[j / 2] = (uint8_t)(v << 4);
        j++;
    }
    return j == 2 * n;
}

static void hashtag_name(const char* in, char* out, size_t cap)
{
    while (*in == ' ') in++;
    if (in[0] == '#') snprintf(out, cap, "%s", in);
    else snprintf(out, cap, "#%s", in);
    size_t n = strlen(out);
    while (n && out[n - 1] == ' ') out[--n] = 0;
    for (char* c = out; *c; ++c) if (*c >= 'A' && *c <= 'Z') *c += 32;
}

static void form_refresh(void)
{
    for (int i = 0; i < 3; ++i) {
        bool on = i == s_form_kind;
        lv_obj_set_style_bg_color(s_form_seg[i], lv_color_hex(on ? C_BLUE : C_SURF), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(s_form_seg[i], 0), lv_color_hex(on ? 0xFFFFFF : C_INK), 0);
    }
    char hex[40];
    if (s_form_kind == 0) {
        lv_textarea_set_placeholder_text(s_form_name, "Public");
        lv_obj_add_flag(s_form_keyrow, LV_OBJ_FLAG_HIDDEN);
        to_hex(k_public_key, 16, hex);
        char t[80];
        snprintf(t, sizeof(t), "Shared public key %s", hex);
        set_lbl(s_form_keyinfo, t);
    } else if (s_form_kind == 1) {
        lv_textarea_set_placeholder_text(s_form_name, "#channel-name");
        lv_obj_add_flag(s_form_keyrow, LV_OBJ_FLAG_HIDDEN);
        char nm[40];
        hashtag_name(lv_textarea_get_text(s_form_name), nm, sizeof(nm));
        uint8_t h[32];
        mbedtls_sha256((const unsigned char*)nm, strlen(nm), h, 0);
        to_hex(h, 16, hex);
        char t[96];
        snprintf(t, sizeof(t), "Key from name %s:\n%s", nm, hex);
        set_lbl(s_form_keyinfo, strlen(nm) > 1 ? t : "Anyone who knows the name can join.");
    } else {
        lv_textarea_set_placeholder_text(s_form_name, "Channel name");
        lv_obj_remove_flag(s_form_keyrow, LV_OBJ_FLAG_HIDDEN);
        set_lbl(s_form_keyinfo, "32 hex characters. Share the key with members.");
    }
}

static void form_focus_cb(lv_event_t* e)
{
    s_add_ta = (lv_obj_t*)lv_event_get_target(e);
}

static void form_name_changed_cb(lv_event_t*) { if (s_form_kind == 1) form_refresh(); }

static void form_seg_cb(lv_event_t* e)
{
    s_form_kind = (int)(intptr_t)lv_event_get_user_data(e);
    form_refresh();
}

static void form_gen_cb(lv_event_t*)
{
    uint8_t k[16];
    esp_fill_random(k, sizeof(k));
    char hex[40];
    to_hex(k, 16, hex);
    lv_textarea_set_text(s_form_key, hex);
}

static void show_form(int idx, const channel_t* ch)
{
    s_form_idx = idx;
    lv_textarea_set_text(s_form_name, "");
    lv_textarea_set_text(s_form_key, "");
    set_lbl(s_add_msg, " ");
    s_form_kind = 1;
    if (ch && ch->present) {
        lv_textarea_set_text(s_form_name, ch->name);
        s_form_kind = ch->kind == MC_CHAN_PUBLIC ? 0 : ch->kind == MC_CHAN_HASHTAG ? 1 : 2;
        if (ch->have_secret) {
            char hex[40];
            to_hex(ch->secret, 16, hex);
            lv_textarea_set_text(s_form_key, hex);
        }
    }
    set_lbl(s_form_title, idx < 0 ? "Add Channel" : "Edit Channel");
    if (idx < 0) lv_obj_add_flag(s_form_del, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_form_del, LV_OBJ_FLAG_HIDDEN);
    s_add_ta = s_form_name;
    form_refresh();
    lv_obj_remove_flag(s_add_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_add_box);
}

static void show_add(bool on)
{
    if (on) show_form(-1, nullptr);
    else lv_obj_add_flag(s_add_box, LV_OBJ_FLAG_HIDDEN);
}
static void add_open_cb(lv_event_t*) { show_add(true); }
static void add_cancel_cb(lv_event_t*) { show_add(false); }
static void add_ok_cb(lv_event_t*) { add_confirm(); }

static const char* chan_err(int rc)
{
    if (rc == 2) return "No free channel slot";
    if (rc == 3) return "Not connected";
    if (rc == 4) return "Enter a channel name";
    if (rc == 5) return "Still reading channels - try again";
    if (rc == 6) return "Name is too long (31 max)";
    return "Could not save channel";
}

static void norm_chan(const char* in, char* out, size_t n)
{
    while (*in == '#' || *in == ' ') in++;
    size_t j = 0;
    for (; *in && j + 1 < n; ++in) out[j++] = (char)tolower((unsigned char)*in);
    while (j && out[j - 1] == ' ') j--;
    out[j] = 0;
}

static void add_confirm(void)
{
    char name[40];
    uint8_t key[16] = {};
    uint8_t kind;
    const char* raw = lv_textarea_get_text(s_form_name);
    if (s_form_kind == 0) {
        snprintf(name, sizeof(name), "%s", raw[0] ? raw : "Public");
        memcpy(key, k_public_key, 16);
        kind = MC_CHAN_PUBLIC;
    } else if (s_form_kind == 1) {
        hashtag_name(raw, name, sizeof(name));
        if (strlen(name) < 2) { set_lbl(s_add_msg, "Enter a channel name"); return; }
        uint8_t h[32];
        mbedtls_sha256((const unsigned char*)name, strlen(name), h, 0);
        memcpy(key, h, 16);
        kind = MC_CHAN_HASHTAG;
    } else {
        snprintf(name, sizeof(name), "%s", raw);
        if (!name[0]) { set_lbl(s_add_msg, "Enter a channel name"); return; }
        if (!from_hex(lv_textarea_get_text(s_form_key), key, 16)) {
            set_lbl(s_add_msg, "Key must be 32 hex characters (tap Generate)");
            return;
        }
        kind = MC_CHAN_PRIVATE;
    }
    {   /* no duplicate names (case-insensitive, '#' ignored) or keys */
        app_snapshot_t& snap = *snapbuf();
        app_state_snapshot(&snap);
        char want[40];
        norm_chan(name, want, sizeof(want));
        for (int i = 0; i < MC_MAX_CHANNELS; ++i) {
            const channel_t* c = &snap.channels[i];
            if (!c->present || i == s_form_idx) continue;
            char have[40];
            norm_chan(c->name, have, sizeof(have));
            bool same_key = (c->have_secret && memcmp(c->secret, key, 16) == 0) ||
                            (kind == MC_CHAN_PUBLIC && c->kind == MC_CHAN_PUBLIC);
            if (strcmp(have, want) == 0 || same_key) {
                char msg[96];
                snprintf(msg, sizeof(msg), "You already have this channel (\"%.30s\")", c->name);
                set_lbl(s_add_msg, msg);
                return;
            }
        }
    }
    uint8_t idx = 0;
    int rc = ble_transport_set_channel(s_form_idx, name, key, kind, &idx);
    if (rc == 0) {
        show_add(false);
        open_channel(idx);
        fm_on_channel_added(name, key, kind, idx); /* find-my invite entered: offer Join */
        return;
    }
    set_lbl(s_add_msg, chan_err(rc));
}

/* ---------- compose / keyboard ---------- */

/* Limits are in UTF-8 bytes (an emoji is 4), not characters. */
static void byte_limit_cb(lv_event_t* e)
{
    lv_obj_t* ta = (lv_obj_t*)lv_event_get_target(e);
    const char* ins = (const char*)lv_event_get_param(e);
    if (!ins) return;
    int max = ta == s_compose ? compose_max() : ((int)lv_textarea_get_max_length(ta) > 31 ? (int)lv_textarea_get_max_length(ta) : 31);
    if ((int)(strlen(lv_textarea_get_text(ta)) + strlen(ins)) > max) lv_textarea_set_insert_replace(ta, "");
}

static void update_counter(void)
{
    if (!s_counter || !s_compose) return;
    char b[16];
    snprintf(b, sizeof(b), "%u/%d", (unsigned)strlen(lv_textarea_get_text(s_compose)), compose_max());
    set_lbl(s_counter, b);
}


static void compose_overlay_close(void)
{
    if (!s_compose_overlay && !s_compose_dim) return;
    s_compose_overlay = false;
    if (s_kbd_target == s_compose) show_kb(nullptr);
    if (s_compose_dim) { lv_obj_delete(s_compose_dim); s_compose_dim = nullptr; }
    if (s_input && s_compose_home_in) {
        lv_obj_remove_flag(s_input, LV_OBJ_FLAG_FLOATING);
        lv_obj_set_parent(s_input, s_compose_home_in);
        lv_obj_move_to_index(s_input, s_compose_idx_in);
        s_compose_home_in = nullptr;
    }
    if (s_kb && s_compose_home_kb) {
        lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_FLOATING);
        lv_obj_set_parent(s_kb, s_compose_home_kb);
        lv_obj_move_to_index(s_kb, s_compose_idx_kb);
        s_compose_home_kb = nullptr;
    }
    if (s_compose) lv_textarea_set_text(s_compose, "");
    update_counter();
    mark();
}

static void compose_dim_cb(lv_event_t* e)
{
    if (lv_event_get_target(e) == lv_event_get_current_target(e))
        compose_overlay_close();
}

static void compose_overlay_place(void)
{
    if (!s_input || !s_kb) return;
    if (!s_compose_home_in) {
        s_compose_home_in = lv_obj_get_parent(s_input);
        s_compose_idx_in = lv_obj_get_index(s_input);
        s_compose_home_kb = lv_obj_get_parent(s_kb);
        s_compose_idx_kb = lv_obj_get_index(s_kb);
    }
    lv_obj_t* top = lv_layer_top();
    if (!s_compose_dim) {
        s_compose_dim = lv_obj_create(top);
        plain(s_compose_dim, 0x000000);
        lv_obj_set_style_bg_opa(s_compose_dim, LV_OPA_40, 0);
        lv_obj_set_size(s_compose_dim, LV_PCT(100), LV_PCT(100));
        lv_obj_add_flag(s_compose_dim, LV_OBJ_FLAG_FLOATING);
        lv_obj_set_pos(s_compose_dim, 0, 0);
        lv_obj_add_event_cb(s_compose_dim, compose_dim_cb, LV_EVENT_CLICKED, nullptr);
    }
    lv_obj_set_parent(s_kb, top);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_FLOATING);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_parent(s_input, top);
    lv_obj_add_flag(s_input, LV_OBJ_FLAG_FLOATING);
    lv_obj_remove_flag(s_input, LV_OBJ_FLAG_HIDDEN);
    lv_obj_update_layout(s_kb);
    lv_obj_align_to(s_input, s_kb, LV_ALIGN_OUT_TOP_MID, 0, 0);
    lv_obj_move_foreground(s_compose_dim);
    lv_obj_move_foreground(s_input);
    lv_obj_move_foreground(s_kb);
    if (s_compose_overlay) s_kbd_target = s_compose;
}


/* Keep the compose overlay on top without reparenting or realigning
 * (those steal focus and make the textarea jump). */
static void compose_overlay_keep(void)
{
    if (!s_compose_overlay || !s_input || !s_kb) return;
    if (!s_compose_dim || lv_obj_get_parent(s_kb) != lv_layer_top()) {
        compose_overlay_place();
        return;
    }
    if (s_kbd_target != s_compose) s_kbd_target = s_compose;
    lv_obj_t* top = lv_layer_top();
    uint32_t n = lv_obj_get_child_count(top);
    if (n >= 3 && lv_obj_get_child(top, n - 1) == s_kb &&
        lv_obj_get_child(top, n - 2) == s_input &&
        lv_obj_get_child(top, n - 3) == s_compose_dim)
        return;
    lv_obj_move_foreground(s_compose_dim);
    lv_obj_move_foreground(s_input);
    lv_obj_move_foreground(s_kb);
}


static bool live_compose_ready(void)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (!online(&snap)) { flash("Not connected to a radio"); return false; }
    return true;
}

static void live_compose_open_dm(int idx, const char* prefill)
{
    if (!live_compose_ready()) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (idx < 0 || idx >= snap.n_contacts) return;
    s_dm = idx;
    memcpy(s_dm_key, snap.contacts[idx].pubkey, 32);
    s_msg_max = MC_MAX_TEXT;
    lv_textarea_set_max_length(s_compose, s_msg_max);
    compose_setup();
    if (prefill && prefill[0]) compose_prefill(prefill);
    else { lv_textarea_set_text(s_compose, ""); update_counter(); }
    s_compose_overlay = true;
    show_kb(s_compose);
    compose_overlay_place();
    lv_display_trigger_activity(nullptr);
    mark();
}

static void live_compose_open_channel(uint8_t ch, const char* prefill)
{
    if (!live_compose_ready()) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    s_channel = ch;
    s_dm = -1;
    s_msg_max = MC_MAX_TEXT - (int)strlen(snap.self.name) - 2;
    if (s_msg_max < 40) s_msg_max = 40;
    lv_textarea_set_max_length(s_compose, s_msg_max);
    compose_setup();
    if (prefill && prefill[0]) compose_prefill(prefill);
    else { lv_textarea_set_text(s_compose, ""); update_counter(); }
    s_compose_overlay = true;
    show_kb(s_compose);
    compose_overlay_place();
    lv_display_trigger_activity(nullptr);
    mark();
}

static void send_cb(lv_event_t*)
{
    const char* text = lv_textarea_get_text(s_compose);
    if (s_view == V_PAGE) { if (page_input()) page_send(text ? text : ""); return; }
    if (!text || !text[0]) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (s_dm != -1) { if (find_contact(&snap, s_dm_key) >= 0) ble_transport_send_dm(s_dm_key, text); else return; }
    else ble_transport_send_channel(s_channel, text);
    lv_textarea_set_text(s_compose, "");
    update_counter();
    if (s_kbd_target == s_compose) show_kb(nullptr); /* back to reading the chat */
    if (s_compose_overlay) compose_overlay_close();
}

/* Letter labels follow Shift/Caps; Shift key: blue = one letter, navy = locked. */
static void shift_refresh(void)
{
    static char up[26][2], lo[26][2];
    bool upper = s_shift || s_caps;
    for (int i = 0; i < 26; ++i) { up[i][0] = (char)('A' + i); lo[i][0] = (char)('a' + i); }
    for (int k = 0; k < s_n_kbds; ++k) {
        for (int i = 0; i < 26; ++i)
            if (s_kb_letters[k][i]) set_lbl(lv_obj_get_child(s_kb_letters[k][i], 0), upper ? up[i] : lo[i]);
        lv_obj_t* b = s_kb_shift[k];
        if (!b) continue;
        uint32_t bg = s_caps ? C_NAVY : s_shift ? C_BLUE : C_SURF;
        uint32_t fg = (s_caps || s_shift) ? 0xFFFFFF : C_INK;
        lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_hex(fg), 0);
        lv_obj_set_style_border_width(b, s_caps ? 3 : 0, 0);
        lv_obj_set_style_border_side(b, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_color(b, lv_color_hex(0xFFFFFF), 0);
    }
}

/* Tap: one capital. Double tap or long press: caps lock. Tap again: off. */
static void shift_cb(lv_event_t* e)
{
    lv_event_code_t code = lv_event_get_code(e);
    int64_t now = esp_timer_get_time();
    if (code == LV_EVENT_LONG_PRESSED) { s_caps = true; s_shift = false; s_shift_tap_us = 0; shift_refresh(); return; }
    if (code != LV_EVENT_SHORT_CLICKED) return;
    if (s_caps) { s_caps = false; s_shift = false; }
    else if (s_shift && now - s_shift_tap_us < 450000) { s_caps = true; s_shift = false; }
    else s_shift = !s_shift;
    s_shift_tap_us = now;
    shift_refresh();
}

static void apply_key(lv_obj_t* ta, const char* k)
{
    if (!ta) return;
    if (strcmp(k, "DEL") == 0) lv_textarea_delete_char(ta);
    else if (strcmp(k, "SHIFT") == 0) { /* handled in shift_cb */ }
    else if (strcmp(k, "SPACE") == 0) lv_textarea_add_text(ta, " ");
    else if (strcmp(k, "ENTER") == 0) {
        if (ta == s_add_ta) add_confirm();
        else if (gf_open() && ta == gf_target()) gf_enter();
        else if (ta == s_compose) send_cb(nullptr);
        else show_kb(nullptr);
    } else {
        char c[2] = { k[0], 0 };
        if ((s_shift || s_caps) && c[0] >= 'a' && c[0] <= 'z') {
            c[0] -= 32;
            if (s_shift && !s_caps) { s_shift = false; shift_refresh(); }
        }
        lv_textarea_add_text(ta, c);
    }
    if (ta == s_compose) update_counter();
    if (ta == s_search) mark();
}

static lv_obj_t* kb_target(void);
static void key_cb(lv_event_t* e)
{
    const char* k = (const char*)lv_event_get_user_data(e);
    if (!k || !k[0]) return;
    apply_key(kb_target(), k);
}

/* ---------- emoji picker (inside each keyboard) ---------- */
static uint16_t s_recent[24];
static int s_n_recent;

static lv_obj_t* kb_target(void)
{
    if (gf_open()) return gf_target();
    bool adding = s_add_box && !lv_obj_has_flag(s_add_box, LV_OBJ_FLAG_HIDDEN);
    return adding ? s_add_ta : s_kbd_target;
}

static void fill_grid(lv_obj_t* grid, int cat);

static void emoji_pick_cb(lv_event_t* e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    lv_obj_t* ta = kb_target();
    if (!ta) return;
    lv_textarea_add_text(ta, emoji_table[idx].utf8);
    if (ta == s_compose) update_counter();
    if (ta == s_search) mark();
    int j;
    for (j = 0; j < s_n_recent && s_recent[j] != idx; ++j) {}
    if (j == s_n_recent && s_n_recent < 24) s_n_recent++;
    if (j >= 24) j = 23;
    memmove(&s_recent[1], &s_recent[0], sizeof(uint16_t) * j);
    s_recent[0] = (uint16_t)idx;
}

static void fill_grid(lv_obj_t* grid, int cat)
{
    lv_obj_clean(grid);
    const uint16_t* list = cat < 0 ? s_recent : emoji_cats[cat].idx;
    int n = cat < 0 ? s_n_recent : emoji_cats[cat].n;
    if (n == 0) { label(grid, "No recent emoji yet", FONT_BODY, C_MID); return; }
    for (int i = 0; i < n; ++i) {
        lv_obj_t* c = lv_obj_create(grid);
        lv_obj_remove_style_all(c);
        lv_obj_set_size(c, 80, 72);
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_radius(c, 10, 0);
        lv_obj_set_style_bg_color(c, lv_color_hex(C_KEY), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_add_event_cb(c, emoji_pick_cb, LV_EVENT_CLICKED, (void*)(intptr_t)list[i]);
        lv_obj_t* im = lv_image_create(c);
        lv_image_set_src(im, emoji_image(list[i]));
        lv_image_set_scale(im, 384); /* 30 px */
        lv_obj_remove_flag(im, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_center(im);
    }
    lv_obj_scroll_to_y(grid, 0, LV_ANIM_OFF);
}

static void emoji_tab_cb(lv_event_t* e)
{
    lv_obj_t* panel = (lv_obj_t*)lv_event_get_user_data(e);
    lv_obj_t* tab = (lv_obj_t*)lv_event_get_current_target(e);
    fill_grid(lv_obj_get_child(panel, 1), (int)lv_obj_get_index(tab) - 2);
}

static void emoji_close_cb(lv_event_t* e)
{
    lv_obj_t* panel = (lv_obj_t*)lv_event_get_user_data(e);
    lv_obj_clean(lv_obj_get_child(panel, 1)); /* free the grid while closed */
    lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);
}

static void emoji_open_cb(lv_event_t* e)
{
    lv_obj_t* panel = (lv_obj_t*)lv_event_get_user_data(e);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(panel);
    fill_grid(lv_obj_get_child(panel, 1), s_n_recent ? -1 : 0);
}

static lv_obj_t* build_emoji_panel(lv_obj_t* kb)
{
    lv_obj_t* p = box(kb, C_KBD);
    lv_obj_add_flag(p, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(p, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(p, 0, 0);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(p, 4, 0);
    lv_obj_set_style_pad_row(p, 4, 0);
    lv_obj_t* tabs = box(p, C_KBD);
    lv_obj_set_size(tabs, LV_PCT(100), 72);
    lv_obj_set_flex_flow(tabs, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tabs, 2, 0);
    lv_obj_t* grid = box(p, C_KBD);
    lv_obj_set_width(grid, LV_PCT(100));
    lv_obj_set_flex_grow(grid, 1);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_add_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(grid, LV_DIR_VER);
    make_btn(tabs, "ABC", 80, 64, C_SURF, C_INK, emoji_close_cb, p, FONT_META);
    make_btn(tabs, LV_SYMBOL_LOOP, 72, 64, C_KEY, C_INK, emoji_tab_cb, p, FONT_KEY);
    for (int c = 0; c < EMOJI_CATS; ++c)
        make_btn(tabs, emoji_table[emoji_cats[c].icon].utf8, 72, 64, C_KEY, C_INK, emoji_tab_cb, p, FONT_KEY);
    /* make_btn wires the click to the button; tab index = child index (0 = ABC, 1 = recent) */
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    return p;
}

/* On-screen keyboard size from the runtime display: portrait keeps the tall keys; landscape keeps the keyboard
 * to about 38% of the screen height with keys stretched across the full width. */
#define KB_DIMS(portrait_kh, portrait_font, landscape_font)                                          \
    int kgap = M_LANDSCAPE ? 4 : 6;                                                                  \
    int kh = M_LANDSCAPE ? (M_SCREEN_H * 38 / 100 - 12 - 4 * kgap) / 5 : (portrait_kh);              \
    if (kh > (portrait_kh)) kh = (portrait_kh);                                                      \
    if (kh < 34) kh = 34;                                                                            \
    const lv_font_t* kf = M_LANDSCAPE ? (landscape_font) : (portrait_font)
static bool s_kb_hide_key;
static void kb_hide_cb(lv_event_t*);
/* space grows to fill each bottom row; in landscape every key grows so rows span the width */
static void kb_grow(lv_obj_t* parent)
{
    uint32_t nr = lv_obj_get_child_count(parent);
    for (uint32_t r = 0; r < nr; ++r) {
        lv_obj_t* row = lv_obj_get_child(parent, r);
        if (lv_obj_get_style_flex_flow(row, LV_PART_MAIN) != LV_FLEX_FLOW_ROW) continue; /* emoji panel */
        uint32_t nk = lv_obj_get_child_count(row);
        for (uint32_t k = 0; k < nk; ++k) {
            lv_obj_t* key = lv_obj_get_child(row, k);
            lv_obj_t* l = lv_obj_get_child(key, 0);
            bool space = l && lv_obj_check_type(l, &lv_label_class) && strcmp(lv_label_get_text(l), "space") == 0;
            if (space) lv_obj_set_flex_grow(key, M_LANDSCAPE ? 4 : 1);
            else if (M_LANDSCAPE) lv_obj_set_flex_grow(key, 1);
        }
    }
}
static void build_keyboard(lv_obj_t* parent)
{
    static const char* rows[4][11] = {
        { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", nullptr },
        { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", nullptr },
        { "a", "s", "d", "f", "g", "h", "j", "k", "l", "?", nullptr },
        { "z", "x", "c", "v", "b", "n", "m", ",", ".", "!", nullptr },
    };
    KB_DIMS(80, FONT_KEY, FONT_BODY);
    lv_obj_set_flex_flow(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(parent, 6, 0);
    lv_obj_set_style_pad_row(parent, kgap, 0);
    for (int r = 0; r < 5; ++r) {
        lv_obj_t* row = box(parent, C_KBD);
        lv_obj_set_size(row, LV_PCT(100), kh);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(row, 5, 0);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        if (r < 4) {
            for (int i = 0; rows[r][i]; ++i) {
                lv_obj_t* kb = make_btn(row, rows[r][i], 53, kh, C_KEY, C_INK, key_cb, (void*)rows[r][i], kf);
                char ch = rows[r][i][0];
                if (ch >= 'a' && ch <= 'z' && s_n_kbds < MAX_KBDS) s_kb_letters[s_n_kbds][ch - 'a'] = kb;
            }
        } else {
            lv_obj_t* sh = make_btn(row, LV_SYMBOL_UP, 100, kh, C_SURF, C_INK, nullptr, nullptr, kf);
            lv_obj_add_event_cb(sh, shift_cb, LV_EVENT_SHORT_CLICKED, nullptr);
            lv_obj_add_event_cb(sh, shift_cb, LV_EVENT_LONG_PRESSED, nullptr);
            if (s_n_kbds < MAX_KBDS) s_kb_shift[s_n_kbds] = sh;
            make_btn(row, "@", 53, kh, C_KEY, C_INK, key_cb, (void*)"@", kf);
            make_btn(row, "space", 40, kh, C_KEY, C_INK, key_cb, (void*)"SPACE", FONT_BODY);
            make_btn(row, "-", 53, kh, C_KEY, C_INK, key_cb, (void*)"-", kf);
            s_emoji_key_row = row;
            make_btn(row, LV_SYMBOL_BACKSPACE, 100, kh, C_SURF, C_INK, key_cb, (void*)"DEL", kf);
            make_btn(row, LV_SYMBOL_NEW_LINE, 120, kh, C_BLUE, C_NAVY_TX, key_cb, (void*)"ENTER", kf);
        }
    }
    if (s_n_kbds < MAX_KBDS) s_n_kbds++;
    lv_obj_t* panel = build_emoji_panel(parent);
    lv_obj_t* ek = make_btn(s_emoji_key_row, "\xF0\x9F\x98\x80", 80, kh, C_KEY, C_INK, emoji_open_cb, panel, kf);
    lv_obj_move_to_index(ek, 2);
    if (s_kb_hide_key) /* main keyboard only: hides it (chat, search) */
        make_btn(s_emoji_key_row, LV_SYMBOL_DOWN, 72, kh, C_SURF, C_INK, kb_hide_cb, nullptr, kf);
    kb_grow(parent);
}

static void show_kb(lv_obj_t* target)
{
    s_kbd_target = target;
    mark();
}

static void search_focus_cb(lv_event_t*) { show_kb(s_search); }
static void kb_hide_cb(lv_event_t*) { show_kb(nullptr); }
/* tapping or scrolling the message list hides the chat keyboard */
static void list_kb_cb(lv_event_t* e)
{
    if (lv_event_get_code(e) == LV_EVENT_SCROLL_BEGIN && !lv_indev_active()) return; /* only a finger scroll */
    if (s_view == V_CHAT && s_kbd_target == s_compose) show_kb(nullptr);
}

/* ---------- list rows ---------- */

#define AVATAR_SZ 52
static lv_obj_t* avatar(lv_obj_t* parent, uint8_t type, const char* name, uint32_t bg)
{
    lv_obj_t* a = box(parent, bg);
    lv_obj_set_size(a, AVATAR_SZ, AVATAR_SZ);
    lv_obj_set_style_radius(a, LV_RADIUS_CIRCLE, 0);
    const char* sym = nullptr;
    if (type == MC_ADV_REPEATER) sym = LV_SYMBOL_WIFI;
    else if (type == MC_ADV_ROOM) sym = LV_SYMBOL_LIST;
    else if (type == MC_ADV_SENSOR) sym = LV_SYMBOL_CHARGE;
    char ini[2] = { (char)(name && name[0] ? name[0] : '?'), 0 };
    if (ini[0] >= 'a' && ini[0] <= 'z') ini[0] -= 32;
    if ((unsigned char)ini[0] > 127) ini[0] = '#';
    lv_obj_t* l = label(a, sym ? sym : ini, FONT_ROW, bg == C_BLUE ? C_NAVY_TX : C_AVATAR_TX);
    lv_obj_center(l);
    return a;
}

static lv_event_cb_t s_row_menu_cb;

static void kebab(lv_obj_t* parent, intptr_t ud)
{
    lv_obj_t* k = box(parent, C_BG);
    lv_obj_set_size(k, UI_BIG ? 64 : 52, 64);
    if (s_row_menu_cb) {
        lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(k, s_row_menu_cb, LV_EVENT_CLICKED, (void*)ud);
    }
    lv_obj_set_flex_flow(k, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(k, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(k, 4, 0);
    lv_obj_set_style_bg_opa(k, LV_OPA_TRANSP, 0);
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* d = box(k, C_AVATAR_TX);
        lv_obj_set_size(d, 5, 5);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
    }
}

/* Always created, hidden at 0, so a new DM can show the number without rebuilding the row.
 * User data 0xB0 marks it for that in-place update. */
static void badge(lv_obj_t* parent, int n)
{
    lv_obj_t* b = box(parent, C_RED);
    lv_obj_set_size(b, 36, 36);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_flex_grow(b, 0);
    lv_obj_set_user_data(b, (void*)(uintptr_t)0xB0);
    int show = n < 0 ? 0 : n > 99 ? 99 : n;
    char t[16];
    snprintf(t, sizeof(t), "%d", show);
    lv_obj_center(label(b, t, FONT_META, 0xFFFFFF));
    if (n <= 0) lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
}

/* Compact row: avatar | title + one meta line | badge | chevron | kebab.
 * l1 and l2 share the one meta line. s_row_expand: -1 not expandable,
 * 0 collapsed, 1 expanded (draws the chevron and highlights the row). */
static int s_row_expand = -1;
static lv_obj_t* list_row(uint8_t type, const char* title, const char* l1, const char* l2,
                          int unread, lv_event_cb_t cb, intptr_t ud, bool menu = true)
{
    lv_obj_t* r = lv_button_create(s_list);
    if (!r) return nullptr;
    plain(r, s_row_expand == 1 ? C_SURF : C_BG);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(r, 76, 0);
    lv_obj_set_style_pad_ver(r, 6, 0);
    if (s_row_expand == 1) lv_obj_set_style_radius(r, 12, 0);
    lv_obj_set_style_bg_color(r, lv_color_hex(C_SURF), LV_STATE_PRESSED);
    lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_pad_hor(r, 8, 0);
    lv_obj_set_style_pad_column(r, 12, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    avatar(r, type, title, C_AVATAR);
    lv_obj_t* col = box(r, C_BG);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, 0);
    /* Width 0 plus flex grow takes the space left after the avatar and the badge.
     * A percentage width here grew with the text and pushed the badge off the row. */
    lv_obj_set_width(col, 0);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_style_min_width(col, 0, 0);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 0, 0);
    lv_obj_add_flag(col, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_t* t = label(col, title, FONT_ROW, C_INK);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_width(t, LV_PCT(100));
    lv_obj_set_style_min_width(t, 0, 0);
    if (l1 || l2) {
        char meta[160];
        if (l1 && l2) snprintf(meta, sizeof(meta), "%s  -  %s", l1, l2);
        else snprintf(meta, sizeof(meta), "%s", l1 ? l1 : l2);
        lv_obj_t* a = label(col, meta, FONT_META, C_MID);
        lv_label_set_long_mode(a, LV_LABEL_LONG_DOT);
        lv_obj_set_width(a, LV_PCT(100));
        lv_obj_set_style_min_width(a, 0, 0);
    }
    badge(r, unread);
    if (s_row_expand >= 0) label(r, s_row_expand == 1 ? LV_SYMBOL_UP : LV_SYMBOL_DOWN, FONT_META, C_MID);
    if (menu) kebab(r, ud);
    if (cb) lv_obj_add_event_cb(r, cb, LV_EVENT_SHORT_CLICKED, (void*)ud);
    /* menus only from the dots on the right (no long-press) */
    return r;
}

static void note(const char* t)
{
    lv_obj_t* l = label(s_list, t, FONT_BODY, C_MID);
    lv_obj_set_width(l, LV_PCT(100));
    lv_obj_set_style_pad_all(l, 24, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
}

static void section(const char* t)
{
    lv_obj_t* l = label(s_list, t, FONT_META, C_BLUE);
    lv_obj_set_style_pad_left(l, 12, 0);
    lv_obj_set_style_pad_top(l, 10, 0);
    lv_obj_set_style_pad_bottom(l, 4, 0);
}

/* ---------- bottom sheet: menus, confirms, info ---------- */

typedef void (*act_fn)(int);
typedef struct { char label[40]; uint32_t color; act_fn fn; int arg; } sheet_item_t;
static lv_obj_t*    s_sheet;
static sheet_item_t s_sheet_items[18];
static bool         s_from_live_card; /* card tap: prepend Reply / Ack */
static uint8_t      s_menu_key[32];   /* contact the menu is about */
static uint8_t      s_menu_chan;      /* channel the menu is about */

static void sheet_close(void);

/* Close after the current pointer event finishes so a bottom-aligned
 * sheet cannot fall through onto the footer (zzz would see the same
 * tap and stop lazy discover). */
static void sheet_close_async(void* p)
{
    if (s_sheet && s_sheet == (lv_obj_t*)p) sheet_close();
}

static void sheet_close(void)
{
    if (!s_sheet) return;
    lv_async_call_cancel(sheet_close_async, s_sheet);
    lv_obj_delete(s_sheet);
    s_sheet = nullptr;
}

static void sheet_bg_cb(lv_event_t* e)
{
    if (lv_event_get_target(e) == lv_event_get_current_target(e)) sheet_close();
}

static void sheet_item_cb(lv_event_t* e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    sheet_item_t it = s_sheet_items[i];
    lv_obj_t* was = s_sheet;
    if (it.fn) it.fn(it.arg);
    if (s_sheet && s_sheet == was)
        lv_async_call(sheet_close_async, was);
}

static void sheet_close_btn_cb(lv_event_t*) { sheet_close(); }

static void sheet_open(const char* title, const char* body, const sheet_item_t* items, int n)
{
    sheet_close();
    s_sheet = lv_obj_create(lv_layer_top());
    plain(s_sheet, 0x000000);
    lv_obj_set_style_bg_opa(s_sheet, LV_OPA_40, 0);
    lv_obj_set_size(s_sheet, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_sheet, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_pos(s_sheet, 0, 0);
    lv_obj_add_event_cb(s_sheet, sheet_bg_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* card = box(s_sheet, C_BG);
    lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_radius(card, 20, 0);
    lv_obj_align(card, LV_ALIGN_BOTTOM_MID, 0, 20);
    lv_obj_set_style_pad_hor(card, 16, 0);
    lv_obj_set_style_pad_top(card, 20, 0);
    lv_obj_set_style_pad_bottom(card, 36, 0);
    lv_obj_set_style_pad_row(card, 4, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE); /* taps on the card do not close */
    {
        lv_obj_t* head = box(card, C_BG);
        lv_obj_set_size(head, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_bottom(head, 6, 0);
        lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t* t = label(head, title ? title : "", FONT_ROW, C_INK);
        lv_obj_set_flex_grow(t, 1);
        lv_obj_set_width(t, LV_PCT(100));
        lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
        lv_obj_t* xb = lv_button_create(head);
        plain(xb, C_SURF);
        lv_obj_set_size(xb, 56, 56);
        lv_obj_set_style_radius(xb, LV_RADIUS_CIRCLE, 0);
        lv_obj_t* xl = label(xb, LV_SYMBOL_CLOSE, FONT_ROW, C_INK);
        lv_obj_center(xl);
        lv_obj_add_event_cb(xb, sheet_close_btn_cb, LV_EVENT_CLICKED, nullptr);
    }
    if (body) {
        lv_obj_t* b = label(card, body, FONT_META, C_MID);
        lv_obj_set_width(b, LV_PCT(100));
        lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_pad_bottom(b, 8, 0);
    }
    if (n > 18) n = 18;
    lv_obj_set_style_max_height(card, (M_SCREEN_H - 40) < 940 ? (M_SCREEN_H - 40) : 940, 0); /* whole card on screen */
    if (M_LANDSCAPE) lv_obj_set_width(card, M_SHEET_W); /* landscape: readable width, centred */
    lv_obj_add_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(card, LV_DIR_VER);
    for (int i = 0; i < n; ++i) {
        s_sheet_items[i] = items[i];
        lv_obj_t* r = lv_button_create(card);
        plain(r, C_BG);
        lv_obj_set_size(r, LV_PCT(100), 72);
        lv_obj_set_style_bg_color(r, lv_color_hex(C_SURF), LV_STATE_PRESSED);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, lv_color_hex(C_LINE), 0);
        lv_obj_t* l = label(r, items[i].label, FONT_ROW, items[i].color);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_add_event_cb(r, sheet_item_cb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    }
}

static sheet_item_t item(const char* label, act_fn fn, int arg = 0, uint32_t color = C_INK)
{
    sheet_item_t it = {};
    snprintf(it.label, sizeof(it.label), "%s", label);
    it.fn = fn;
    it.arg = arg;
    it.color = color;
    return it;
}

static void toast(const char* title, const char* body)
{
    sheet_item_t ok = item("OK", nullptr);
    sheet_open(title, body, &ok, 1);
}

static int menu_contact(const app_snapshot_t** out)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    *out = &snap;
    return find_contact(&snap, s_menu_key);
}

static void act_open(int) { const app_snapshot_t* s; int i = menu_contact(&s); if (i >= 0) open_dm(i); }
static void act_reset(int)
{
    ble_transport_reset_path(s_menu_key);
    toast("Path reset", "The next message will flood to find a new route.");
}
static void act_share(int)
{
    ble_transport_share_contact(s_menu_key);
    toast("Contact shared", "Sent as a zero-hop advert to nodes in range.");
}
static void act_fav(int) { toggle_fav(s_menu_key); mark(); }
static void act_map(int)
{
    const app_snapshot_t* s;
    int i = menu_contact(&s);
    if (i < 0) return;
    contact_pos_t p;
    if (!contact_best_pos(s, s->contacts[i].pubkey, &p) || !p.has) {
        toast("No position", "No advert, telemetry or Find My fix for this contact yet.");
        return;
    }
    map_focus(p.lat_e6 / 1e6, p.lon_e6 / 1e6);
    go(V_MAP);
}
static void act_remove_yes(int) { ble_transport_remove_contact(s_menu_key); }
static void act_remove(int)
{
    const app_snapshot_t* s;
    int i = menu_contact(&s);
    if (i < 0) return;
    char t[64];
    snprintf(t, sizeof(t), "Remove %s?", s->contacts[i].name);
    sheet_item_t it[2] = { item("Remove contact", act_remove_yes, 0, C_RED), item("Cancel", nullptr) };
    sheet_open(t, "It is deleted from the radio. It comes back if it adverts again.", it, 2);
}
static const char* type_label(uint8_t t)
{
    return t == MC_ADV_REPEATER ? "Repeater" : t == MC_ADV_ROOM ? "Room server" : t == MC_ADV_SENSOR ? "Sensor" : "Companion";
}
static void act_info(int)
{
    const app_snapshot_t* s;
    int i = menu_contact(&s);
    if (i < 0) return;
    const contact_t* c = &s->contacts[i];
    static char body[420];
    char k1[40], k2[40], when[32], path[80] = "", pos[96];
    to_hex(c->pubkey, 16, k1);
    to_hex(c->pubkey + 16, 16, k2);
    fmt_time(c->last_advert, when, sizeof(when));
    if (c->path_len < 0) snprintf(path, sizeof(path), "Flood (no known path)");
    else if (c->path_len == 0) snprintf(path, sizeof(path), "Direct (zero hops)");
    else {
        int n = snprintf(path, sizeof(path), "%d hop%s:", c->path_len, c->path_len == 1 ? "" : "s");
        for (int h = 0; h < c->path_len && h < 16 && n < (int)sizeof(path) - 4; ++h)
            n += snprintf(path + n, sizeof(path) - n, " %02x", c->path[h]);
    }
    contact_pos_t ip;
    if (contact_best_pos(s, c->pubkey, &ip) && ip.has) {
        char age[40];
        contact_pos_fmt_age(&ip, age, sizeof(age));
        snprintf(pos, sizeof(pos), "%.5f, %.5f (%s, %s)", ip.lat_e6 / 1e6, ip.lon_e6 / 1e6, contact_pos_source(&ip), age);
    } else snprintf(pos, sizeof(pos), "not shared");
    snprintf(body, sizeof(body), "Type: %s\nLast heard: %s\nPath: %s\nPosition: %s\nPublic key:\n%s\n%s",
             type_label(c->type), when, path, pos, k1, k2);
    sheet_item_t ok = item("Close", nullptr);
    sheet_open(c->name, body, &ok, 1);
}

#include "ui_pages.inc"
#include "ui_perms.inc"
static void wifi_update_maps_fm(int); /* ui_wifi.inc */
#include "ui_findmy.inc"
#include "ui_contact_pos.inc"
#include "ui_chanpub.inc"
#define WIFI_SETTINGS_VIEW V_SETTINGS
#include "ui_wifi.inc"

static lv_obj_t* gf_target(void) { return s_gf_cur; }

static void contact_menu_cb(lv_event_t* e) { contact_menu((int)(intptr_t)lv_event_get_user_data(e)); }

static void chan_open(int) { open_channel(s_menu_chan); }
static void chan_edit(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    show_form(s_menu_chan, &snap.channels[s_menu_chan]);
}
static void chan_read(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    uint32_t ts = 0, id = 0;
    if (s_menu_chan < MC_MAX_CHANNELS) {
        for (int i = 0; i < snap.n_msgs; ++i) {
            const mc_msg_t* m = &snap.msgs[i];
            if ((m->kind != MC_MSG_CHANNEL && m->kind != MC_MSG_CHAN_OUT) || m->chan != s_menu_chan) continue;
            if (m->ts > ts) ts = m->ts;
            if (m->id > id) id = m->id;
        }
        if (!id) id = 1; /* nothing on screen yet: the next real id counts as new */
        s_seen_ch[s_menu_chan] = ts;
        s_seen_ch_id[s_menu_chan] = id;
    }
    s_seen_dirty = true;
    mark();
}
static void chan_delete_yes(int)
{
    uint8_t zero[16] = {};
    int rc = ble_transport_set_channel(s_menu_chan, "", zero, 0, nullptr);
    if (rc) toast("Could not delete", chan_err(rc));
}
static void chan_delete(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    char t[64];
    snprintf(t, sizeof(t), "Delete %s?", snap.channels[s_menu_chan].name);
    sheet_item_t it[2] = { item("Delete channel", chan_delete_yes, 0, C_RED), item("Cancel", nullptr) };
    sheet_open(t, "The slot is cleared on the radio.", it, 2);
}
static void form_delete_cb(lv_event_t*)
{
    if (s_form_idx < 0) return;
    s_menu_chan = (uint8_t)s_form_idx;
    show_add(false);
    chan_delete(0);
}

static void channel_menu(uint8_t ch)
{
    s_menu_chan = ch;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    bool mu = chan_muted(snap.channels[s_menu_chan].name);
    sheet_item_t it[12];
    int n = 0;
    if (s_from_live_card && s_msg_id) {
        mc_msg_t m;
        if (app_state_get_msg(s_msg_id, &m) && is_in(&m)) {
            it[n++] = item(LV_SYMBOL_EDIT "   Reply", msg_reply);
            it[n++] = item(LV_SYMBOL_OK "   Ack (SNR / hops / route)", msg_ack, 0, C_BLUE);
        }
    }
    it[n++] = item(LV_SYMBOL_ENVELOPE "   Open", chan_open);
    it[n++] = item(LV_SYMBOL_DOWN "   Details", chan_details);
    it[n++] = item(LV_SYMBOL_OK "   Mark as read", chan_read);
    it[n++] = item(LV_SYMBOL_LIST "   Info and QR code", chan_info);
    it[n++] = item(LV_SYMBOL_UPLOAD "   Publish to...", ch_publish);
    it[n++] = item(mu ? LV_SYMBOL_VOLUME_MAX "   Unmute" : LV_SYMBOL_MUTE "   Mute", chan_mute);
    it[n++] = item(LV_SYMBOL_EDIT "   Edit", chan_edit);
    it[n++] = item(LV_SYMBOL_TRASH "   Clear history", chan_clear, 0, C_RED);
    it[n++] = item(LV_SYMBOL_TRASH "   Delete", chan_delete, 0, C_RED);
    sheet_open(snap.channels[s_menu_chan].name, chan_kind_name(snap.channels[s_menu_chan].kind), it, n);
}
static void channel_menu_cb(lv_event_t* e) { channel_menu((uint8_t)(intptr_t)lv_event_get_user_data(e)); }

static void retry_cb(lv_event_t* e)
{
    uint32_t id = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    mc_msg_t m;
    if (!app_state_get_msg(id, &m)) return;
    if (m.status != MC_ST_FAILED) { heard_sheet(id); return; }
    ble_transport_retry_dm(id, s_dm_key);
}

/* ---------- views ---------- */

static bool online(const app_snapshot_t* s) { return s->stage == CONN_ONLINE || s->stage == CONN_SYNCING; }

/* ---------- compact rows: tap to expand with all the details ---------- */

static int     s_exp_kind;      /* 0 none, 1 contact, 2 channel */
static uint8_t s_exp_key[32];
static uint8_t s_exp_chan;

static void exp_toggle_contact(int idx)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (idx < 0 || idx >= snap.n_contacts) return;
    const uint8_t* k = snap.contacts[idx].pubkey;
    if (s_exp_kind == 1 && memcmp(s_exp_key, k, 32) == 0) s_exp_kind = 0;
    else { s_exp_kind = 1; memcpy(s_exp_key, k, 32); }
    mark();
}
/* Tapping a row opens the chat; the details panel is in the row's dots menu. */
static void act_details(int)
{
    if (on_live_chrome()) { act_info(0); return; }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    exp_toggle_contact(find_contact(&snap, s_menu_key));
}
static void chan_details(int)
{
    if (on_live_chrome()) { chan_info(0); return; }
    uint8_t c = s_menu_chan;
    if (s_exp_kind == 2 && s_exp_chan == c) s_exp_kind = 0;
    else { s_exp_kind = 2; s_exp_chan = c; }
    mark();
}
static void exp_close_cb(lv_event_t*) { s_exp_kind = 0; mark(); }
static void exp_map_cb(lv_event_t* e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (idx < 0 || idx >= snap.n_contacts) return;
    memcpy(s_menu_key, snap.contacts[idx].pubkey, 32);
    act_map(0);
}
static void exp_chan_info_cb(lv_event_t* e) { s_menu_chan = (uint8_t)(intptr_t)lv_event_get_user_data(e); chan_info(0); }

static lv_obj_t* detail_panel(void)
{
    lv_obj_t* p = box(s_list, C_SURF);
    lv_obj_set_size(p, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_radius(p, 12, 0);
    lv_obj_set_style_pad_hor(p, 16, 0);
    lv_obj_set_style_pad_ver(p, 10, 0);
    lv_obj_set_style_margin_bottom(p, 8, 0);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(p, 4, 0);
    return p;
}
static void dline(lv_obj_t* p, const char* k, const char* v)
{
    lv_obj_t* r = box(p, C_SURF);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(r, 12, 0);
    lv_obj_t* a = label(r, k, FONT_META, C_MID);
    lv_obj_set_width(a, 220);
    lv_obj_t* b = label(r, v && v[0] ? v : "-", FONT_META, C_INK);
    lv_obj_set_flex_grow(b, 1);
    lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
}
static lv_obj_t* detail_btns(lv_obj_t* p)
{
    lv_obj_t* r = box(p, C_SURF);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(r, 12, 0);
    lv_obj_set_style_pad_row(r, 8, 0);
    lv_obj_set_style_pad_top(r, 8, 0);
    return r;
}
static lv_obj_t* dbtn(lv_obj_t* row, const char* t, lv_event_cb_t cb, intptr_t ud, bool primary = false, int w = 240)
{
    lv_obj_t* b = make_btn(row, t, w, 64, primary ? C_BLUE : C_BG, primary ? C_ON_ACCENT : C_INK, cb, (void*)ud);
    lv_obj_set_style_radius(b, 24, 0);
    return b;
}
/* Received route/signal of an incoming message ("2 hops, SNR 6.5"). */
static void in_signal(const mc_msg_t* m, char* out, size_t n)
{
    out[0] = 0;
    uint32_t v = m->rtt_ms;
    if (!MC_IN_KNOWN(v)) return;
    int h = MC_IN_HOPS(v);
    int k = h == 0xFF ? snprintf(out, n, "direct route") : h == 0 ? snprintf(out, n, "no hops")
                                                                  : snprintf(out, n, "%d hop%s", h, h == 1 ? "" : "s");
    if (MC_IN_HAS_SNR(v) && k > 0 && k < (int)n) snprintf(out + k, n - k, ",  SNR %.1f dB", MC_IN_SNR4(v) / 4.0);
}

static void detail_contact(const app_snapshot_t* s, int i)
{
    const contact_t* c = &s->contacts[i];
    lv_obj_t* p = detail_panel();
    char v[160], when[32];
    dline(p, "Type", type_label(c->type));
    fmt_time(c->last_advert, when, sizeof(when));
    dline(p, "Last heard", when);
    if (c->path_len < 0) snprintf(v, sizeof(v), "Flood (no known path)");
    else if (c->path_len == 0) snprintf(v, sizeof(v), "Direct (zero hops)");
    else {
        int n = snprintf(v, sizeof(v), "%d hop%s:", c->path_len, c->path_len == 1 ? "" : "s");
        int hs = c->hash_sz ? c->hash_sz : 1;
        for (int h = 0; h < c->path_len && (h + 1) * hs <= 16 && n < (int)sizeof(v) - 8; ++h) {
            n += snprintf(v + n, sizeof(v) - n, " ");
            for (int b = 0; b < hs; ++b) n += snprintf(v + n, sizeof(v) - n, "%02x", c->path[h * hs + b]);
        }
    }
    dline(p, "Path", v);
    contact_pos_t dp;
    if (contact_best_pos(s, c->pubkey, &dp) && dp.has) {
        char age[40];
        contact_pos_fmt_age(&dp, age, sizeof(age));
        snprintf(v, sizeof(v), "%.5f, %.5f  (%s, %s)", dp.lat_e6 / 1e6, dp.lon_e6 / 1e6, contact_pos_source(&dp), age);
    } else snprintf(v, sizeof(v), "not shared");
    dline(p, "Position", v);
    const mc_msg_t* last = nullptr;
    const mc_msg_t* last_in = nullptr;
    int count = 0;
    for (int m = 0; m < s->n_msgs; ++m) {
        const mc_msg_t* x = &s->msgs[m];
        if ((x->kind == MC_MSG_DM_IN || x->kind == MC_MSG_DM_OUT) && memcmp(x->prefix, c->pubkey, 6) == 0) {
            last = x;
            count++;
            if (x->kind == MC_MSG_DM_IN) last_in = x;
        }
    }
    snprintf(v, sizeof(v), "%d in history,  %d unread", count, unread_dm(s, i));
    dline(p, "Messages", v);
    if (last) {
        fmt_time(last->ts, when, sizeof(when));
        snprintf(v, sizeof(v), "%s  %s: %.100s", when, last->kind == MC_MSG_DM_OUT ? "You" : "Them", last->text);
        dline(p, "Last message", v);
    }
    if (last_in) {
        char sig[48];
        in_signal(last_in, sig, sizeof(sig));
        if (sig[0]) dline(p, "Last received", sig);
    }
    snprintf(v, sizeof(v), "%s%s", is_fav(c->pubkey) ? "Favourite  " : "", is_muted(c->pubkey) ? "Muted" : "");
    if (v[0]) dline(p, "Flags", v);
    char k1[40], k2[40];
    to_hex(c->pubkey, 16, k1);
    to_hex(c->pubkey + 16, 16, k2);
    snprintf(v, sizeof(v), "%s %s", k1, k2);
    dline(p, "Public key", v);
    lv_obj_t* br = detail_btns(p);
    bool chat = c->type == MC_ADV_CHAT || c->type == MC_ADV_ROOM || c->type == 0;
    dbtn(br, chat ? LV_SYMBOL_ENVELOPE "  Message" : LV_SYMBOL_SETTINGS "  Open", contact_pick_cb, i, true);
    if (dp.has) dbtn(br, LV_SYMBOL_GPS "  Show on map", exp_map_cb, i);
    dbtn(br, LV_SYMBOL_GPS "  Compass", exp_compass_cb, i);
    dbtn(br, LV_SYMBOL_GPS "  Follow on map", exp_lead_cb, i);
    dbtn(br, LV_SYMBOL_LIST "  More", contact_menu_cb, i, false, 180);
    dbtn(br, LV_SYMBOL_UP "  Close", exp_close_cb, 0, false, 180);
}

static void detail_channel(const app_snapshot_t* s, uint8_t c)
{
    const channel_t* ch = &s->channels[c];
    lv_obj_t* p = detail_panel();
    char v[160], when[32];
    dline(p, "Type", chan_kind_name(ch->kind));
    snprintf(v, sizeof(v), "%u", (unsigned)c);
    dline(p, "Slot on radio", v);
    const mc_msg_t* last = nullptr;
    const mc_msg_t* last_in = nullptr;
    int count = 0;
    for (int m = 0; m < s->n_msgs; ++m) {
        const mc_msg_t* x = &s->msgs[m];
        if ((x->kind == MC_MSG_CHANNEL || x->kind == MC_MSG_CHAN_OUT) && x->chan == c) {
            last = x;
            count++;
            if (x->kind == MC_MSG_CHANNEL) last_in = x;
        }
    }
    snprintf(v, sizeof(v), "%d in history,  %d unread", count, unread_ch(s, c));
    dline(p, "Messages", v);
    if (last) {
        fmt_time(last->ts, when, sizeof(when));
        snprintf(v, sizeof(v), "%s  %.24s: %.100s", when, last->kind == MC_MSG_CHAN_OUT ? "You" : last->who, last->text);
        dline(p, "Last message", v);
    }
    if (last_in) {
        char sig[48];
        in_signal(last_in, sig, sizeof(sig));
        if (sig[0]) dline(p, "Last received", sig);
    }
    dline(p, "Muted", chan_muted(ch->name) ? "Yes" : "No");
    dline(p, "Secret key", ch->have_secret ? "Known (see Info and QR)" : "Not loaded");
    lv_obj_t* br = detail_btns(p);
    dbtn(br, LV_SYMBOL_ENVELOPE "  Open", channel_pick_cb, c, true);
    dbtn(br, LV_SYMBOL_IMAGE "  Info and QR", exp_chan_info_cb, c);
    dbtn(br, LV_SYMBOL_LIST "  More", channel_menu_cb, c, false, 180);
    dbtn(br, LV_SYMBOL_UP "  Close", exp_close_cb, 0, false, 180);
}

static int ctype_ord(uint8_t t)
{
    if (t == MC_ADV_REPEATER) return 1;
    if (t == MC_ADV_ROOM) return 2;
    if (t == MC_ADV_SENSOR) return 3;
    if (t == MC_ADV_CHAT || t == 0) return 0;
    return 4;
}

static const char* bucket_name(int b)
{
    switch (b) {
    case -1: return "FAVOURITES";
    case 0: return "COMPANIONS";
    case 1: return "REPEATERS";
    case 2: return "ROOMS";
    case 3: return "SENSORS";
    case 50: return "ALL CONTACTS";
    default: return "OTHER";
    }
}

static int contact_bucket(const contact_t* c)
{
    bool fv = is_fav(c->pubkey);
    if (s_cgroup) return fv ? -1 : ctype_ord(c->type);
    if (s_csort == CS_RECENT) return fv ? -1 : 50;
    if (s_csort == CS_TYPE) return ctype_ord(c->type);
    return 99;
}

static int snr_of(const app_snapshot_t* s, const uint8_t* key)
{
    for (int i = s->n_msgs - 1; i >= 0; --i) {
        const mc_msg_t* m = &s->msgs[i];
        if (m->kind == MC_MSG_DM_IN && memcmp(m->prefix, key, 6) == 0 && MC_IN_HAS_SNR(m->rtt_ms))
            return (int)MC_IN_SNR4(m->rtt_ms);
    }
    return -100000;
}

static double contact_meters(const app_snapshot_t* s, const contact_t* c)
{
    double la, lo;
    contact_pos_t p;
    if (!my_position(s, &la, &lo) || !contact_best_pos(s, c->pubkey, &p) || !p.has) return 1e18;
    return dist_km(la, lo, p.lat_e6 / 1e6, p.lon_e6 / 1e6) * 1000.0;
}

static void fmt_dist(double m, char* out, size_t n)
{
    if (m >= 1e12) { snprintf(out, n, "no position"); return; }
    if (m < 1000.0) snprintf(out, n, "%.0f m", m);
    else if (m < 10000.0) snprintf(out, n, "%.1f km", m / 1000.0);
    else snprintf(out, n, "%.0f km", m / 1000.0);
}

static bool contact_before(const app_snapshot_t* s, int ia, int ib)
{
    const contact_t* a = &s->contacts[ia];
    const contact_t* b = &s->contacts[ib];
    int ba = contact_bucket(a), bb = contact_bucket(b);
    if (ba != bb) return ba < bb;
    int cmp = 0;
    if (s_csort == CS_NAME) cmp = strcasecmp(a->name, b->name);
    else if (s_csort == CS_TYPE) {
        int ta = ctype_ord(a->type), tb = ctype_ord(b->type);
        if (ta != tb) return ta < tb;
        cmp = strcasecmp(a->name, b->name);
    } else if (s_csort == CS_DIST) {
        double da = contact_meters(s, a), db = contact_meters(s, b);
        if (da < db) return true;
        if (da > db) return false;
        cmp = strcasecmp(a->name, b->name);
    } else if (s_csort == CS_SNR) {
        int sa = snr_of(s, a->pubkey), sb = snr_of(s, b->pubkey);
        if (sa != sb) return sa > sb;
        cmp = strcasecmp(a->name, b->name);
    } else {
        if (a->last_advert != b->last_advert) return a->last_advert > b->last_advert;
        cmp = strcasecmp(a->name, b->name);
    }
    if (cmp) return cmp < 0;
    return memcmp(a->pubkey, b->pubkey, 6) < 0;
}

static bool contact_shown(const contact_t* c)
{
    switch (s_cfilter) {
    case CF_CHAT: return c->type == MC_ADV_CHAT || c->type == 0;
    case CF_REP:  return c->type == MC_ADV_REPEATER;
    case CF_ROOM: return c->type == MC_ADV_ROOM;
    case CF_SENS: return c->type == MC_ADV_SENSOR;
    case CF_FAV:  return is_fav(c->pubkey);
    default:      return true;
    }
}

static void csort_pick(int mode)
{
    if (mode < 0 || mode > CS_SNR) return;
    s_csort = (uint8_t)mode;
    prefs_save();
    mark();
}

static void csort_open_cb(lv_event_t*)
{
    static const char* names[] = { "Last heard", "Name", "Type", "Distance", "Signal (SNR)" };
    sheet_item_t it[6];
    char buf[40];
    for (int i = 0; i < 5; ++i) {
        snprintf(buf, sizeof(buf), "%s%s", s_csort == i ? LV_SYMBOL_OK "   " : "      ", names[i]);
        it[i] = item(buf, csort_pick, i, s_csort == i ? C_BLUE : C_INK);
    }
    it[5] = item("Close", nullptr);
    sheet_open("Sort contacts",
               "Distance uses your position and theirs. Signal is the last direct message.",
               it, 6);
}

static void cfilter_pick(int mode)
{
    if (mode < 0 || mode > CF_FAV) return;
    s_cfilter = (uint8_t)mode;
    prefs_save();
    mark();
}

static void cfilter_open_cb(lv_event_t*)
{
    static const char* names[] = {
        "All contacts", "Companions", "Repeaters", "Rooms", "Sensors", "Favourites"
    };
    sheet_item_t it[7];
    char buf[40];
    for (int i = 0; i < 6; ++i) {
        snprintf(buf, sizeof(buf), "%s%s", s_cfilter == i ? LV_SYMBOL_OK "   " : "      ", names[i]);
        it[i] = item(buf, cfilter_pick, i, s_cfilter == i ? C_BLUE : C_INK);
    }
    it[6] = item("Close", nullptr);
    sheet_open("Filter contacts", "Show one kind of contact, or only favourites.", it, 7);
}

static void cgroup_cb(lv_event_t*)
{
    s_cgroup = s_cgroup ? 0 : 1;
    prefs_save();
    mark();
}

static void contact_time_line(const app_snapshot_t* s, const contact_t* c, char* out, size_t n, bool with_type)
{
    char when[24], extra[32] = "", route[24];
    fmt_time(c->last_advert, when, sizeof(when));
    if (s_csort == CS_DIST) {
        char d[24];
        fmt_dist(contact_meters(s, c), d, sizeof(d));
        snprintf(extra, sizeof(extra), "  -  %.16s", d);
    } else if (s_csort == CS_SNR) {
        int sn = snr_of(s, c->pubkey);
        if (sn <= -100000) snprintf(extra, sizeof(extra), "  -  no SNR");
        else snprintf(extra, sizeof(extra), "  -  SNR %.1f dB", sn / 4.0);
    }
    const char* mute = is_muted(c->pubkey) ? "  " LV_SYMBOL_MUTE : "";
    if (c->path_len > 0) snprintf(route, sizeof(route), "%d hop%s", c->path_len, c->path_len == 1 ? "" : "s");
    else snprintf(route, sizeof(route), "%s", c->path_len < 0 ? "Flood" : "Direct");
    if (with_type)
        snprintf(out, n, "%s  -  %s  -  %s%s%s", type_label(c->type), when, route, extra, mute);
    else
        snprintf(out, n, "%s  -  %s%s%s", when, route, extra, mute);
}

static void contact_primary(const app_snapshot_t* s, int i, char* out, size_t n)
{
    int u = unread_dm(s, i);
    if (u > 0) { snprintf(out, n, "%d new", u > 99 ? 99 : u); return; }
    const contact_t* c = &s->contacts[i];
    for (int m = s->n_msgs - 1; m >= 0; --m) {
        const mc_msg_t* x = &s->msgs[m];
        if ((x->kind == MC_MSG_DM_IN || x->kind == MC_MSG_DM_OUT) && memcmp(x->prefix, c->pubkey, 6) == 0) {
            const char* who = x->kind == MC_MSG_DM_OUT ? "You" : (x->who[0] ? x->who : "Them");
            snprintf(out, n, "%.12s: %.40s", who, x->text);
            return;
        }
    }
    snprintf(out, n, "%s", type_label(c->type));
}

/* split is the two-line row. The one-line row puts "N new" in front of the type line. */
static void contact_row_text(const app_snapshot_t* s, int i, bool split, char* a, size_t an, char* b, size_t bn)
{
    char timeb[140];
    contact_time_line(s, &s->contacts[i], timeb, sizeof(timeb), !split);
    if (split) {
        contact_primary(s, i, a, an);
        snprintf(b, bn, "%.110s", timeb);
        return;
    }
    int u = unread_dm(s, i);
    if (u > 0) snprintf(a, an, "%d new  -  %.120s", u > 99 ? 99 : u, timeb);
    else snprintf(a, an, "%.160s", timeb);
    if (bn) b[0] = 0;
}

static void channel_texts(const app_snapshot_t* s, uint8_t c, char* kind, size_t kn, char* prev, size_t pn, char* one, size_t on)
{
    snprintf(kind, kn, "%s%s", chan_kind_name(s->channels[c].kind),
             chan_muted(s->channels[c].name) ? "  " LV_SYMBOL_MUTE : "");
    prev[0] = 0;
    for (int i = s->n_msgs - 1; i >= 0; --i) {
        const mc_msg_t* m = &s->msgs[i];
        if ((m->kind == MC_MSG_CHANNEL || m->kind == MC_MSG_CHAN_OUT) && m->chan == c) {
            const char* who = m->kind == MC_MSG_CHAN_OUT ? "You" : m->who;
            snprintf(prev, pn, "%.18s: %.40s", who[0] ? who : "?", m->text);
            break;
        }
    }
    if (!prev[0]) snprintf(prev, pn, "No messages yet");
    snprintf(one, on, "%.70s", prev[0] && strcmp(prev, "No messages yet") != 0 ? prev : kind);
}

/* Rows are added a few at a time so opening Contacts does not freeze the screen
 * while eighty rows are built. The rest follows on s_fill_tm. */
static uint16_t s_cord[MC_MAX_CONTACTS];
static int s_cord_n, s_cord_shown, s_cord_at, s_cord_bkt;
static int32_t s_cord_keep_y;
static bool s_cord_on;
static lv_timer_t* s_fill_tm;
static bool s_list_drop; /* s_fill_tm is removing rows, a few at a time */

static void contacts_fill_stop(void)
{
    s_cord_on = false;
    /* The same timer deletes leftover rows. Don't pause it then. */
    if (s_list_drop) return;
    if (s_fill_tm) lv_timer_pause(s_fill_tm);
}

static void list_drop_arm(void)
{
    if (s_list_drop) return;
    /* No timer means nothing would finish the drop, and rebuild would wait forever. */
    if (!s_fill_tm || !s_list || lv_obj_get_child_count(s_list) == 0) return;
    s_list_drop = true;
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_layout(s_list, LV_LAYOUT_NONE); /* a flex reflow of every remaining row is what ran long */
    lv_timer_resume(s_fill_tm);
}

/* true once the list is empty. */
static bool list_drop_slice(void)
{
    int budget = 4;
    while (budget-- && s_list && lv_obj_get_child_count(s_list) > 0)
        lv_obj_delete(lv_obj_get_child(s_list, 0));
    if (s_list && lv_obj_get_child_count(s_list) > 0) return false;
    s_list_drop = false;
    if (s_list) lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    if (s_fill_tm) lv_timer_pause(s_fill_tm);
    return true;
}

static void contacts_one(const app_snapshot_t* s, int i)
{
    const contact_t* c = &s->contacts[i];
    int bkt = contact_bucket(c);
    if (bkt != 99 && bkt != s_cord_bkt) {
        if (bkt != 50 || s_cord_bkt != 1000) section(bucket_name(bkt));
        s_cord_bkt = bkt;
    }
    char meta[180], dump[4];
    contact_row_text(s, i, false, meta, sizeof(meta), dump, sizeof(dump));
    bool ex = s_exp_kind == 1 && memcmp(s_exp_key, c->pubkey, 32) == 0;
    s_row_expand = ex ? 1 : 0;
    lv_obj_t* r = list_row(c->type, c->name, meta, nullptr, unread_dm(s, i), contact_pick_cb, i);
    s_row_expand = -1;
    if (!r) return;
    lv_obj_set_user_data(r, (void*)(uintptr_t)(i + 1));
    if (ex) detail_contact(s, i);
}

static void contacts_step(const app_snapshot_t* s, int budget_us)
{
    if (!s_cord_on || !s) return;
    int64_t t0 = esp_timer_get_time();
    s_row_menu_cb = contact_menu_cb;
    bool any = false;
    while (s_cord_at < s_cord_shown) {
        if (any && esp_timer_get_time() - t0 >= budget_us) break;
        contacts_one(s, s_cord[s_cord_at]);
        s_cord_at++;
        any = true;
    }
    s_row_menu_cb = nullptr;
    if (s_cord_at < s_cord_shown) {
        if (s_fill_tm) { lv_timer_resume(s_fill_tm); lv_timer_reset(s_fill_tm); }
        return;
    }
    s_cord_on = false;
    if (s_fill_tm) lv_timer_pause(s_fill_tm);
    if (s_cord_n > s_cord_shown) {
        char t[64];
        snprintf(t, sizeof(t), "Showing %d of %d - search to find more", s_cord_shown, s_cord_n);
        note(t);
    }
    if (s_cord_keep_y > 0) {
        lv_obj_update_layout(s_list);
        lv_obj_scroll_to_y(s_list, s_cord_keep_y, LV_ANIM_OFF);
    }
    s_cord_keep_y = 0;
}

static void contacts_fill_cb(lv_timer_t*)
{
    if (s_list_drop) {
        if (list_drop_slice()) mark();
        return;
    }
    if (!s_cord_on || s_view != V_CONTACTS) {
        contacts_fill_stop();
        return;
    }
    contacts_step(snapbuf(), 8000);
}

static void view_contacts(const app_snapshot_t* s)
{
    char ph[40];
    snprintf(ph, sizeof(ph), "Search %u Contacts...", (unsigned)s->n_contacts);
    lv_textarea_set_placeholder_text(s_search, ph);
    s_cord_on = false;
    if (!online(s) && s->n_contacts == 0) {
        note("Not connected to a radio.\nOpen Settings (gear, bottom right) > Radio link.");
        return;
    }
    if (s->n_contacts == 0) { note("No contacts yet.\nNodes appear here when they advert."); return; }
    const char* q = lv_textarea_get_text(s_search);
    int n = 0;
    for (int i = 0; i < s->n_contacts; ++i) {
        if (!contact_shown(&s->contacts[i])) continue;
        if (q && q[0] && !strcasestr(s->contacts[i].name, q)) continue;
        s_cord[n++] = (uint16_t)i;
    }
    for (int a = 1; a < n; ++a) {
        uint16_t v = s_cord[a];
        int b = a - 1;
        while (b >= 0 && contact_before(s, v, s_cord[b])) {
            s_cord[b + 1] = s_cord[b];
            --b;
        }
        s_cord[b + 1] = v;
    }
    s_cord_n = n;
    s_cord_shown = n > LIST_MAX ? LIST_MAX : n;
    s_cord_at = 0;
    s_cord_bkt = 1000;
    if (!n) {
        note(q && q[0] ? "No contacts match the search." : "No contacts match.");
        return;
    }
    s_cord_on = true;
    contacts_step(s, 16000); /* first screenful, then the timer adds the rest */
}

static const char* chan_kind_name(uint8_t kind)
{
    if (kind == MC_CHAN_PUBLIC) return "Public Channel";
    if (kind == MC_CHAN_HASHTAG) return "Hashtag Channel";
    if (kind == MC_CHAN_OPEN) return "Open Channel";
    return "Private Channel";
}

static void view_channels(const app_snapshot_t* s)
{
    bool any = false;
    int used = 0;
    for (uint8_t c = 0; c < MC_MAX_CHANNELS; ++c) used += s->channels[c].present;
    if (online(s) && ble_transport_channels_ready()) {
        char t[48];
        snprintf(t, sizeof(t), "%d OF %u CHANNEL SLOTS USED", used, ble_transport_channel_slots());
        section(t);
    }
    s_row_menu_cb = channel_menu_cb;
    for (uint8_t c = 0; c < MC_MAX_CHANNELS; ++c) {
        if (!s->channels[c].present) continue;
        any = true;
        char kind[48], prev[80], one[80];
        channel_texts(s, c, kind, sizeof(kind), prev, sizeof(prev), one, sizeof(one));
        (void)kind;
        (void)prev;
        bool ex = s_exp_kind == 2 && s_exp_chan == c;
        s_row_expand = ex ? 1 : 0;
        lv_obj_t* r = list_row(0, s->channels[c].name, one, nullptr,
                               unread_ch(s, c), channel_pick_cb, c);
        s_row_expand = -1;
        if (!r) continue;
        lv_obj_set_user_data(r, (void*)(uintptr_t)(c + 1));
        /* channel avatar: '#' */
        lv_obj_t* av = lv_obj_get_child(r, 0);
        if (av) set_lbl(lv_obj_get_child(av, 0), s->channels[c].kind == MC_CHAN_PUBLIC ? LV_SYMBOL_HOME : "#");
        if (ex) detail_channel(s, c);
    }
    s_row_menu_cb = nullptr;
    if (!any) {
        bool up = online(s);
        note(!up ? "Not connected to a radio." : ble_transport_channels_ready() ? "No channels" : "Reading channels...");
        if (up) ble_transport_load_channels();
    }
    if (online(s)) {
        lv_obj_t* row = box(s_list, C_BG);
        lv_obj_set_size(row, LV_PCT(100), 120);
        lv_obj_t* b = make_btn(row, LV_SYMBOL_PLUS "  Add Channel", 360, 72, C_BLUE, 0xFFFFFF, add_open_cb, nullptr);
        lv_obj_center(b);
        lv_obj_set_style_radius(b, 28, 0);
    }
}

static void view_map(const app_snapshot_t*) {}
[[maybe_unused]] static void view_map_old(const app_snapshot_t*)
{
    lv_obj_t* l = label(s_list, LV_SYMBOL_GPS, &lv_font_montserrat_48, C_DIM);
    lv_obj_set_width(l, LV_PCT(100));
    lv_obj_set_style_pad_top(l, 200, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    note("Map coming soon\nNodes with a position will be shown here.");
}

static void day_label(uint32_t ts, char* out, size_t n)
{
    time_t t = ts, now = time(nullptr);
    struct tm a, b;
    localtime_r(&t, &a);
    localtime_r(&now, &b);
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) { snprintf(out, n, "Today"); return; }
    time_t y = now - 86400;
    struct tm c;
    localtime_r(&y, &c);
    if (a.tm_year == c.tm_year && a.tm_yday == c.tm_yday) { snprintf(out, n, "Yesterday"); return; }
    strftime(out, n, "%a %d %b %Y", &a);
}

static void date_sep(uint32_t ts)
{
    char d[32];
    day_label(ts, d, sizeof(d));
    lv_obj_t* row = box(s_list, C_BG);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_size(row, LV_PCT(100), 44);
    lv_obj_t* pill = box(row, C_SURF);
    lv_obj_set_size(pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(pill, 14, 0);
    lv_obj_set_style_pad_hor(pill, 14, 0);
    lv_obj_set_style_pad_ver(pill, 4, 0);
    label(pill, d, FONT_META, C_MID);
    lv_obj_center(pill);
}

/* Rendered chat bubbles, so new messages append and status changes edit one label. */
typedef struct { uint32_t id; uint8_t status, attempt; lv_obj_t* row; lv_obj_t* b; lv_obj_t* meta; uint16_t heard; } shown_t;
static shown_t s_shown[MC_MAX_MSGS];
static int s_n_shown, s_chat_last_day = -1;
static bool s_chat_built;

static uint32_t meta_fmt(const mc_msg_t* m, bool chan, char* meta, size_t n)
{
    bool out = !is_in(m);
    char tm[24];
    time_t tt = m->ts;
    struct tm lt;
    localtime_r(&tt, &lt);
    if (m->ts > 1600000000u) strftime(tm, sizeof(tm), "%H:%M", &lt);
    else snprintf(tm, sizeof(tm), "--:--");
    uint32_t col = C_DIM;
    if (!out) {
        uint32_t v = m->rtt_ms; /* incoming: route + signal (see MC_IN_META) */
        if (MC_IN_KNOWN(v)) {
            int h = MC_IN_HOPS(v);
            char r[20], q[24] = "";
            if (h == 0xFF) snprintf(r, sizeof(r), "direct route");
            else if (h == 0) snprintf(r, sizeof(r), "no hops");
            else snprintf(r, sizeof(r), "%d hop%s", h, h == 1 ? "" : "s");
            if (MC_IN_HAS_SNR(v)) snprintf(q, sizeof(q), "  -  SNR %.1f", MC_IN_SNR4(v) / 4.0);
            snprintf(meta, n, "%s  -  %s%s", tm, r, q);
        } else snprintf(meta, n, "%s", tm);
    } else if (chan) { /* our post: Sending... -> Sent -> Heard by N (repeaters heard relaying it) */
        mc_heard_t h;
        int hn = heard_count(m->id, &h);
        if (m->status == MC_ST_SENDING) snprintf(meta, n, "%s  Sending...", tm);
        else if (m->status == MC_ST_FAILED) { snprintf(meta, n, "%s  Not sent", tm); col = C_RED; }
        else if (hn > 0) { snprintf(meta, n, "%s  Heard by %d", tm, hn); col = C_GREEN; }
        else if (hn == 0) snprintf(meta, n, "%s  %s%s", tm, h.unconfirmed ? "Sent?" : "Sent", h.expired ? ", not heard" : "");
        else snprintf(meta, n, "%s  Sent", tm);
    } else { /* our DM: repeater echoes plus the recipient's delivery ack */
        mc_heard_t h;
        int hn = heard_count(m->id, &h);
        char hb[24] = "";
        if (hn > 0) snprintf(hb, sizeof(hb), ", heard by %d", hn);
        switch (m->status) {
        case MC_ST_SENDING: snprintf(meta, n, "%s  Sending...%s", tm, hb); break;
        case MC_ST_RETRYING: snprintf(meta, n, "%s  Retrying (%u/3)...%s", tm, m->attempt + 1, hb); break;
        case MC_ST_DELIVERED:
            if (hn > 0 && m->rtt_ms > 1) snprintf(meta, n, "%s  Delivered " LV_SYMBOL_OK " (heard by %d, %.1fs)", tm, hn, m->rtt_ms / 1000.0);
            else if (hn > 0) snprintf(meta, n, "%s  Delivered " LV_SYMBOL_OK " (heard by %d)", tm, hn);
            else if (m->rtt_ms > 1) snprintf(meta, n, "%s  Delivered " LV_SYMBOL_OK "  %.1fs", tm, m->rtt_ms / 1000.0);
            else snprintf(meta, n, "%s  Delivered " LV_SYMBOL_OK, tm);
            col = C_GREEN;
            break;
        case MC_ST_FAILED:
            if (hn > 0) snprintf(meta, n, "%s  Not delivered, heard by %d - tap to retry " LV_SYMBOL_REFRESH, tm, hn);
            else snprintf(meta, n, "%s  Failed - tap to retry " LV_SYMBOL_REFRESH, tm);
            col = C_RED;
            break;
        default:
            if (hn > 0) snprintf(meta, n, "%s  Heard by %d", tm, hn);
            else snprintf(meta, n, "%s  Sent%s", tm, hn == 0 && h.expired ? ", not heard" : "");
            break;
        }
    }
    return col;
}

static void bubble(const mc_msg_t* m, bool chan)
{
    bool out = !is_in(m);
    lv_obj_t* row = box(s_list, C_BG);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, out ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          out ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(row, 2, 0);
    lv_obj_set_style_pad_bottom(row, 4, 0);
    if ((chan || s_chat_room) && !out && m->who[0]) label(row, m->who, FONT_META, C_BLUE);
    bool failed = out && m->status == MC_ST_FAILED;
    lv_obj_t* b = box(row, out ? (failed ? C_BUBBLE_FAIL : C_BLUE) : C_BUBBLE_IN);
    lv_obj_set_style_radius(b, 16, 0);
    lv_obj_set_style_pad_hor(b, 14, 0);
    lv_obj_set_style_pad_ver(b, 6, 0);
    lv_obj_set_size(b, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    const int bmax = M_SCREEN_W * 85 / 100 < 820 ? M_SCREEN_W * 85 / 100 : 820; /* landscape: wider bubbles, fewer lines */
    lv_obj_set_style_max_width(b, bmax, 0);
    lv_obj_t* t = label(b, m->text, FONT_BODY, out ? 0xFFFFFF : C_INK);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(t, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(t, bmax - 28, 0);
    if (!out && !chan && fm_invite_is(m)) {
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(b, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(b, 6, 0);
        lv_obj_t* cap = label(b, LV_SYMBOL_GPS "  Find My invite", FONT_META, C_BLUE);
        lv_obj_move_to_index(cap, 0);
        lv_obj_t* jb = make_btn(b, LV_SYMBOL_OK "  Join Find My", LV_SIZE_CONTENT, 48, C_BLUE, 0xFFFFFF,
                                fm_invite_btn_cb, (void*)(uintptr_t)m->id, FONT_BODY);
        lv_obj_set_style_min_width(jb, 180, 0);
        lv_obj_set_style_pad_hor(jb, 14, 0);
        lv_obj_add_flag(jb, LV_OBJ_FLAG_CLICKABLE);
    } else if (!out && ch_link_is(m) && !fm_invite_is(m)) {
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(b, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(b, 6, 0);
        lv_obj_t* cap = label(b, LV_SYMBOL_LIST "  Channel link", FONT_META, C_BLUE);
        lv_obj_move_to_index(cap, 0);
        lv_obj_t* jb = make_btn(b, LV_SYMBOL_OK "  Join channel", LV_SIZE_CONTENT, 48, C_BLUE, 0xFFFFFF,
                                ch_join_btn_cb, (void*)(uintptr_t)m->id, FONT_BODY);
        lv_obj_set_style_min_width(jb, 180, 0);
        lv_obj_set_style_pad_hor(jb, 14, 0);
        lv_obj_add_flag(jb, LV_OBJ_FLAG_CLICKABLE);
    }
    char meta[96];
    uint32_t col = meta_fmt(m, chan, meta, sizeof(meta));
    lv_obj_t* ml = label(row, meta, FONT_SMALL, col);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE); /* long-press: message menu */
    lv_obj_add_event_cb(row, bubble_long_cb, LV_EVENT_LONG_PRESSED, (void*)(uintptr_t)m->id);
    if (out && !chan) /* tap: retry while Failed, otherwise the repeaters heard relaying it (retry_cb) */
        lv_obj_add_event_cb(row, retry_cb, LV_EVENT_SHORT_CLICKED, (void*)(uintptr_t)m->id);
    else if (out) /* our post: tap lists the repeaters heard relaying it */
        lv_obj_add_event_cb(row, heard_cb, LV_EVENT_SHORT_CLICKED, (void*)(uintptr_t)m->id);
    else if (!out) /* tap a received message: its menu (Reply, Ack with SNR / hops / route, ...) */
        lv_obj_add_event_cb(row, bubble_long_cb, LV_EVENT_SHORT_CLICKED, (void*)(uintptr_t)m->id);
    if (s_n_shown < MC_MAX_MSGS) s_shown[s_n_shown++] = { m->id, m->status, m->attempt, row, b, ml, out ? heard_sig(m->id) : (uint16_t)0 };
}

static bool chat_vis(const mc_msg_t* m, bool chan)
{
    if (!chan) return (m->kind == MC_MSG_DM_IN || m->kind == MC_MSG_DM_OUT) && memcmp(m->prefix, s_dm_key, 6) == 0;
    return (m->kind == MC_MSG_CHANNEL || m->kind == MC_MSG_CHAN_OUT) && m->chan == s_channel;
}

static void chat_add(const mc_msg_t* m, bool chan)
{
    if (m->ts > 1600000000u) {
        time_t tt = m->ts;
        struct tm lt;
        localtime_r(&tt, &lt);
        int day = lt.tm_year * 400 + lt.tm_yday;
        if (day != s_chat_last_day) { date_sep(m->ts); s_chat_last_day = day; }
    }
    bubble(m, chan);
}

static void chat_mark_read(const app_snapshot_t* s, bool chan)
{
    uint32_t ts = 0, id = 0;
    for (int i = 0; i < s->n_msgs; ++i) {
        const mc_msg_t* m = &s->msgs[i];
        if (!chat_vis(m, chan)) continue;
        if (m->ts > ts) ts = m->ts;
        if (m->id > id) id = m->id;
    }
    if (!id) id = 1; /* empty thread: the next real id counts as new */
    if (chan && s_channel < MC_MAX_CHANNELS) {
        if (s_seen_ch[s_channel] != ts || s_seen_ch_id[s_channel] != id) {
            s_seen_ch[s_channel] = ts;
            s_seen_ch_id[s_channel] = id;
            s_seen_dirty = true;
        }
    } else if (!chan) seen_set(s_dm_key, ts, id);
}

/* Update an already-built chat in place. Returns false when a full rebuild is needed. */
static bool chat_incremental(const app_snapshot_t* s)
{
    if (!s_chat_built) return false;
    bool chan = s_dm == -1;
    if (!chan) { int d = find_contact(s, s_dm_key); s_dm = d >= 0 ? d : -2; }
    int k = 0, added = 0;
    for (int i = 0; i < s->n_msgs; ++i) {
        const mc_msg_t* m = &s->msgs[i];
        if (!chat_vis(m, chan)) continue;
        if (k < s_n_shown) {
            shown_t* sh = &s_shown[k++];
            if (sh->id != m->id) return false; /* history shifted: rebuild */
            uint16_t hs = is_in(m) ? 0 : heard_sig(m->id);
            if (sh->status == m->status && sh->attempt == m->attempt && sh->heard == hs) continue;
            sh->status = m->status;
            sh->attempt = m->attempt;
            sh->heard = hs;
            char meta[96];
            uint32_t col = meta_fmt(m, chan, meta, sizeof(meta));
            set_lbl(sh->meta, meta);
            lv_obj_set_style_text_color(sh->meta, lv_color_hex(col), 0);
            if (!is_in(m)) {
                bool failed = m->status == MC_ST_FAILED;
                lv_obj_set_style_bg_color(sh->b, lv_color_hex(failed ? C_BUBBLE_FAIL : C_BLUE), 0);
            }
            continue;
        }
        if (s_n_shown == 0 && added == 0) return false; /* "No messages yet" note on screen */
        chat_add(m, chan);
        k++;
        added++;
    }
    if (k != s_n_shown) return false;
    if (added) {
        lv_obj_update_layout(s_list);
        lv_obj_scroll_to_y(s_list, LV_COORD_MAX, LV_ANIM_OFF);
    }
    chat_mark_read(s, chan);
    return true;
}

static void view_chat(const app_snapshot_t* s)
{
    bool chan = s_dm == -1;
    if (!chan) {
        s_dm = find_contact(s, s_dm_key);
        if (s_dm < 0) s_dm = -2; /* keep the chat open; contact may be re-syncing */
    }
    s_n_shown = 0;
    s_chat_last_day = -1;
    s_chat_room = !chan && s_dm >= 0 && s->contacts[s_dm].type == MC_ADV_ROOM;
    if (s_chat_room && !login_find(s_dm_key)) {
        lv_obj_t* bn = box(s_list, C_SURF);
        lv_obj_set_size(bn, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_radius(bn, 12, 0);
        lv_obj_set_style_pad_all(bn, 12, 0);
        lv_obj_set_style_margin_top(bn, 8, 0);
        lv_obj_t* bl = label(bn, "Log in to this room to receive and post messages.", FONT_META, C_INK);
        lv_obj_set_width(bl, 330);
        lv_label_set_long_mode(bl, LV_LABEL_LONG_WRAP);
        lv_obj_align(bl, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t* bb = make_btn(bn, "Log in", 200, 72, C_BLUE, 0xFFFFFF, room_login_cb, nullptr);
        lv_obj_set_style_radius(bb, 26, 0);
        lv_obj_align(bb, LV_ALIGN_RIGHT_MID, 0, 0);
    }
    for (int i = 0; i < s->n_msgs; ++i)
        if (chat_vis(&s->msgs[i], chan)) chat_add(&s->msgs[i], chan);
    if (!s_n_shown) note("No messages yet");
    s_chat_built = true;
    chat_mark_read(s, chan);
    lv_obj_update_layout(s_list);
    lv_obj_scroll_to_y(s_list, LV_COORD_MAX, LV_ANIM_OFF);
}

static int32_t s_gps_lat, s_gps_lon;

/* ---------- screensaver: dim the backlight after inactivity ---------- */

#define DIM_PERMILLE 316 /* 10% of full light (the backlight curve is squared: 0.316^2 = 0.10) */
static uint16_t  s_dim_s = 60;      /* seconds of no touch / key before dimming; 0 = never */
static bool      s_map_big = true;  /* map street names 2x and bold */
static bool      s_dimmed;
static lv_obj_t* s_wake_shield;     /* swallows the touch that wakes the screen */
static void idle_dismiss(void);
static void idle_tick(const app_snapshot_t* s);
static bool idle_up(void);
static void idle_raise(void);
static void update_chrome(const app_snapshot_t* s);

static void dim_load(void)
{
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READONLY, &h) != ESP_OK) return;
    uint16_t v;
    if (nvs_get_u16(h, "dim_s", &v) == ESP_OK) s_dim_s = v;
    uint8_t mb;
    if (nvs_get_u8(h, "mapbig", &mb) == ESP_OK) s_map_big = mb != 0;
    nvs_close(h);
}

static void dim_save(void)
{
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u16(h, "dim_s", s_dim_s);
    nvs_set_u8(h, "mapbig", s_map_big ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

static void shield_cb(lv_event_t* e);

static bool pin_open(void)
{
    return s_pin_box && !lv_obj_has_flag(s_pin_box, LV_OBJ_FLAG_HIDDEN);
}

static void shield_remove(void)
{
    if (s_wake_shield) { lv_obj_delete_async(s_wake_shield); s_wake_shield = nullptr; }
}

static void shield_arm(void)
{
    if (s_wake_shield) return;
    s_wake_shield = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_wake_shield);
    lv_obj_set_size(s_wake_shield, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_wake_shield, 0, 0);
    lv_obj_add_flag(s_wake_shield, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_wake_shield, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_wake_shield, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(s_wake_shield, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_event_cb(s_wake_shield, shield_cb, LV_EVENT_ALL, nullptr);
}

/* Brighten without leaving the route screensaver (zoom / originator buttons). */
static void screen_undim(void)
{
    if (s_lk_blank) return;
    lv_display_trigger_activity(nullptr);
    if (s_dimmed) {
        s_dimmed = false;
        backlight_fade_to(1000, 120);
        ESP_LOGI("ui", "screen wake");
    }
    shield_remove();
}

/* Restore full brightness. keep_shield: the waking touch is still down, so
 * the shield stays until it lifts and the tap never reaches the UI.
 * A touch or key on the message-route screensaver drops it, except the
 * zoom and centre-on-originator buttons, which only undim. */
static void screen_wake(bool keep_shield, bool gentle = false)
{
    if (s_lk_blank) return; /* power-menu blank: only a touch or key turns it on */
    lv_display_trigger_activity(nullptr);
    if (s_dimmed) {
        s_dimmed = false;
        /* Touch or a key: quick ramp. gentle is a slower fade. */
        backlight_fade_to(1000, gentle ? 900 : 120);
        ESP_LOGI("ui", "screen wake");
    }
    if (idle_up() && !s_idl_view_lock) idle_dismiss();
    if (!keep_shield) shield_remove();
}

static void shield_cb(lv_event_t* e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_PRESSED) screen_wake(true);
    else if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) shield_remove();
}

static void screen_dim(void)
{
    if (s_dimmed || s_lk_blank) return;
    s_dimmed = true;
    backlight_fade_to(DIM_PERMILLE, 1500);
    /* The saver overlay already owns touches; a wake shield would sit on top
     * of its zoom buttons and turn the first tap into a dismiss. */
    if (idle_up()) idle_raise();
    else shield_arm();
    ESP_LOGI("ui", "screen dimmed after %us idle", (unsigned)s_dim_s);
}

/* Called from the 300 ms UI tick. Touch resets LVGL's inactivity clock by
 * itself; the physical keyboard resets it in ui_kbd_feed(). A new message
 * does not light the screen. After the idle timeout, idle_tick shows the
 * last message's route on the map. Dim still follows s_dim_s. Travel lock
 * keeps the screen the user locked, and does not start the screensaver. */
static void dim_tick(const app_snapshot_t* s)
{
    if (s_lk_blank || s_lk_on || pin_open()) {
        if (idle_up()) idle_dismiss();
        return;
    }
    uint32_t idle = lv_display_get_inactive_time(nullptr);
    if (s_dimmed && !s_wake_shield && idle < 1000) {
        /* Zoom / originator taps reset inactivity; only undim if the saver is up. */
        if (idle_up()) screen_undim();
        else screen_wake(false);
    } else if (!s_dimmed && s_dim_s && idle >= (uint32_t)s_dim_s * 1000u) {
        screen_dim();
    }
    idle_tick(s);
}

static void theme_cb(lv_event_t*)
{
    theme_set_dark(!theme_is_dark());
    mark();
}

static void mapbig_cb(lv_event_t*)
{
    s_map_big = !s_map_big;
    map_set_big_labels(s_map_big);
    dim_save();
    mark();
}

/* ---------- lock screen / power menu, and the one Settings screen ---------- */
#define LK_RAISE_EXTRA() do { if (s_wake_shield) lv_obj_move_foreground(s_wake_shield); } while (0)
#define LK_KEY_W 120
#define LK_KEY_H 78
#define LK_SHUTDOWN_BODY "Closes the Bluetooth link to the radio, then switches the Tab5 off through its power chip. " \
                         "On USB power it may stay powered but asleep. Press the power button to start it again."
static void lk_backlight(bool on)
{
    if (on) { s_dimmed = false; shield_remove(); backlight_fade_to(1000, 150); }
    else backlight_set_permille(0);
}
#include "ui_lock.inc"
#include "ui_settings.inc"
#include "ui_compass.inc"
static void dots(lv_obj_t* b, uint32_t col);
static lv_obj_t* map_fab(lv_obj_t* parent, const char* sym, lv_event_cb_t cb, void* ud);
#include "ui_foot.inc"
#include "ui_idle.inc"

/* Settings > Radio link: the BLE link to the radio - status, scan, pair, unpair. */
static void view_device(const app_snapshot_t* s)
{
    s_st_n = 0; /* the connection-type rows use the Settings row actions */
    s_st_anchor = nullptr;
    section("CONNECTION");
    char l1[64];
    snprintf(l1, sizeof(l1), "%s", s->detail[0] ? s->detail : "-");
    list_row(MC_ADV_REPEATER, s->self.name[0] ? s->self.name : "No radio", l1,
             online(s) ? "Connected" : nullptr, 0, nullptr, 0, false);
#ifdef UI_HAS_MBUS
    st_conn_choices(online(s));
    if (ble_transport_radio_if() == RADIO_IF_LOCAL) {
        note("Local Wio-SX1262 on the M5-Bus: MeshCore runs on the Tab5 itself (Transmit is your choice: Settings > Local radio, kept after restarts).");
        return;
    }
    if (radio_if_is_serial(ble_transport_radio_if())) {
        note(ble_transport_radio_if() == RADIO_IF_SERIAL_MBUS
                 ? "Serial companion on the M5-Bus: pin 14 G37 is Tab5 TX, pin 13 G38 is Tab5 RX, 115200 baud. Tap Bluetooth above to pair a radio instead."
                 : "Serial companion on Port A: white G54 is Tab5 TX, yellow G53 is Tab5 RX, 115200 baud. Tap Bluetooth above to pair a radio instead.");
        return;
    }
#endif
    section("NEARBY RADIOS");
    if (s->n_scan == 0) note(s->stage == CONN_SCANNING ? "Scanning..." : "Tap Scan to look for MeshCore radios");
    for (int i = 0; i < s->n_scan; ++i) {
        char meta[32];
        snprintf(meta, sizeof(meta), "Signal %d dBm  -  tap to pair", s->scan[i].rssi);
        list_row(MC_ADV_CHAT, s->scan[i].name, meta, nullptr, 0, scan_pick_cb, i, false);
    }
    lv_obj_t* row = box(s_list, C_BG);
    lv_obj_set_size(row, LV_PCT(100), 130);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    make_btn(row, LV_SYMBOL_REFRESH "  Scan", 220, 72, C_BLUE, 0xFFFFFF, scan_cb, nullptr);
    make_btn(row, LV_SYMBOL_CLOSE "  Unpair", 220, 72, C_SURF, C_RED, forget_cb, nullptr);
}

/* ---------- app bar / chrome ---------- */

/* Header sort / filter / group. Setting a style always invalidates, so the
 * last paint is remembered and skipped when nothing changed. */
static void tool_paint(lv_obj_t* b, bool show, bool on, uint8_t* cache)
{
    if (!b) return;
    uint8_t next = (uint8_t)((show ? 2 : 0) | (on ? 1 : 0));
    if (*cache == next) return;
    *cache = next;
    if (show) lv_obj_remove_flag(b, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
    if (!show) return;
    lv_obj_set_style_bg_color(b, lv_color_hex(on ? C_BLUE : C_NAV_BG), 0); /* footer icon: lit when not the default */
    lv_obj_t* l = lv_obj_get_child(b, 0);
    if (l) lv_obj_set_style_text_color(l, lv_color_hex(on ? 0xFFFFFF : C_MID), 0);
}

static void update_chrome(const app_snapshot_t* s)
{
    char sub[96];
    bool chat = s_view == V_CHAT;
    bool dev = s_view == V_DEVICE || s_view == V_SETTINGS || s_view == V_GPS || s_view == V_COMPASS;
    bool page = s_view == V_PAGE;
    if (page) {
        const char* pt = page_title();
        int pi = find_contact(s, s_page_key);
        if (s_page == P_CHAN) {
            set_lbl(s_title, pt);
            snprintf(sub, sizeof(sub), "%s", s_page_chan < MC_MAX_CHANNELS ? s->channels[s_page_chan].name : "");
        } else {
            set_lbl(s_title, pt ? pt : pi >= 0 ? s->contacts[pi].name : "Remote node");
            if (pi >= 0) snprintf(sub, sizeof(sub), "%s%s%s", pt ? s->contacts[pi].name : type_label(s->contacts[pi].type),
                                  pt ? "  -  " : "", pt ? type_label(s->contacts[pi].type) : "");
            else snprintf(sub, sizeof(sub), "-");
        }
    } else if (chat) {
        int di = s_dm != -1 ? find_contact(s, s_dm_key) : -1;
        if (s_dm != -1) {
            const contact_t* c = di >= 0 ? &s->contacts[di] : nullptr;
            if (c) set_lbl(s_title, c->name);
            if (!c) snprintf(sub, sizeof(sub), "Updating...");
            else if (c->path_len < 0) snprintf(sub, sizeof(sub), "Flood");
            else if (c->path_len == 0) snprintf(sub, sizeof(sub), "Direct");
            else snprintf(sub, sizeof(sub), "Direct  -  %d hop%s", c->path_len, c->path_len == 1 ? "" : "s");
        } else {
            set_lbl(s_title, s_channel < MC_MAX_CHANNELS && s->channels[s_channel].present ?
                                           s->channels[s_channel].name : "Channel");
            snprintf(sub, sizeof(sub), "%s", chan_kind_name(s->channels[s_channel].kind));
        }
    } else if (s_view == V_GPS) {
        set_lbl(s_title, "GPS");
        if (!online(s)) snprintf(sub, sizeof(sub), "%s", s->detail[0] ? s->detail : "Not connected");
#ifdef UI_HAS_MBUS
        else {
            int act = m5_gps_active_source();
            char st[64];
            m5_gps_status_line(st, sizeof(st));
            if (act == M5_GPS_SRC_LOCAL)
                snprintf(sub, sizeof(sub), "Local  -  %s", st);
            else if (s->self.tel_gps)
                snprintf(sub, sizeof(sub), "%s  -  live companion GPS",
                         m5_gps_source() == M5_GPS_SRC_AUTO ? "Auto" : "Companion");
            else
                snprintf(sub, sizeof(sub), "%s  -  %s",
                         m5_gps_source_name(m5_gps_source()),
                         s->self.gps == 2 ? "waiting for a fix" : s->self.name[0] ? s->self.name : "no fix");
        }
#else
        else if (s->self.tel_gps) snprintf(sub, sizeof(sub), "Live companion GPS");
        else snprintf(sub, sizeof(sub), "%s", s->self.gps == 2 ? "Waiting for a fix" : s->self.name);
#endif
    } else if (s_view == V_COMPASS) {
        set_lbl(s_title, "Compass");
        uint8_t k[32];
        int ci = map_nav_target(k) ? find_contact(s, k) : -1;
        if (ci >= 0) snprintf(sub, sizeof(sub), "%s", s->contacts[ci].name);
        else snprintf(sub, sizeof(sub), "Pick a contact to navigate to");
    } else if (s_view == V_FIND) {
        set_lbl(s_title, "Find My");
        if (!online(s)) snprintf(sub, sizeof(sub), "%s", s->detail[0] ? s->detail : "Not connected");
        else snprintf(sub, sizeof(sub), "Group %s%s", s_fm_ch_idx > 0 ? s_fm_ch : "not found", s_fm_share ? "  -  " LV_SYMBOL_GPS " sharing my location" : "");
    } else {
#ifdef UI_HAS_MBUS
        set_lbl(s_title, s_view == V_DEVICE ? (ble_transport_radio_if() == RADIO_IF_LOCAL ? "Local radio" : radio_if_is_serial(ble_transport_radio_if()) ? "Serial" : "Bluetooth")
                                             : s_view == V_SETTINGS ? "Settings" : s_view == V_TRACER ? "Activity" : "MeshCore");
#else
        set_lbl(s_title, s_view == V_DEVICE ? "Bluetooth" : s_view == V_SETTINGS ? "Settings" : s_view == V_TRACER ? "Activity" : "MeshCore");
#endif
        int p = batt_pct(s->self.batt_mv);
        const char* sh = s_fm_share ? LV_SYMBOL_GPS " Sharing location  -  " : "";
        if (online(s) && p >= 0) snprintf(sub, sizeof(sub), "%sBattery %d%%  -  %s", sh, p, s->self.name);
        else if (online(s)) snprintf(sub, sizeof(sub), "%s%s", sh, s->self.name);
        else snprintf(sub, sizeof(sub), "%s", s->detail[0] ? s->detail : "Not connected");
    }
    set_lbl(s_sub, sub);
    bool back = chat || dev || page;
    if (back) lv_obj_remove_flag(s_back, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_back, LV_OBJ_FLAG_HIDDEN);
    if (chat || dev || page) lv_obj_add_flag(s_actions, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_actions, LV_OBJ_FLAG_HIDDEN);
    static uint8_t paint_sort = 0xff, paint_filter = 0xff, paint_group = 0xff;
    bool tools = s_view == V_CONTACTS;
    tool_paint(s_tool_sort, tools, s_csort != CS_RECENT, &paint_sort);
    tool_paint(s_tool_filter, tools, s_cfilter != CF_ALL, &paint_filter);
    tool_paint(s_tool_group, tools, s_cgroup != 0, &paint_group);
    if (chat) lv_obj_remove_flag(s_chat_kebab, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_chat_kebab, LV_OBJ_FLAG_HIDDEN);

    if (idle_up() && !s_compose_overlay) {
        if (s_search_wrap) lv_obj_add_flag(s_search_wrap, LV_OBJ_FLAG_HIDDEN);
        st_tabs_show(false);
        if (s_chat_kebab) lv_obj_add_flag(s_chat_kebab, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_list, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_fm_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_appbar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_input, LV_OBJ_FLAG_HIDDEN);
        if (s_kb) lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_nav, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_map, LV_OBJ_FLAG_HIDDEN);
        map_set_visible(true);
        return;
    }

    bool kb_on = s_kbd_target && (!kbd_present() || OSK_FORCED);
    if (s_view == V_CONTACTS) lv_obj_remove_flag(s_search_wrap, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_search_wrap, LV_OBJ_FLAG_HIDDEN);
    st_tabs_show(s_view == V_SETTINGS);
    bool live = s_view == V_LIVE;
    bool map = s_view == V_MAP || s_view == V_TRACER || live;
    bool fmv = s_view == V_FIND;
    bool comp = s_view == V_COMPASS;
    if (map || fmv || comp) lv_obj_add_flag(s_list, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_list, LV_OBJ_FLAG_HIDDEN);
    compass_set_visible(comp);
    if (map) lv_obj_remove_flag(s_map, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_map, LV_OBJ_FLAG_HIDDEN);
    if (fmv) lv_obj_remove_flag(s_fm_box, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_fm_box, LV_OBJ_FLAG_HIDDEN);
    /* The map is full screen: no app bar or nav, floating buttons instead. */
    if (!(chat || dev || page)) lv_obj_add_flag(s_appbar, LV_OBJ_FLAG_HIDDEN); /* tabs: no header bar, the actions are footer icons */
    else lv_obj_remove_flag(s_appbar, LV_OBJ_FLAG_HIDDEN);
    if (s_compose_overlay) {
        /* Do not reparent or realign (that steals focus). Keep the
         * textarea targeted and the overlay stacked on layer_top, then
         * skip footer/badge restacks that can cover the keyboard. */
        compose_overlay_keep();
        if (s_kbd_target != s_compose) s_kbd_target = s_compose;
        lv_obj_add_flag(s_nav, LV_OBJ_FLAG_HIDDEN);
        return;
    } else if (chat || page_input()) lv_obj_remove_flag(s_input, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_input, LV_OBJ_FLAG_HIDDEN);
    if (!s_compose_overlay) {
        if (kb_on) lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        if (chat || dev || page || kb_on) lv_obj_add_flag(s_nav, LV_OBJ_FLAG_HIDDEN); /* maps fill the space above the footer */
        else lv_obj_remove_flag(s_nav, LV_OBJ_FLAG_HIDDEN);
    }
    static int last_kb = -1;
    if (last_kb != (int)kb_on) { /* the list shrinks / grows: keep the newest message in view */
        last_kb = kb_on;
        if (chat) { lv_obj_update_layout(lv_obj_get_screen(s_list)); lv_obj_scroll_to_y(s_list, LV_COORD_MAX, LV_ANIM_OFF); }
    }
    static int last_map = -1, last_fm = -1, last_tr = -1, last_live = -1;
    if (last_live == 1 && !live) { live_leave(); last_live = 0; }
    if (last_map != (int)map) { last_map = map; map_set_visible(map); } /* after the bars are hidden/shown */
    if (last_fm != (int)fmv) { last_fm = fmv; fm_set_visible(fmv); }
    int tr = s_view == V_TRACER;
    if (last_tr != tr) { last_tr = tr; map_set_tracer(tr); }
    if (last_live != 1 && live) { last_live = 1; live_begin(s); }
    map_nav_badges();
    ft_update(s);
}

static uint32_t fnv(uint32_t h, const void* p, size_t n)
{
    const uint8_t* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 16777619u;
    return h;
}

/* What this screen's structure shows. A new message must not change it:
 * the badge and the preview are written onto the existing rows. */
static uint32_t view_sig(const app_snapshot_t* s)
{
    uint32_t h = 2166136261u;
    h = fnv(h, &s_view, sizeof(s_view));
    h = fnv(h, &s->stage, sizeof(s->stage));
    if (s_view == V_HOME) return home_sig(s, h);
    { int rif = ble_transport_radio_if(); h = fnv(h, &rif, sizeof(rif)); } /* link type picked on the connect screen / Settings */
    if (s_view == V_SETTINGS) return fnv(h, &s->self, sizeof(s->self)) ^ (uint32_t)s->n_contacts ^ wifi_ui_sig();
    if (s_view == V_GPS) {
        /* Position, sats and heading update in place; do not hash them (that
         * rebuilt the page on every companion telemetry tick). */
        int8_t g = s->self.gps;
        h = fnv(h, &g, sizeof(g));
        h = fnv(h, &s_gps_adv_step, sizeof(s_gps_adv_step));
        bool fm = map_follow_me();
        h = fnv(h, &fm, 1);
        return h;
    }
    if (s_view == V_DEVICE) {
        h = fnv(h, &s->self, sizeof(s->self));
        h = fnv(h, &s->n_scan, sizeof(s->n_scan));
        if (s->n_scan > 0) h = fnv(h, s->scan, sizeof(s->scan[0]) * s->n_scan);
        return fnv(h, s->detail, sizeof(s->detail));
    }
    if (s_view == V_PAGE) return page_sig(s, h);
    if (s_view == V_CHAT) {
        bool chan = s_dm == -1;
        h = fnv(h, s_login, sizeof(s_login));
        h = fnv(h, &s_dm, sizeof(s_dm));
        h = fnv(h, s_dm_key, sizeof(s_dm_key));
        h = fnv(h, &s_channel, sizeof(s_channel));
        if (!chan) {
            int di = find_contact(s, s_dm_key);
            if (di >= 0) {
                h = fnv(h, s->contacts[di].name, sizeof(s->contacts[di].name));
                h = fnv(h, &s->contacts[di].path_len, sizeof(s->contacts[di].path_len));
                h = fnv(h, &s->contacts[di].type, 1);
            }
        } else if (s_channel < MC_MAX_CHANNELS) {
            h = fnv(h, &s->channels[s_channel], sizeof(s->channels[s_channel]));
        }
        for (int i = 0; i < s->n_msgs; ++i) {
            const mc_msg_t* m = &s->msgs[i];
            if (!chat_vis(m, chan)) continue;
            h = fnv(h, &m->id, 4);
            h = fnv(h, &m->status, 1);
            h = fnv(h, &m->attempt, 1);
        }
        uint32_t hg = ble_transport_heard_gen();
        return fnv(h, &hg, 4);
    }
    if (s_view == V_CHANNELS) {
        h = fnv(h, s->channels, sizeof(s->channels));
        h = fnv(h, &s_exp_kind, sizeof(s_exp_kind));
        h = fnv(h, &s_exp_chan, sizeof(s_exp_chan));
        return fnv(h, s_mute_ch, 4 * (size_t)s_n_mute_ch);
    }
    if (s_view == V_CONTACTS) {
        h = fnv(h, &s_csort, 1);
        h = fnv(h, &s_cgroup, 1);
        h = fnv(h, &s_cfilter, 1);
        h = fnv(h, &s_exp_kind, sizeof(s_exp_kind));
        h = fnv(h, s_exp_key, sizeof(s_exp_key));
        const char* q = s_search ? lv_textarea_get_text(s_search) : "";
        if (q && q[0]) h = fnv(h, q, strlen(q));
        h = fnv(h, &s->n_contacts, sizeof(s->n_contacts));
        for (int i = 0; i < s->n_contacts; ++i) {
            const contact_t* c = &s->contacts[i];
            h = fnv(h, c->name, sizeof(c->name));
            h = fnv(h, &c->type, 1);
            h = fnv(h, &c->path_len, sizeof(c->path_len));
            h = fnv(h, &c->last_advert, 4);
            h = fnv(h, &c->lat_e6, 4);
            h = fnv(h, &c->lon_e6, 4);
            uint8_t flags = (uint8_t)((is_fav(c->pubkey) ? 1 : 0) | (is_muted(c->pubkey) ? 2 : 0));
            h = fnv(h, &flags, 1);
        }
        if (s_csort == CS_SNR) {
            for (int i = 0; i < s->n_msgs; ++i) {
                const mc_msg_t* m = &s->msgs[i];
                if (m->kind == MC_MSG_DM_IN && MC_IN_HAS_SNR(m->rtt_ms)) {
                    h = fnv(h, &m->id, 4);
                    h = fnv(h, &m->rtt_ms, 4);
                }
            }
        }
        return h;
    }
    return h;
}

/* Redraw meter: logs when a large part of the screen was invalidated. */
static uint32_t s_inv_n, s_inv_big, s_inv_max, s_inv_mw, s_inv_mh;
/* FLICKER_TRACE: per-second presents / dropped frames / invalidated px and
 * which rebuilds ran (debug only, off in normal builds). */
#ifndef FLICKER_TRACE
#define FLICKER_TRACE 0
#endif
#if FLICKER_TRACE
extern "C" uint32_t lvgl_port_dsi_vsync_stats(uint32_t* max_gap_ms);
static uint32_t ft_px, ft_areas0, ft_big_logged, ft_rebuilds, ft_cleans;
#endif
#ifdef UI_STRESS
static bool s_inv_trace;
#endif
static void inv_cb(lv_event_t* e)
{
    const lv_area_t* a = (const lv_area_t*)lv_event_get_param(e);
    if (!a) return;
    uint32_t px = (uint32_t)lv_area_get_size(a);
    s_inv_n++;
    if (px > s_inv_max) {
        s_inv_max = px;
        s_inv_mw = (uint32_t)lv_area_get_width(a);
        s_inv_mh = (uint32_t)lv_area_get_height(a);
    }
    if (px > 600u * 1024u / 3u) s_inv_big++;
#if FLICKER_TRACE
    ft_px += px;
    if (px >= 12000 && ft_big_logged < 12) {
        ft_big_logged++;
        ESP_LOGI("flk", "  inv %ld,%ld %ldx%ld v%d", (long)a->x1, (long)a->y1,
                 (long)lv_area_get_width(a), (long)lv_area_get_height(a), (int)s_view);
    }
#endif
#ifdef UI_STRESS
    if (s_inv_trace && px > 1500) ESP_LOGI("redraw", "  area %ld,%ld %ldx%ld", (long)a->x1, (long)a->y1, (long)lv_area_get_width(a), (long)lv_area_get_height(a));
#endif
}
static void inv_report(void)
{
#if FLICKER_TRACE
    {
        static int64_t l1;
        static uint32_t p0, d0;
        int64_t n1 = esp_timer_get_time();
        if (n1 - l1 >= 1000000) {
            l1 = n1;
            uint32_t p = lcd_present_count(), d = lcd_drop_count();
            static uint32_t vs0;
            uint32_t gap = 0, vs = lvgl_port_dsi_vsync_stats(&gap);
            if (p != p0 || d != d0 || ft_rebuilds || gap > 25)
                ESP_LOGI("flk", "1s v%d idle%d: presents %lu drops %lu areas %lu px %lu rebuild %lu clean %lu vsync %lu maxgap %lums",
                         (int)s_view, (int)idle_up(), (unsigned long)(p - p0), (unsigned long)(d - d0),
                         (unsigned long)(s_inv_n - ft_areas0), (unsigned long)ft_px,
                         (unsigned long)ft_rebuilds, (unsigned long)ft_cleans,
                         (unsigned long)(vs - vs0), (unsigned long)gap);
            p0 = p; d0 = d; vs0 = vs; ft_px = 0; ft_areas0 = s_inv_n; ft_big_logged = 0; ft_rebuilds = ft_cleans = 0;
        }
    }
#endif
    static int64_t last;
    int64_t now = esp_timer_get_time();
    if (now - last < 2000000) return;
    last = now;
    if (s_inv_big) ESP_LOGI("redraw", "2s: %lu areas, %lu large (>1/3 screen), max %lu px (%lux%lu)%s",
                            (unsigned long)s_inv_n, (unsigned long)s_inv_big,
                            (unsigned long)s_inv_max, (unsigned long)s_inv_mw,
                            (unsigned long)s_inv_mh, s_live ? " live" : "");
    s_inv_n = s_inv_big = s_inv_max = s_inv_mw = s_inv_mh = 0;
#if FLICKER_TRACE
    ft_areas0 = 0;
#endif
}

static void badge_apply(lv_obj_t* row, int n)
{
    uint32_t nc = lv_obj_get_child_count(row);
    for (uint32_t i = 0; i < nc; ++i) {
        lv_obj_t* ch = lv_obj_get_child(row, i);
        if (lv_obj_get_user_data(ch) != (void*)(uintptr_t)0xB0) continue;
        if (n <= 0) { lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN); return; }
        char t[8];
        snprintf(t, sizeof(t), "%d", n > 99 ? 99 : n);
        if (lv_obj_get_child_count(ch) > 0) set_lbl(lv_obj_get_child(ch, 0), t);
        lv_obj_remove_flag(ch, LV_OBJ_FLAG_HIDDEN);
        return;
    }
}

static void col_line(lv_obj_t* row, int idx, const char* text)
{
    if (!text || lv_obj_get_child_count(row) < 2) return;
    lv_obj_t* col = lv_obj_get_child(row, 1);
    if ((int)lv_obj_get_child_count(col) <= idx) return;
    set_lbl(lv_obj_get_child(col, idx), text);
}

/* Unread count and the preview, without clearing the list. */
static void quiet_rows(const app_snapshot_t* s)
{
    uint32_t n = lv_obj_get_child_count(s_list);
    for (uint32_t i = 0; i < n; ++i) {
        lv_obj_t* row = lv_obj_get_child(s_list, i);
        uintptr_t ud = (uintptr_t)lv_obj_get_user_data(row);
        if (!ud) continue;
        if (s_view == V_CONTACTS) {
            int ci = (int)ud - 1;
            if (ci < 0 || ci >= s->n_contacts) continue;
            lv_obj_t* col = lv_obj_get_child_count(row) >= 2 ? lv_obj_get_child(row, 1) : nullptr;
            bool split = col && lv_obj_get_child_count(col) >= 3;
            char a[180], b[140];
            contact_row_text(s, ci, split, a, sizeof(a), b, sizeof(b));
            col_line(row, 1, a);
            if (split) col_line(row, 2, b);
            badge_apply(row, unread_dm(s, ci));
        } else if (s_view == V_CHANNELS) {
            int c = (int)ud - 1;
            if (c < 0 || c >= MC_MAX_CHANNELS || !s->channels[c].present) continue;
            char kind[48], prev[80], one[80];
            channel_texts(s, (uint8_t)c, kind, sizeof(kind), prev, sizeof(prev), one, sizeof(one));
            (void)kind;
            lv_obj_t* col = lv_obj_get_child_count(row) >= 2 ? lv_obj_get_child(row, 1) : nullptr;
            if (col && lv_obj_get_child_count(col) >= 3) col_line(row, 2, prev);
            else col_line(row, 1, one);
            badge_apply(row, unread_ch(s, (uint8_t)c));
        }
    }
}

/* A burst of adverts used to rebuild Contacts or Channels on every tick.
 * User actions (force) still rebuild at once. Radio-driven changes wait out
 * this gap, and the badges update in place meanwhile. */
static int64_t s_list_hold;
static bool s_list_due;

static void rebuild(const app_snapshot_t* s, bool force)
{
#if FLICKER_TRACE
    ft_rebuilds++;
#endif
    /* The map lays out only after the rows are gone. Deleting them all in
     * this call, together with that layout, is what rebooted on a tab change. */
    if (s_list_drop && s_list && lv_obj_get_child_count(s_list) > 0) {
        s_dirty = true;
        return;
    }
    count_unread(s);
    if (s_view == V_MAP || s_view == V_FIND || s_view == V_TRACER || s_view == V_LIVE || s_view == V_COMPASS) {
        contacts_fill_stop();
        s_list_due = false;
        if (s_list && lv_obj_get_child_count(s_list) > 0) {
            list_drop_arm();
            if (s_list_drop) {
                s_dirty = true;
                return;
            }
        }
        update_chrome(s);
        map_update(s);
        return;
    }
    update_chrome(s);
    map_update(s);
    static uint32_t last_sig;
    uint32_t sig = view_sig(s);
    if (!force && sig == last_sig) {
        s_list_due = false;
        if (s_view == V_CONTACTS || s_view == V_CHANNELS) quiet_rows(s);
        return;
    }
    bool heavy = s_view == V_CONTACTS || s_view == V_CHANNELS;
    if (!force && heavy && esp_timer_get_time() < s_list_hold) {
        s_list_due = true;
        quiet_rows(s);
        return;
    }
    s_list_due = false;
    if (heavy) s_list_hold = esp_timer_get_time() + 700000;
    last_sig = sig;
    if (!force && s_view == V_CHAT && chat_incremental(s)) return;
    s_chat_built = false;
    if (s_view != V_CONTACTS) contacts_fill_stop();
    /* Keep the device page where it was when a setting there redraws it.
     * Expand and collapse keep the contacts and channels place too. */
    static int last_built = -1;
    bool keep = s_view == V_DEVICE || s_view == V_SETTINGS || s_view == V_CHANNELS;
    int32_t keep_y = (keep && last_built == s_view) ? lv_obj_get_scroll_y(s_list) : 0;
    if (s_view == V_CONTACTS && last_built == s_view) s_cord_keep_y = lv_obj_get_scroll_y(s_list);
    else if (s_view == V_CONTACTS) s_cord_keep_y = 0;
    last_built = s_view;
#if FLICKER_TRACE
    ft_cleans++;
    ESP_LOGI("flk", "full rebuild v%d force%d", (int)s_view, (int)force);
#endif
    lv_obj_clean(s_list);
    switch (s_view) {
    case V_CONTACTS: view_contacts(s); break;
    case V_CHANNELS: view_channels(s); break;
    case V_MAP: view_map(s); break;
    case V_TRACER: break;
    case V_LIVE: break;
    case V_COMPASS: break;
    case V_GPS: view_gps(s); break;
    case V_HOME: view_home(s); break;
    case V_CHAT: view_chat(s); break;
    case V_PAGE: view_page(s); break;
    case V_SETTINGS: view_settings(s); break;
    default: view_device(s); break;
    }
    if (!(s_view == V_CONTACTS && s_cord_on) && keep_y > 0 && !s_st_jumped) {
        lv_obj_update_layout(s_list);
        lv_obj_scroll_to_y(s_list, keep_y, LV_ANIM_OFF);
    }
    if (!s_cord_on) s_cord_keep_y = 0;
    s_st_jumped = false;
}

#ifdef UI_STRESS
void map_stress_step(void);
static void stress_cb(lv_timer_t*)
{ /* authorised test: 2 short DMs to Geelie only, with redraw tracing */
    static int sent;
    static int64_t next = 35000;
    int64_t t = esp_timer_get_time() / 1000;
    if (sent >= 2 || t < next) return;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int gi = -1;
    for (int i = 0; i < snap.n_contacts; ++i) if (strcmp(snap.contacts[i].name, "Geelie") == 0) { gi = i; break; }
    if (gi < 0) { if (t > 60000) sent = 2; return; }
    if (s_view != V_CHAT) { open_dm(gi); next = t + 3000; return; }
    s_inv_trace = true;
    char txt[32];
    snprintf(txt, sizeof(txt), "flicker test %d", sent + 1);
    ESP_LOGI("stress", "REAL DM to Geelie: '%s'", txt);
    lv_textarea_set_text(s_compose, txt);
    send_cb(nullptr);
    sent++;
    next = t + 20000;
}
#endif

#include "ui_selftest.inc" /* compiled only with UI_SELFTEST */

#ifdef UI_HAS_MBUS
/* ABOUT label (set_lbl only when the text changes) and a map pin move,
 * at most once a second. No gen bump, no list rebuild. */
static void m5_gps_ui_tick(const app_snapshot_t* s)
{
    static int64_t last;
    static int32_t last_la, last_lo;
    static bool last_fix;
    int64_t now = esp_timer_get_time();
    if (now - last < 1000000) return;
    last = now;
    if (s_view == V_SETTINGS && s_st_gps_lbl) {
        char t[64];
        m5_gps_status_line(t, sizeof(t));
        set_lbl(s_st_gps_lbl, t);
    }
    if (s_view == V_GPS) gps_page_paint(s);
    if (!s) return;
    bool fix = s->self.tel_gps && (s->self.tel_lat_e6 || s->self.tel_lon_e6);
    bool moved = fix != last_fix || (fix && (s->self.tel_lat_e6 != last_la || s->self.tel_lon_e6 != last_lo));
    last_fix = fix;
    if (fix) { last_la = s->self.tel_lat_e6; last_lo = s->self.tel_lon_e6; }
    if (!moved) return;
    if (s_view == V_MAP || s_view == V_LIVE || s_view == V_FIND || s_view == V_TRACER
        || s_view == V_GPS || s_view == V_COMPASS || idle_up())
        map_update(s);
}
#endif

static void tick_cb(lv_timer_t*)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    route_resolve_stack_probe(&snap);
    fm_tick(&snap);      /* Find My: beacons, sharing, requests (wants the raw advert positions) */
    telpos_apply(&snap); /* telemetry positions move map pins */
    heading_feed(&snap);
    gps_fast_tick(&snap);
#ifdef UI_HAS_MBUS
    m5_gps_ui_tick(&snap);
#endif
    gps_advert_tick();
#ifdef UI_HAS_MBUS
    wz_first_boot_tick();
#endif
    compass_tick(&snap);
    map_tracer_tick(&snap); /* packet tracer: age the window, name hops, refresh ~2 s */
    /* Open the device page on its own until the radio is up, like the app's connect screen. */
    if (s_auto_device && !idle_up()) {
        int want = online(&snap) ? V_HOME : V_DEVICE;
#ifdef UI_HAS_MBUS
        /* Serial radio configured: stay on the main screen while it answers; the connect screen only
         * comes up if it has not answered within 15 s of boot. */
        if (want == V_DEVICE && radio_if_is_wired(ble_transport_radio_if()) && esp_timer_get_time() < 15000000) want = s_view;
#endif
        if (s_view != want) { s_view = want; s_dirty = true; }
        if (online(&snap) && snap.stage == CONN_ONLINE) s_auto_device = false;
    }
    inv_report();
    dim_tick(&snap);
    { /* internal RAM watch: running it dry aborts the chip (mutex/semaphore create fails) */
        static int64_t s_heap_log_us;
        int64_t now_us = esp_timer_get_time();
        if (now_us - s_heap_log_us > 15000000) {
            s_heap_log_us = now_us;
            ESP_LOGI("heap", "internal free %u KB, min %u KB, largest %u KB",
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                     (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
                     (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
        }
    }
    page_tick();
    ui_lazy_discover_tick();
    if (s_seen_dirty && esp_timer_get_time() - s_seen_saved_us > 5000000) prefs_save();
    if (s_list_due && esp_timer_get_time() >= s_list_hold) s_dirty = true;
    if (snap.gen != s_gen || s_dirty) {
        s_gen = snap.gen;
        bool force = s_dirty;
        s_dirty = false;
        rebuild(&snap, force);
    } else {
        update_chrome(&snap);
    }
    if (snap.stage == CONN_ENTER_PIN) show_pin(true, false);
#ifdef UI_SELFTEST
    st_poll();
#endif
}

/* ---------- construction ---------- */

static void dots(lv_obj_t* b, uint32_t col)
{
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(b, 5, 0);
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* d = box(b, col);
        lv_obj_set_size(d, 7, 7);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
    }
}
static void chat_menu_cb(lv_event_t*)
{
    if (s_view != V_CHAT) return;
    if (s_dm != -1) {
        app_snapshot_t& snap = *snapbuf();
        app_state_snapshot(&snap);
        int i = find_contact(&snap, s_dm_key);
        if (i >= 0) contact_menu(i);
    } else channel_menu(s_channel);
}

static lv_obj_t* icon_btn(lv_obj_t* parent, const char* sym, lv_event_cb_t cb)
{
    lv_obj_t* b = make_btn(parent, sym, M_BAR_BTN, M_BAR_BTN, C_NAVY, C_NAVY_TX, cb, nullptr, FONT_BAR_ICON);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_NAVY_PRESS), LV_STATE_PRESSED);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    return b;
}

static void build_appbar(lv_obj_t* scr)
{
    s_appbar = box(scr, C_NAVY);
    lv_obj_set_size(s_appbar, LV_PCT(100), M_APPBAR_H);
    lv_obj_set_flex_flow(s_appbar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_appbar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(s_appbar, 10, 0);
    s_back = icon_btn(s_appbar, LV_SYMBOL_LEFT, back_cb);
    lv_obj_t* col = box(s_appbar, C_NAVY);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    /* Width 0 + grow: the column takes the space left of the icons. A content
     * width here loops with the dot-mode labels (each sizes the other) and
     * layout runs to its pass limit on every refresh. */
    lv_obj_set_width(col, 0);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_style_min_width(col, 0, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_left(col, 8, 0);
    s_title = label(col, "MeshCore", FONT_BAR_TITLE, C_NAVY_TX);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_title, LV_PCT(100));
    lv_obj_set_style_min_width(s_title, 0, 0);
    s_sub = label(col, "Starting...", FONT_BAR_SUB, C_NAVY_SUB);
    lv_label_set_long_mode(s_sub, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_sub, LV_PCT(100));
    lv_obj_set_style_min_width(s_sub, 0, 0);
    s_actions = box(s_appbar, C_NAVY);
    lv_obj_set_size(s_actions, LV_SIZE_CONTENT, M_BAR_BTN);
    lv_obj_set_flex_flow(s_actions, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_actions, 6, 0);
    /* Sort, filter, group and Advertise are footer icons now (ui_nav.inc) */
    s_chat_kebab = icon_btn(s_appbar, "", chat_menu_cb);
    lv_obj_set_style_pad_all(s_chat_kebab, 0, 0); /* the three dots fit inside the round button */
    lv_obj_delete(lv_obj_get_child(s_chat_kebab, 0)); /* the empty caption would push the dots down */
    dots(s_chat_kebab, C_NAVY_TX);
    lv_obj_add_flag(s_chat_kebab, LV_OBJ_FLAG_HIDDEN);
}

#include "ui_nav.inc" /* footer and main menu */

static void build_pin(lv_obj_t* scr)
{
    s_pin_box = box(scr, C_BG);
    lv_obj_set_size(s_pin_box, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_pin_box, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_pos(s_pin_box, 0, 0);
    /* portrait: one column; landscape: text + Pair/Cancel on the left, keypad on the right (fits the height) */
    lv_obj_set_flex_flow(s_pin_box, M_LANDSCAPE ? LV_FLEX_FLOW_ROW : LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_pin_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_pin_box, 14, 0);
    lv_obj_set_style_pad_column(s_pin_box, 48, 0);
    lv_obj_t* info = s_pin_box;
    if (M_LANDSCAPE) {
        info = box(s_pin_box, C_BG);
        lv_obj_set_size(info, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(info, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(info, 14, 0);
    }
    label(info, LV_SYMBOL_BLUETOOTH, &lv_font_montserrat_48, C_BLUE);
    label(info, "Enter Bluetooth PIN", FONT_TITLE, C_INK);
    label(info, "Shown on your radio's screen", FONT_META, C_MID);
    s_pin_lbl = label(info, "------", &lv_font_montserrat_44, C_NAVY);
    lv_obj_set_style_text_letter_space(s_pin_lbl, 8, 0);
    const char* keys[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "C", "0", "<" };
    const char* labels[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "Clear", "0", LV_SYMBOL_BACKSPACE };
    lv_obj_t* grid = box(s_pin_box, C_BG);
    lv_obj_set_size(grid, 480, 4 * 88 + 3 * 12);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(grid, 12, 0);
    lv_obj_set_style_pad_row(grid, 12, 0);
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    for (int i = 0; i < 12; ++i)
        make_btn(grid, labels[i], 148, 88, C_SURF, C_INK, pin_key_cb, (void*)keys[i], FONT_TITLE);
    s_pin_ok = make_btn(info, "Pair", 480, 80, C_KBD, 0xFFFFFF, pin_key_cb, (void*)"G", FONT_ROW);
    make_btn(info, "Cancel", 480, 72, C_BG, C_BLUE, pin_key_cb, (void*)"X", FONT_ROW);
    set_digits("");
    lv_obj_add_flag(s_pin_box, LV_OBJ_FLAG_HIDDEN);
}

static void form_delete_cb(lv_event_t*);

static lv_obj_t* form_ta(lv_obj_t* parent, const char* ph, int maxlen)
{
    lv_obj_t* t = lv_textarea_create(parent);
    lv_obj_set_size(t, 568, 72);
    lv_textarea_set_one_line(t, true);
    lv_textarea_set_max_length(t, maxlen);
    lv_textarea_set_placeholder_text(t, ph);
    lv_obj_set_style_text_font(t, FONT_ROW, 0);
    lv_obj_set_style_border_color(t, lv_color_hex(C_BLUE), LV_STATE_FOCUSED);
    lv_obj_add_event_cb(t, form_focus_cb, LV_EVENT_CLICKED, nullptr);
    return t;
}

static void build_add(lv_obj_t* scr)
{
    s_add_box = box(scr, C_BG);
    lv_obj_set_size(s_add_box, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_add_box, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_pos(s_add_box, 0, 0);
    lv_obj_set_flex_flow(s_add_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_add_box, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_add_box, 10, 0);
    s_form_title = label(s_add_box, "Add Channel", FONT_TITLE, C_INK);
    lv_obj_t* seg = box(s_add_box, C_BG);
    lv_obj_set_size(seg, 568, 72);
    lv_obj_set_flex_flow(seg, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(seg, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    static const char* segs[] = { "Public", "Hashtag", "Private" };
    for (int i = 0; i < 3; ++i) {
        s_form_seg[i] = make_btn(seg, segs[i], 184, 68, C_SURF, C_INK, form_seg_cb, (void*)(intptr_t)i, FONT_BODY);
        lv_obj_set_style_radius(s_form_seg[i], 26, 0);
    }
    s_form_name = form_ta(s_add_box, "#channel-name", 31);
    lv_obj_add_event_cb(s_form_name, byte_limit_cb, LV_EVENT_INSERT, nullptr);
    lv_obj_add_event_cb(s_form_name, form_name_changed_cb, LV_EVENT_VALUE_CHANGED, nullptr);
    s_form_keyrow = box(s_add_box, C_BG);
    lv_obj_set_size(s_form_keyrow, 568, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_form_keyrow, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_form_keyrow, 8, 0);
    s_form_key = lv_textarea_create(s_form_keyrow);
    lv_obj_set_size(s_form_key, 568, 72);
    lv_textarea_set_one_line(s_form_key, true);
    lv_textarea_set_max_length(s_form_key, 32);
    lv_textarea_set_placeholder_text(s_form_key, "Secret key (hex)");
    lv_obj_set_style_text_font(s_form_key, FONT_BODY, 0);
    lv_obj_add_event_cb(s_form_key, form_focus_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* gen = make_btn(s_form_keyrow, LV_SYMBOL_SHUFFLE "  Generate key", 320, 72, C_SURF, C_BLUE, form_gen_cb, nullptr);
    lv_obj_set_style_radius(gen, 24, 0);
    s_form_keyinfo = label(s_add_box, " ", FONT_META, C_MID);
    lv_obj_set_width(s_form_keyinfo, 568);
    lv_label_set_long_mode(s_form_keyinfo, LV_LABEL_LONG_WRAP);
    s_add_msg = label(s_add_box, " ", FONT_META, C_RED);
    lv_obj_t* row = box(s_add_box, C_BG);
    lv_obj_set_size(row, 568, 88);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    make_btn(row, "Cancel", 180, 72, C_SURF, C_INK, add_cancel_cb, nullptr, FONT_ROW);
    s_form_del = make_btn(row, "Delete", 180, 72, C_SURF, C_RED, form_delete_cb, nullptr, FONT_ROW);
    make_btn(row, "Save", 180, 72, C_BLUE, 0xFFFFFF, add_ok_cb, nullptr, FONT_ROW);
    if (!kbd_present()) {
        lv_obj_t* kb = box(s_add_box, C_KBD);
        lv_obj_set_size(kb, LV_PCT(100), LV_SIZE_CONTENT);
        build_keyboard(kb);
    }
    s_add_ta = s_form_name;
    lv_obj_add_flag(s_add_box, LV_OBJ_FLAG_HIDDEN);
}

static void compose_cb(lv_event_t*) { show_kb(s_compose); }

static void map_open_chat(int idx) { open_contact(idx); }

/* Floating tab buttons on the full-screen map (top left). */
static lv_obj_t* s_map_badge[2];
static lv_obj_t* map_fab(lv_obj_t* parent, const char* sym, lv_event_cb_t cb, void* ud)
{
    lv_obj_t* b = make_btn(parent, sym, 64, 64, C_BG, C_INK, cb, ud, FONT_BAR_ICON);
    lv_obj_set_style_radius(b, 14, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_90, 0);
    lv_obj_set_style_shadow_width(b, 10, 0);
    lv_obj_set_style_shadow_opa(b, LV_OPA_30, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_SURF), LV_STATE_PRESSED);
    return b;
}
__attribute__((unused)) static void build_map_nav(lv_obj_t* map) /* the map's floating tab buttons: the footer replaces them */
{
    lv_obj_t* bar = box(map, C_BG);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(bar, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(bar, 12, 0);
    lv_obj_set_style_pad_all(bar, 4, 0);
    lv_obj_align(bar, LV_ALIGN_TOP_LEFT, 12, 12);
    lv_obj_t* c = map_fab(bar, LV_SYMBOL_HOME, nav_cb, (void*)(intptr_t)V_CONTACTS);
    lv_obj_t* h = map_fab(bar, LV_SYMBOL_WIFI, nav_cb, (void*)(intptr_t)V_CHANNELS);
    lv_obj_t* fmf = map_fab(bar, FMI_MYLOC, nav_cb, (void*)(intptr_t)V_FIND);
    lv_obj_set_style_text_font(lv_obj_get_child(fmf, 0), &FM_ICON_FONT_SYM, 0);
    map_fab(bar, LV_SYMBOL_SETTINGS, settings_cb, nullptr);
    lv_obj_t* lf = map_fab(bar, "", nullptr, nullptr); /* the footer lock is hidden on the map */
    lv_obj_center(lk_icon(lf, 30, C_INK));
    lv_obj_add_event_cb(lf, lk_nav_cb, LV_EVENT_ALL, nullptr);
    lv_obj_t* bs[2] = { c, h };
    for (int i = 0; i < 2; ++i) {
        lv_obj_t* bd = box(bs[i], C_RED);
        lv_obj_add_flag(bd, LV_OBJ_FLAG_FLOATING);
        lv_obj_set_size(bd, 36, 28);
        lv_obj_set_style_radius(bd, 10, 0);
        lv_obj_align(bd, LV_ALIGN_TOP_RIGHT, 12, -10);
        lv_obj_center(label(bd, "0", FONT_BADGE, 0xFFFFFF));
        lv_obj_add_flag(bd, LV_OBJ_FLAG_HIDDEN);
        s_map_badge[i] = bd;
    }
    lv_obj_remove_flag(bs[0], LV_OBJ_FLAG_SCROLLABLE); /* the badge pokes out of the corner */
    lv_obj_remove_flag(bs[1], LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(bs[0], LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_add_flag(bs[1], LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
}
static void map_nav_badges(void)
{
    for (int i = 0; i < 2; ++i) {
        if (!s_map_badge[i]) continue;
        int n = i == 0 ? s_unread_dm_total : s_unread_ch_total;
        if (n > 0) {
            char t[8];
            snprintf(t, sizeof(t), "%d", n > 99 ? 99 : n);
            set_lbl(lv_obj_get_child(s_map_badge[i], 0), t);
            lv_obj_remove_flag(s_map_badge[i], LV_OBJ_FLAG_HIDDEN);
        } else lv_obj_add_flag(s_map_badge[i], LV_OBJ_FLAG_HIDDEN);
    }
}

void ui_start(void)
{
    setenv("TZ", "GMT0BST,M3.5.0/1,M10.5.0", 1); /* UK time for bubbles */
    tzset();
    prefs_load();
    lk_load();
    mute_load();
    dim_load();
    idle_load();
    if (!lvgl_port_lock(1000)) return;
    theme_init(); /* palette + LVGL base theme before any widget exists */
    emoji_init();
    lv_obj_t* scr = lv_screen_active();
    lv_display_add_event_cb(lv_display_get_default(), inv_cb, LV_EVENT_INVALIDATE_AREA, nullptr);
    plain(scr, C_BG);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);

    build_hud(scr);
    build_appbar(scr);

    s_search_wrap = box(scr, C_BG);
    lv_obj_set_size(s_search_wrap, LV_PCT(100), 100);
    lv_obj_set_style_pad_hor(s_search_wrap, 16, 0);
    lv_obj_set_style_pad_ver(s_search_wrap, 10, 0);
    s_search = lv_textarea_create(s_search_wrap);
    lv_obj_set_size(s_search, LV_PCT(100), 72);
    lv_textarea_set_one_line(s_search, true);
    lv_obj_set_style_bg_color(s_search, lv_color_hex(C_SURF), 0);
    lv_obj_set_style_border_width(s_search, 0, 0);
    lv_obj_set_style_radius(s_search, 28, 0);
    lv_obj_set_style_pad_left(s_search, 20, 0);
    lv_obj_set_style_text_font(s_search, FONT_BODY, 0);
    lv_textarea_set_placeholder_text(s_search, "Search Contacts...");
    lv_obj_add_event_cb(s_search, search_focus_cb, LV_EVENT_CLICKED, nullptr);

    st_tabs_build(scr); /* Settings tabs: fixed under the app bar, hidden elsewhere */

    s_list = lv_obj_create(scr);
    plain(s_list, C_BG);
    lv_obj_set_width(s_list, LV_PCT(100));
    lv_obj_set_flex_grow(s_list, 1);
    lv_obj_add_event_cb(s_list, list_kb_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(s_list, list_kb_cb, LV_EVENT_SCROLL_BEGIN, nullptr);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_list, 0, 0);
    lv_obj_set_style_pad_hor(s_list, 16, 0);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    /* The theme restyles the scrollbar while LV_STATE_SCROLLED is set; that
     * state flip re-renders the whole list (twice per scroll). Use a static
     * scrollbar style instead so a scroll is one redraw. */
    lv_obj_remove_style(s_list, nullptr, (lv_style_selector_t)LV_PART_SCROLLBAR | (lv_style_selector_t)LV_STATE_ANY);
    lv_obj_set_style_bg_color(s_list, lv_color_hex(C_DIM), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_40, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_list, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(s_list, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(s_list, 3, LV_PART_SCROLLBAR);

    s_map = box(scr, C_BG);
    lv_obj_set_width(s_map, LV_PCT(100));
    lv_obj_set_flex_grow(s_map, 1);
    lv_obj_add_flag(s_map, LV_OBJ_FLAG_HIDDEN);
    map_init(s_map, map_open_chat);
    map_set_big_labels(s_map_big);
    map_set_more_cb(map_more);
    wifi_ui_init();
    build_findmy(scr);
    msg_store_start();
    route_cache_start();

    s_input = box(scr, C_BG);
    lv_obj_set_size(s_input, LV_PCT(100), 120);
    lv_obj_set_style_border_side(s_input, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(s_input, 1, 0);
    lv_obj_set_style_border_color(s_input, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_pad_hor(s_input, 16, 0);
    lv_obj_set_style_pad_top(s_input, 8, 0);
    lv_obj_set_flex_flow(s_input, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_input, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(s_input, 12, 0);
    s_compose = lv_textarea_create(s_input);
    lv_obj_add_event_cb(s_compose, byte_limit_cb, LV_EVENT_INSERT, nullptr);
    lv_obj_set_size(s_compose, 100, 72);
    lv_obj_set_flex_grow(s_compose, 1); /* full width in any orientation */
    lv_textarea_set_one_line(s_compose, true);
    lv_textarea_set_max_length(s_compose, MC_MAX_TEXT);
    lv_textarea_set_placeholder_text(s_compose, "Send a message...");
    lv_obj_set_style_text_font(s_compose, FONT_BODY, 0);
    lv_obj_set_style_border_color(s_compose, lv_color_hex(C_BLUE), 0);
    lv_obj_set_style_radius(s_compose, 8, 0);
    lv_obj_add_event_cb(s_compose, compose_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(s_compose, compose_paste_cb, LV_EVENT_LONG_PRESSED, nullptr);
    lv_obj_t* send = make_btn(s_input, LV_SYMBOL_RIGHT, 88, 72, C_BG, C_BLUE, send_cb, nullptr, &lv_font_montserrat_48);
    (void)send;
    s_counter = label(s_input, "0/160", FONT_SMALL, C_DIM);
    lv_obj_add_flag(s_counter, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_set_pos(s_counter, 6, 62);
    update_counter();

    s_kb = box(scr, C_KBD);
    lv_obj_set_size(s_kb, LV_PCT(100), LV_SIZE_CONTENT);
    s_kb_hide_key = true;
    build_keyboard(s_kb);
    s_kb_hide_key = false;

    build_nav(scr);
    build_pin(scr);
    build_add(scr);
    build_gf(scr);
    lv_timer_create(tick_cb, 300, nullptr);
    s_fill_tm = lv_timer_create(contacts_fill_cb, 20, nullptr);
    lv_timer_pause(s_fill_tm);
#ifdef UI_STRESS
    lv_timer_create(stress_cb, 150, nullptr);
#endif
    lvgl_port_unlock();
}

/* STRING mode delivers one token per event: a single character (often
 * NUL-padded, so 'a' arrives as len=2 "a\0"), or a named word for a
 * special key ("backspace", "enter", ...). Classify on the trimmed token
 * rather than byte-by-byte, or the letters of a key name get typed. */
enum kbd_action { KBD_NONE, KBD_TEXT, KBD_BACKSPACE, KBD_SUBMIT };

static kbd_action kbd_classify(const char* str, unsigned char len, char* text_out)
{
    text_out[0] = 0;
    size_t eff = strnlen(str, len);
    if (eff == 0) return KBD_NONE;
    if (eff == 1) {
        char c = str[0];
        if (c == '\b' || c == 0x7f) return KBD_BACKSPACE;
        if (c == '\n' || c == '\r') return KBD_SUBMIT;
        if ((unsigned char)c >= 0x20) { text_out[0] = c; text_out[1] = 0; return KBD_TEXT; }
        return KBD_NONE;
    }
    char name[16];
    size_t n = eff < sizeof(name) - 1 ? eff : sizeof(name) - 1;
    for (size_t i = 0; i < n; i++) name[i] = (char)tolower((unsigned char)str[i]);
    name[n] = 0;
    if (!strcmp(name, "backspace") || !strcmp(name, "bksp") || !strcmp(name, "bs") ||
        !strcmp(name, "delete") || !strcmp(name, "del"))
        return KBD_BACKSPACE;
    if (!strcmp(name, "enter") || !strcmp(name, "return") || !strcmp(name, "ent"))
        return KBD_SUBMIT;
    if (!strcmp(name, "space")) { text_out[0] = ' '; text_out[1] = 0; return KBD_TEXT; }
    return KBD_NONE;
}

void ui_kbd_feed(const char* str, unsigned char len, unsigned char modifier)
{
    if (!str || len == 0) return;
    if (!lvgl_port_lock(100)) return;
    /* Any key is activity. While dimmed, the key only wakes the screen. */
    lv_display_trigger_activity(nullptr);
    if (s_lk_blank) { lk_wake_key(); lvgl_port_unlock(); return; }
    /* Live View / screensaver compose must keep receiving keys. idle_up()
     * used to mean "key only wakes", which dropped every character, and
     * screen_wake() would dismiss the saver under the overlay. */
    bool typing = s_compose_overlay || s_kbd_target;
    if (!typing && (s_dimmed || idle_up())) { screen_wake(false); lvgl_port_unlock(); return; }
    if (typing && s_dimmed) {
        s_dimmed = false;
        backlight_fade_to(1000, 120);
    }
    if (modifier == 1 || modifier == 4 || modifier == 5) { lvgl_port_unlock(); return; }

    char text[2];
    kbd_action act = kbd_classify(str, len, text);
    if (s_lk_on) { /* locked: only the PIN (never logged) */
        lk_kbd(act == KBD_TEXT ? text[0] : 0, act == KBD_BACKSPACE, act == KBD_SUBMIT);
        lvgl_port_unlock();
        return;
    }
    if (act == KBD_NONE) { lvgl_port_unlock(); return; }
    bool pin = s_pin_box && !lv_obj_has_flag(s_pin_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t* ta = kb_target();
    if (!ta) {
        if (s_compose_overlay) ta = s_compose;
        else if (s_view == V_CHAT || page_input()) ta = s_compose;
        else if (s_view == V_CONTACTS) ta = s_search;
    }
    if (pin) {
        if (act == KBD_BACKSPACE) pin_key_cb_digit('<');
        else if (act == KBD_SUBMIT) pin_key_cb_digit('G');
        else if (act == KBD_TEXT && text[0] >= '0' && text[0] <= '9') pin_key_cb_digit(text[0]);
    } else if (ta) {
        if (act == KBD_BACKSPACE) apply_key(ta, "DEL");
        else if (act == KBD_SUBMIT) apply_key(ta, "ENTER");
        else if (act == KBD_TEXT) {
            lv_textarea_add_text(ta, text);
            if (ta == s_compose) update_counter();
            if (ta == s_search) mark();
        }
    }
    lvgl_port_unlock();
}

static void pin_key_cb_digit(char c)
{
    size_t n = strlen(s_digits);
    if (c == '<') {
        if (n) s_digits[n - 1] = 0;
        set_digits(s_digits);
    } else if (c == 'G') {
        pin_accept();
    } else if (n < 6 && c >= '0' && c <= '9') {
        s_digits[n] = c;
        s_digits[n + 1] = 0;
        set_digits(s_digits);
    }
}
