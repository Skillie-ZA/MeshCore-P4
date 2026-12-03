// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
#include "app_state.h"
#include "esp_timer.h"
#ifdef UI_HAS_MBUS
#include "m5_gps.h"
#endif

#include <string.h>
#include <strings.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_random.h"

static SemaphoreHandle_t s_mu;
/* ~40 KB with 350 contacts: lives in PSRAM. */
static app_snapshot_t*   s_stp;
#define s_st (*s_stp)

static void lock(void)   { xSemaphoreTake(s_mu, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mu); }

static void copy_str(char* dst, uint32_t n, const char* src)
{
    if (!src) src = "";
    uint32_t i = 0;
    for (; i + 1 < n && src[i]; ++i) dst[i] = src[i];
    dst[i] = 0;
}

#define MC_MAX_DISCOVERED 32
typedef struct { contact_t c; uint32_t seq; bool used; } disc_ent_t;
static disc_ent_t* s_disc;
static uint32_t    s_disc_seq;

#ifdef UI_HAS_MBUS
static bool    s_loc_fix;
static int32_t s_loc_lat, s_loc_lon, s_loc_alt;
static int64_t s_loc_us;

void app_state_set_local_gps(bool fix, int32_t lat_e6, int32_t lon_e6, int32_t alt_cm)
{
    lock();
    s_loc_fix = fix;
    if (fix) {
        s_loc_lat = lat_e6;
        s_loc_lon = lon_e6;
        s_loc_alt = alt_cm;
    }
    s_loc_us = esp_timer_get_time();
    unlock();
}

static void overlay_local_gps(self_info_t* self)
{
    if (!self) return;
    int src = m5_gps_source();
    if (src == M5_GPS_SRC_COMPANION) return;
    bool local_ok = s_loc_fix && !(s_loc_us && esp_timer_get_time() - s_loc_us > 5000000);
    if (src == M5_GPS_SRC_LOCAL && !local_ok) {
        /* Local only: do not fall through to companion telemetry. */
        self->tel_gps = false;
        self->tel_lat_e6 = 0;
        self->tel_lon_e6 = 0;
        self->tel_alt_cm = 0;
        return;
    }
    if (!local_ok) return;
    self->tel_have = true;
    self->tel_gps = true;
    self->tel_lat_e6 = s_loc_lat;
    self->tel_lon_e6 = s_loc_lon;
    self->tel_alt_cm = s_loc_alt;
    /* Stamp the reading time (same base as the radio's telemetry): Find My sharing and the compass
     * age check treat a reading without a fresh stamp as stale. */
    self->tel_up_s = (uint32_t)(s_loc_us / 1000000);
}
#endif

void app_state_drop_discovered(const uint8_t key[32]);

void app_state_init(void)
{
    s_mu = xSemaphoreCreateMutex();
    s_stp = (app_snapshot_t*)heap_caps_calloc(1, sizeof(app_snapshot_t), MALLOC_CAP_SPIRAM);
    s_disc = (disc_ent_t*)heap_caps_calloc(MC_MAX_DISCOVERED, sizeof(disc_ent_t), MALLOC_CAP_SPIRAM);
    memset(&s_st, 0, sizeof(s_st));
    s_st.self.gps = -1;
    s_st.stage = CONN_BOOT;
    copy_str(s_st.detail, sizeof(s_st.detail), "BOOT");
    s_st.self.max_channels = 1;
}

void app_state_set_conn(int stage, const char* detail)
{
    if (!detail) detail = "";
    lock();
    /* An empty sync calls this every 4 s with the same text. A generation
     * bump there rebuilds the screen and the JC paints that as blue bands. */
    if (s_st.stage == stage && strcmp(s_st.detail, detail) == 0) {
        unlock();
        return;
    }
    s_st.stage = stage;
    copy_str(s_st.detail, sizeof(s_st.detail), detail);
    s_st.gen++;
    unlock();
}

void app_state_clear_scan(void)
{
    lock();
    s_st.n_scan = 0;
    s_st.gen++;
    unlock();
}

/* "MeshCore" is the placeholder for an advert that has the UART service
 * and no name. The scan response of the same radio carries MeshCore-<node>. */
static bool scan_name_better(const char* incoming, const char* have)
{
    if (!have || !have[0]) return true;
    if (strcmp(incoming, "MeshCore") == 0 && strcmp(have, "MeshCore") != 0) return false;
    if (strcmp(have, "MeshCore") == 0 && strcmp(incoming, "MeshCore") != 0) return true;
    return strcmp(incoming, have) != 0 && strlen(incoming) > strlen(have);
}

void app_state_add_scan(const scan_item_t* item)
{
    if (!item || item->name[0] == 0) return;
    lock();
    for (uint16_t i = 0; i < s_st.n_scan; ++i) {
        if (memcmp(s_st.scan[i].addr, item->addr, 6) == 0 &&
            s_st.scan[i].addr_type == item->addr_type) {
            s_st.scan[i].rssi = item->rssi;
            if (scan_name_better(item->name, s_st.scan[i].name)) {
                copy_str(s_st.scan[i].name, sizeof(s_st.scan[i].name), item->name);
                s_st.gen++;
            }
            unlock();
            return;
        }
    }
    if (s_st.n_scan < MC_MAX_SCAN) {
        s_st.scan[s_st.n_scan++] = *item;
        s_st.gen++;
    }
    unlock();
}

/* Contact re-sync is mark-and-sweep: the list stays intact while the radio
 * re-sends it, and only contacts missing at CONTACTS_END are dropped.
 * The UI copies this state on its own thread, so a generation bump per contact
 * redraws the whole screen for every advert. One bump at the end of a sync,
 * and none at all when the record did not change. */
static bool s_csync;
static bool s_csync_chg;
static bool s_cseen[MC_MAX_CONTACTS];

static bool contact_diff(const contact_t* a, const contact_t* b)
{
    return a->type != b->type || a->path_len != b->path_len || a->last_advert != b->last_advert
        || a->lat_e6 != b->lat_e6 || a->lon_e6 != b->lon_e6 || a->flags != b->flags
        || a->hash_sz != b->hash_sz
        || memcmp(a->name, b->name, sizeof(a->name)) != 0
        || memcmp(a->path, b->path, sizeof(a->path)) != 0;
}

void app_state_clear_contacts(void)
{
    lock();
    s_csync = true;
    s_csync_chg = false;
    memset(s_cseen, 0, sizeof(s_cseen));
    unlock();
}

void app_state_end_contacts(void)
{
    lock();
    if (s_csync) {
        uint16_t w = 0;
        for (uint16_t i = 0; i < s_st.n_contacts; ++i)
            if (s_cseen[i]) s_st.contacts[w++] = s_st.contacts[i];
        if (w != s_st.n_contacts || s_csync_chg) s_st.gen++;
        s_st.n_contacts = w;
        s_csync = false;
        s_csync_chg = false;
    }
    unlock();
}

void app_state_upsert_contact(const contact_t* c)
{
    if (!c) return;
    lock();
    for (uint16_t i = 0; i < s_st.n_contacts; ++i) {
        if (memcmp(s_st.contacts[i].pubkey, c->pubkey, 32) == 0) {
            s_cseen[i] = true;
            if (contact_diff(&s_st.contacts[i], c)) {
                s_st.contacts[i] = *c;
                if (s_csync) s_csync_chg = true;
                else s_st.gen++;
            }
            unlock();
            app_state_drop_discovered(c->pubkey);
            return;
        }
    }
    if (s_st.n_contacts < MC_MAX_CONTACTS) {
        s_cseen[s_st.n_contacts] = true;
        s_st.contacts[s_st.n_contacts++] = *c;
        if (s_csync) s_csync_chg = true;
        else s_st.gen++;
    }
    unlock();
    app_state_drop_discovered(c->pubkey);
}

void app_state_clear_channels(void)
{
    lock();
    memset(s_st.channels, 0, sizeof(s_st.channels));
    s_st.gen++;
    unlock();
}

void app_state_set_channel(uint8_t idx, const char* name, uint8_t kind)
{
    if (idx >= MC_MAX_CHANNELS) return;
    lock();
    s_st.channels[idx].idx = idx;
    s_st.channels[idx].kind = kind;
    s_st.channels[idx].present = name && name[0];
    copy_str(s_st.channels[idx].name, MC_NAME_LEN, name && name[0] ? name : "");
    s_st.gen++;
    unlock();
}

void app_state_set_self(const self_info_t* self)
{
    if (!self) return;
    lock();
    self_info_t keep = s_st.self;
    s_st.self = *self;
    if (self->batt_mv == 0) s_st.self.batt_mv = keep.batt_mv;
    /* GPS / time / telemetry come from other frames: keep them */
    s_st.self.gps = keep.gps; s_st.self.time_src = keep.time_src; s_st.self.time_sync = keep.time_sync;
    s_st.self.tel_have = keep.tel_have; s_st.self.tel_gps = keep.tel_gps;
    s_st.self.tel_lat_e6 = keep.tel_lat_e6; s_st.self.tel_lon_e6 = keep.tel_lon_e6; s_st.self.tel_alt_cm = keep.tel_alt_cm;
    s_st.self.tel_up_s = keep.tel_up_s;
    if (!self->model[0]) memcpy(s_st.self.model, keep.model, sizeof(keep.model));
    if (!self->ver[0]) memcpy(s_st.self.ver, keep.ver, sizeof(keep.ver));
    if (!self->max_contacts && keep.max_contacts) s_st.self.max_contacts = keep.max_contacts;
    if (!self->other_have && keep.other_have) {
        s_st.self.other_have = true; s_st.self.tel_base = keep.tel_base; s_st.self.tel_loc = keep.tel_loc;
        s_st.self.tel_env = keep.tel_env; s_st.self.adv_loc = keep.adv_loc;
        s_st.self.manual_add = keep.manual_add; s_st.self.multi_acks = keep.multi_acks;
    }
    if (memcmp(&s_st.self, &keep, sizeof(keep)) != 0) s_st.gen++;
    unlock();
}

void app_state_get_self(self_info_t* out)
{
    if (!out) return;
    lock();
    *out = s_st.self;
#ifdef UI_HAS_MBUS
    overlay_local_gps(out);
#endif
    unlock();
}

void app_state_set_gps(int8_t gps)
{
    lock();
    if (s_st.self.gps != gps) { s_st.self.gps = gps; s_st.gen++; }
    unlock();
}

void app_state_set_time_src(uint8_t src)
{
    lock();
    s_st.self.time_src = src;
    s_st.self.time_sync = (uint32_t)time(nullptr);
    s_st.gen++;
    unlock();
}

void app_state_set_telem(bool gps, int32_t lat_e6, int32_t lon_e6, int32_t alt_cm)
{
    lock();
    s_st.self.tel_have = true;
    s_st.self.tel_gps = gps;
    s_st.self.tel_lat_e6 = lat_e6; s_st.self.tel_lon_e6 = lon_e6; s_st.self.tel_alt_cm = alt_cm;
    s_st.self.tel_up_s = (uint32_t)(esp_timer_get_time() / 1000000);
    s_st.gen++;
    unlock();
}

void app_state_set_battery(uint16_t mv)
{
    lock();
    /* Same curve as the HUD. A millivolt of noise must not rebuild the screen.
     * The bar still reads the stored millivolts on the next tick. */
    auto pct = [](uint16_t v) -> int {
        if (!v) return -1;
        int p = ((int)v - 3300) * 100 / (4200 - 3300);
        return p < 0 ? 0 : p > 100 ? 100 : p;
    };
    bool step = pct(s_st.self.batt_mv) != pct(mv);
    s_st.self.batt_mv = mv;
    if (step) s_st.gen++;
    unlock();
}

static uint32_t s_next_id;
static void (*s_hook)(const mc_msg_t*);

typedef struct { uint8_t prefix[6]; char name[MC_NAME_LEN]; } heard_t;
static volatile bool s_act_on;
static heard_t s_heard[16];
static volatile uint32_t s_h_w, s_h_r;

void app_state_set_activity(bool on) { s_act_on = on; s_h_r = s_h_w; }

void app_state_heard(const uint8_t prefix6[6], const char* name)
{
    if (!s_act_on) return;
    lock();
    heard_t* h = &s_heard[s_h_w % 16];
    memset(h, 0, sizeof(*h));
    if (prefix6) memcpy(h->prefix, prefix6, 6);
    if (name) copy_str(h->name, MC_NAME_LEN, name);
    s_h_w++;
    if (s_h_w - s_h_r > 16) s_h_r = s_h_w - 16;
    unlock();
}

bool app_state_next_heard(uint8_t prefix6[6], char* name, uint32_t name_len)
{
    bool got = false;
    lock();
    if (s_h_r != s_h_w) {
        heard_t* h = &s_heard[s_h_r % 16];
        memcpy(prefix6, h->prefix, 6);
        copy_str(name, name_len, h->name);
        s_h_r++;
        got = true;
    }
    unlock();
    return got;
}

void app_state_set_msg_hook(void (*hook)(const mc_msg_t* m)) { s_hook = hook; }

#define CP_RING 16
/* "joined Find My" anywhere, or a post that starts with the word "join" / "joined" (any case). */
static bool cp_is_join(const char* t)
{
    if (!t) return false;
    if (strstr(t, "joined Find My")) return true;
    while (*t == ' ') t++;
    if (strncasecmp(t, "join", 4) != 0) return false;
    const char* r = t + 4;
    if (strncasecmp(r, "ed", 2) == 0) r += 2;
    return *r == 0 || *r == ' ' || *r == '!' || *r == '.' || *r == ',';
}
static struct { uint8_t chan; bool join; char who[MC_NAME_LEN]; char text[MC_POST_TEXT]; } s_cp[CP_RING];
static int s_cp_head, s_cp_tail;

bool app_state_next_chan_post(uint8_t* chan, char* who, int n) { return app_state_next_chan_post_ex(chan, who, n, nullptr, nullptr, 0); }
bool app_state_next_chan_post_ex(uint8_t* chan, char* who, int n, bool* join, char* text, int tn)
{
    bool got = false;
    lock();
    if (s_cp_tail != s_cp_head) {
        *chan = s_cp[s_cp_tail].chan;
        if (join) *join = s_cp[s_cp_tail].join;
        snprintf(who, n, "%s", s_cp[s_cp_tail].who);
        if (text && tn > 0) snprintf(text, (size_t)tn, "%s", s_cp[s_cp_tail].text);
        s_cp_tail = (s_cp_tail + 1) % CP_RING;
        got = true;
    }
    unlock();
    return got;
}

uint32_t app_state_add_msg(const mc_msg_t* msg)
{
    if (!msg || msg->text[0] == 0) return 0;
    if (!s_next_id) s_next_id = (esp_random() & 0x7fff0000u) | 1u;
    lock();
    if (s_st.n_msgs >= MC_MAX_MSGS) {
        memmove(&s_st.msgs[0], &s_st.msgs[1], sizeof(mc_msg_t) * (MC_MAX_MSGS - 1));
        s_st.n_msgs = MC_MAX_MSGS - 1;
    }
    mc_msg_t* m = &s_st.msgs[s_st.n_msgs++];
    *m = *msg;
    if (!m->id) m->id = s_next_id++;
    mc_msg_t copy = *m;
    if (m->kind == MC_MSG_CHANNEL) { /* live channel text: Find My learns posters from this only */
        s_cp[s_cp_head].chan = m->chan;
        s_cp[s_cp_head].join = cp_is_join(m->text); /* Find My join announce, or a plain "join" */
        snprintf(s_cp[s_cp_head].who, sizeof(s_cp[s_cp_head].who), "%s", m->who);
        copy_str(s_cp[s_cp_head].text, sizeof(s_cp[s_cp_head].text), m->text); /* TEAM location fits; longer chat is cut */
        s_cp_head = (s_cp_head + 1) % CP_RING;
        if (s_cp_head == s_cp_tail) s_cp_tail = (s_cp_tail + 1) % CP_RING;
    }
    s_st.gen++;
    unlock();
    if (s_hook) s_hook(&copy);
    return copy.id;
}

void app_state_update_msg(uint32_t id, uint8_t status, uint8_t attempt, uint32_t rtt_ms)
{
    mc_msg_t copy = {};
    bool found = false;
    lock();
    for (int i = s_st.n_msgs - 1; i >= 0; --i) {
        if (s_st.msgs[i].id != id) continue;
        s_st.msgs[i].status = status;
        s_st.msgs[i].attempt = attempt;
        if (rtt_ms) s_st.msgs[i].rtt_ms = rtt_ms;
        copy = s_st.msgs[i];
        found = true;
        s_st.gen++;
        break;
    }
    unlock();
    if (found && s_hook) s_hook(&copy);
}

bool app_state_get_msg(uint32_t id, mc_msg_t* out)
{
    bool found = false;
    lock();
    for (int i = s_st.n_msgs - 1; i >= 0; --i)
        if (s_st.msgs[i].id == id) { *out = s_st.msgs[i]; found = true; break; }
    unlock();
    return found;
}

void app_state_prepend_msgs(const mc_msg_t* msgs, int n)
{
    if (!msgs || n <= 0) return;
    lock();
    int room = MC_MAX_MSGS - s_st.n_msgs;
    if (n > room) { msgs += n - room; n = room; }
    if (n > 0) {
        memmove(&s_st.msgs[n], &s_st.msgs[0], sizeof(mc_msg_t) * s_st.n_msgs);
        memcpy(&s_st.msgs[0], msgs, sizeof(mc_msg_t) * n);
        s_st.n_msgs += n;
        s_st.gen++;
    }
    unlock();
}

bool app_state_delete_msg(uint32_t id)
{
    mc_msg_t copy = {};
    bool found = false;
    lock();
    for (int i = s_st.n_msgs - 1; i >= 0; --i) {
        if (s_st.msgs[i].id != id) continue;
        copy = s_st.msgs[i];
        memmove(&s_st.msgs[i], &s_st.msgs[i + 1], sizeof(mc_msg_t) * (s_st.n_msgs - i - 1));
        s_st.n_msgs--;
        s_st.gen++;
        found = true;
        break;
    }
    unlock();
    if (found && s_hook) {
        copy.status = MC_ST_DELETED;
        copy.text[0] = 0;
        s_hook(&copy);
    }
    return found;
}

static bool in_chat(const mc_msg_t* m, bool chan, uint8_t ch, const uint8_t* prefix6)
{
    if (chan) return (m->kind == MC_MSG_CHANNEL || m->kind == MC_MSG_CHAN_OUT) && m->chan == ch;
    return (m->kind == MC_MSG_DM_IN || m->kind == MC_MSG_DM_OUT) && prefix6 && memcmp(m->prefix, prefix6, 6) == 0;
}

int app_state_clear_chat(bool chan, uint8_t ch, const uint8_t prefix6[6])
{
    if (!s_next_id) s_next_id = (esp_random() & 0x7fff0000u) | 1u;
    int n = 0;
    lock();
    int w = 0;
    for (int i = 0; i < s_st.n_msgs; ++i) {
        if (in_chat(&s_st.msgs[i], chan, ch, prefix6)) { n++; continue; }
        s_st.msgs[w++] = s_st.msgs[i];
    }
    s_st.n_msgs = (uint16_t)w;
    s_st.gen++;
    mc_msg_t rec = {};
    rec.kind = chan ? MC_MSG_CHANNEL : MC_MSG_DM_IN;
    rec.chan = ch;
    if (prefix6) memcpy(rec.prefix, prefix6, 6);
    rec.status = MC_ST_CLEARED;
    rec.ts = (uint32_t)time(nullptr);
    rec.id = s_next_id++;
    unlock();
    if (s_hook) s_hook(&rec);
    return n;
}

void app_state_remove_contact(const uint8_t pubkey[32])
{
    lock();
    for (uint16_t i = 0; i < s_st.n_contacts; ++i) {
        if (memcmp(s_st.contacts[i].pubkey, pubkey, 32) != 0) continue;
        memmove(&s_st.contacts[i], &s_st.contacts[i + 1], sizeof(contact_t) * (s_st.n_contacts - i - 1));
        memmove(&s_cseen[i], &s_cseen[i + 1], sizeof(bool) * (s_st.n_contacts - i - 1));
        s_st.n_contacts--;
        s_st.gen++;
        break;
    }
    unlock();
}

void app_state_set_channel_secret(uint8_t idx, const uint8_t secret[16])
{
    if (idx >= MC_MAX_CHANNELS || !secret) return;
    lock();
    memcpy(s_st.channels[idx].secret, secret, 16);
    s_st.channels[idx].have_secret = true;
    s_st.gen++;
    unlock();
}

bool app_state_contact_name(const uint8_t prefix[6], char* out, uint32_t out_len)
{
    if (!prefix || !out || out_len == 0) return false;
    bool found = false;
    lock();
    for (uint16_t i = 0; i < s_st.n_contacts; ++i) {
        if (memcmp(s_st.contacts[i].pubkey, prefix, 6) == 0) {
            copy_str(out, out_len, s_st.contacts[i].name);
            found = out[0] != 0;
            break;
        }
    }
    unlock();
    return found;
}

bool app_state_contact_name_n(const uint8_t* prefix, int n, char* out, uint32_t out_len)
{
    if (!prefix || !out || out_len == 0 || n < 1 || n > 32) return false;
    bool found = false;
    lock();
    for (uint16_t i = 0; i < s_st.n_contacts; ++i) {
        if (memcmp(s_st.contacts[i].pubkey, prefix, (size_t)n) == 0) {
            copy_str(out, out_len, s_st.contacts[i].name);
            found = out[0] != 0;
            break;
        }
    }
    unlock();
    return found;
}

bool app_state_get_contact(const uint8_t key[32], contact_t* out)
{
    bool found = false;
    lock();
    for (uint16_t i = 0; i < s_st.n_contacts; ++i)
        if (memcmp(s_st.contacts[i].pubkey, key, 32) == 0) { *out = s_st.contacts[i]; found = true; break; }
    unlock();
    return found;
}

static bool key_zero(const uint8_t* p, int n)
{
    if (!p || n <= 0) return true;
    for (int i = 0; i < n; ++i) if (p[i]) return false;
    return true;
}

static bool officially_known(const uint8_t key[32])
{
    for (uint16_t i = 0; i < s_st.n_contacts; ++i)
        if (memcmp(s_st.contacts[i].pubkey, key, 32) == 0) return true;
    return false;
}

void app_state_drop_discovered(const uint8_t key[32])
{
    if (!key || !s_disc) return;
    lock();
    for (int i = 0; i < MC_MAX_DISCOVERED; ++i)
        if (s_disc[i].used && memcmp(s_disc[i].c.pubkey, key, 32) == 0) s_disc[i].used = false;
    unlock();
}

void app_state_put_discovered(const contact_t* c)
{
    if (!c || !s_disc || key_zero(c->pubkey, 32)) return;
    lock();
    if (officially_known(c->pubkey)) {
        for (int i = 0; i < MC_MAX_DISCOVERED; ++i)
            if (s_disc[i].used && memcmp(s_disc[i].c.pubkey, c->pubkey, 32) == 0) s_disc[i].used = false;
        unlock();
        return;
    }
    int slot = -1, oldest = -1;
    uint32_t oldest_seq = 0xFFFFFFFF;
    for (int i = 0; i < MC_MAX_DISCOVERED; ++i) {
        if (s_disc[i].used && memcmp(s_disc[i].c.pubkey, c->pubkey, 32) == 0) { slot = i; break; }
        if (!s_disc[i].used && slot < 0) slot = i;
        if (s_disc[i].used && s_disc[i].seq < oldest_seq) { oldest_seq = s_disc[i].seq; oldest = i; }
    }
    if (slot < 0) slot = oldest >= 0 ? oldest : 0;
    s_disc[slot].c = *c;
    s_disc[slot].used = true;
    s_disc[slot].seq = ++s_disc_seq;
    unlock();
}

bool app_state_get_discovered(const uint8_t key[32], contact_t* out)
{
    if (!key || !out || !s_disc) return false;
    bool found = false;
    lock();
    for (int i = 0; i < MC_MAX_DISCOVERED; ++i)
        if (s_disc[i].used && memcmp(s_disc[i].c.pubkey, key, 32) == 0) { *out = s_disc[i].c; found = true; break; }
    unlock();
    return found;
}

bool app_state_find_discovered(const uint8_t* prefix, int prefix_n, const char* name,
                               contact_t* out, bool* ambiguous)
{
    if (ambiguous) *ambiguous = false;
    if (!s_disc) return false;
    if (prefix_n < 0 || prefix_n > 32) prefix_n = 0;
    bool have_pfx = !key_zero(prefix, prefix_n);
    bool have_name = name && name[0];
    if (!have_pfx && !have_name) return false;
    int hit = -1, n = 0;
    lock();
    for (int i = 0; i < MC_MAX_DISCOVERED; ++i) {
        if (!s_disc[i].used) continue;
        bool ok = true;
        if (have_pfx && memcmp(s_disc[i].c.pubkey, prefix, (size_t)prefix_n) != 0) ok = false;
        if (ok && have_name && !have_pfx) {
            if (!s_disc[i].c.name[0] || strcmp(s_disc[i].c.name, name) != 0) ok = false;
        }
        if (!ok) continue;
        n++;
        hit = i;
    }
    if (n > 1 && have_pfx && have_name) {
        hit = -1; n = 0;
        for (int i = 0; i < MC_MAX_DISCOVERED; ++i) {
            if (!s_disc[i].used) continue;
            if (memcmp(s_disc[i].c.pubkey, prefix, (size_t)prefix_n) != 0) continue;
            if (!s_disc[i].c.name[0] || strcmp(s_disc[i].c.name, name) != 0) continue;
            n++;
            hit = i;
        }
    }
    if (n > 1) {
        if (ambiguous) *ambiguous = true;
        unlock();
        return false;
    }
    if (n == 1 && out) *out = s_disc[hit].c;
    unlock();
    return n == 1;
}


void app_state_snapshot(app_snapshot_t* out)
{
    if (!out) return;
    lock();
    *out = s_st;
#ifdef UI_HAS_MBUS
    overlay_local_gps(&out->self);
#endif
    unlock();
}
