// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "route_cache.h"
#include "sdkconfig.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ble_transport.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mc_proto.h"
#include "msg_store.h"

static const char* TAG = "repcache";
static const char* FILE_PATH = "/data/repcache.bin";
static const char* TMP_PATH  = "/data/repcache.tmp";

#define RC_MAGIC   0x31484352u /* 'RCH1' */
#define RC_VERSION 1
#define RC_SAVE_DEBOUNCE_US  8000000LL
#define RC_SAVE_MAX_US      60000000LL
#define RC_LAZY_PERIOD_US   60000000LL
#define RC_LAZY_FIRST_US     2000000LL
#define RC_LAZY_CAP_US    (60LL * 60 * 1000000)
#define RC_ASK_COOLDOWN_S (6u * 3600u)
#define RC_TIME_MIN       1735689600 /* 2025-01-01, same as the transport clock check */

#define RC_EDGE_NONE 0xFFFFu

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t n_nodes;
    uint16_t n_edges;
    uint16_t reserved;
} __attribute__((packed)) rc_hdr_t;

typedef struct {
    uint8_t  pubkey[32];
    char     name[32];
    uint8_t  type;
    uint8_t  flags;
    uint8_t  key_len;
    int32_t  lat_e6, lon_e6;
    uint32_t last_heard;
    uint32_t last_advert;
    int8_t   last_snr4;
    uint8_t  pad;
    uint16_t seen_count;
    uint16_t hop_count;
    uint32_t last_asked;
} __attribute__((packed)) rc_disk_node_t;

typedef struct {
    uint8_t  a[8];
    uint8_t  b[8];
    uint16_t count;
    uint32_t last;
    int8_t   snr4;
    uint8_t  src;
} __attribute__((packed)) rc_disk_edge_t;

typedef struct {
    uint16_t a, b;
    uint16_t count;
    uint32_t last;
    int8_t   snr4;
    uint8_t  src;
    uint16_t next_a, next_b;
} rc_edge_t;

typedef struct {
    uint8_t  hash[4];
    uint8_t  bytes;
    uint8_t  n_keys;
    uint8_t  keys[8][32];
    uint8_t  prev[32], next[32];
    uint8_t  has_prev, has_next;
    bool     unknown;
} rc_hint_t;

static SemaphoreHandle_t s_mu;
static rc_node_t* s_nodes;
static rc_edge_t* s_edges;
static uint16_t*  s_head; /* per-node first edge, RC_EDGE_NONE if none */
static int        s_n, s_e;
static uint32_t   s_gen;
static bool       s_dirty;
static int64_t    s_dirty_us, s_last_save_us;
static bool       s_loaded;

static bool       s_lazy;
static int64_t    s_lazy_start_us, s_lazy_next_us;
static int        s_lazy_asked;
static char       s_lazy_name[RC_NAME_LEN];
static uint32_t   s_lazy_id; /* outstanding request, 0 if none */
static uint8_t    s_lazy_key[32];
static int        s_lazy_queued;
static bool       s_lazy_got;    /* a neighbours reply arrived for s_lazy_key */
static int        s_lazy_last_n; /* -2 none yet, -1 no reply, >=0 count */
/* Temporary radio contact for a cache-only target; removed after the request
 * finishes. MeshCore CMD_SEND_BINARY_REQ looks up the contact by pubkey, so a
 * cache-only node cannot be asked unless it is on the radio list for the
 * duration of the send. We never leave it there (no auto-add). */
static bool       s_lazy_tmp;
static uint8_t    s_lazy_tmp_key[32];
#define RC_LAZY_SKIP_MAX 16
static uint8_t    s_lazy_skip[RC_LAZY_SKIP_MAX][32];
static int        s_lazy_nskip;

#define HINT_N 48
static rc_hint_t s_hints[HINT_N];
static int       s_hint_n, s_hint_i;

static bool clock_ok(uint32_t t) { return t >= (uint32_t)RC_TIME_MIN; }
static uint32_t now_unix(void)
{
    time_t t = time(nullptr);
    return clock_ok((uint32_t)t) ? (uint32_t)t : 0;
}

static void lock(void)   { if (s_mu) xSemaphoreTake(s_mu, portMAX_DELAY); }
static void unlock(void) { if (s_mu) xSemaphoreGive(s_mu); }

static bool is_path_node(uint8_t type)
{
    return type == MC_ADV_REPEATER || type == MC_ADV_ROOM || type == MC_ADV_SENSOR;
}

static bool key_zero(const uint8_t* k, int n)
{
    for (int i = 0; i < n; ++i) if (k[i]) return false;
    return true;
}

static int key_len_of(const uint8_t* k, int hinted)
{
    if (hinted >= 1 && hinted <= 32) return hinted;
    int n = 32;
    while (n > 1 && k[n - 1] == 0) n--;
    return n;
}

static bool keys_match(const rc_node_t* n, const uint8_t* k, int kn)
{
    if (!n || !k || kn < 1) return false;
    int nlen = n->key_len ? n->key_len : 32;
    int m = nlen < kn ? nlen : kn;
    return memcmp(n->pubkey, k, (size_t)m) == 0;
}

static int find_node(const uint8_t* k, int kn)
{
    if (!k || kn < 1) return -1;
    int pref = -1, npref = 0;
    for (int i = 0; i < s_n; ++i) {
        int nlen = s_nodes[i].key_len ? s_nodes[i].key_len : 32;
        if (nlen == kn && memcmp(s_nodes[i].pubkey, k, (size_t)kn) == 0)
            return i; /* exact */
        if (keys_match(&s_nodes[i], k, kn)) {
            /* prefix vs full: keep as a fallback if no exact */
            pref = i;
            npref++;
        }
    }
    return npref == 1 ? pref : -1;
}

static void unlink_edge(uint16_t ei)
{
    if (ei >= (uint16_t)s_e) return;
    rc_edge_t* ed = &s_edges[ei];
    auto pop = [&](uint16_t node, uint16_t next) {
        if (node >= (uint16_t)s_n) return;
        uint16_t* h = &s_head[node];
        if (*h == ei) { *h = next; return; }
        uint16_t p = *h, guard = 0;
        while (p != RC_EDGE_NONE && p < (uint16_t)s_e && guard++ < RC_MAX_EDGES) {
            uint16_t nxt = (s_edges[p].a == node) ? s_edges[p].next_a : s_edges[p].next_b;
            if (nxt == ei) {
                if (s_edges[p].a == node) s_edges[p].next_a = next;
                else s_edges[p].next_b = next;
                return;
            }
            p = nxt;
        }
    };
    pop(ed->a, ed->next_a);
    pop(ed->b, ed->next_b);
}

static void evict_edge(int ei)
{
    if (ei < 0 || ei >= s_e) return;
    unlink_edge((uint16_t)ei);
    int last = s_e - 1;
    if (ei != last) {
        /* Relink the moved last edge into heads that pointed at last. */
        unlink_edge((uint16_t)last);
        s_edges[ei] = s_edges[last];
        /* reinsert s_edges[ei] at heads */
        rc_edge_t* ed = &s_edges[ei];
        ed->next_a = s_head[ed->a];
        s_head[ed->a] = (uint16_t)ei;
        ed->next_b = s_head[ed->b];
        s_head[ed->b] = (uint16_t)ei;
    }
    s_e--;
}

static void evict_node(int ix)
{
    if (ix < 0 || ix >= s_n) return;
    /* Drop every edge that touches ix. Walk backwards. */
    for (int i = s_e - 1; i >= 0; --i)
        if (s_edges[i].a == (uint16_t)ix || s_edges[i].b == (uint16_t)ix)
            evict_edge(i);
    int last = s_n - 1;
    if (ix != last) {
        s_nodes[ix] = s_nodes[last];
        s_head[ix] = s_head[last];
        /* rewrite indices */
        for (int i = 0; i < s_e; ++i) {
            if (s_edges[i].a == (uint16_t)last) s_edges[i].a = (uint16_t)ix;
            if (s_edges[i].b == (uint16_t)last) s_edges[i].b = (uint16_t)ix;
        }
    }
    s_n--;
    if (s_n >= 0) s_head[s_n] = RC_EDGE_NONE;
}

static int usefulness(const rc_node_t* n, uint32_t now)
{
    int s = (int)n->hop_count * 8 + (int)n->seen_count;
    if (n->flags & RC_F_FAV) s += 10000;
    if (n->flags & RC_F_ON_RADIO) s += 80;
    if (n->name[0]) s += 10;
    if (n->flags & RC_F_HAS_POS) s += 20;
    if (now && n->last_heard && now >= n->last_heard) {
        uint32_t age = now - n->last_heard;
        if (age < 86400) s += 40;
        else if (age < 7 * 86400) s += 20;
        else if (age < 30 * 86400) s += 5;
    }
    if (now && n->last_asked && now >= n->last_asked && now - n->last_asked < RC_ASK_COOLDOWN_S)
        s += 200;
    return s;
}

static int evict_worst_node(void)
{
    uint32_t now = now_unix();
    int worst = -1, ws = 0;
    for (int i = 0; i < s_n; ++i) {
        if (s_nodes[i].flags & RC_F_FAV) continue;
        int u = usefulness(&s_nodes[i], now);
        if (worst < 0 || u < ws) { worst = i; ws = u; }
    }
    if (worst < 0 && s_n > 0) worst = 0;
    if (worst >= 0) evict_node(worst);
    return worst;
}

static int evict_worst_edge(void)
{
    int worst = -1;
    for (int i = 0; i < s_e; ++i) {
        if (worst < 0) { worst = i; continue; }
        const rc_edge_t* a = &s_edges[i];
        const rc_edge_t* b = &s_edges[worst];
        if (a->count < b->count || (a->count == b->count && (int32_t)(a->last - b->last) < 0))
            worst = i;
    }
    if (worst >= 0) evict_edge(worst);
    return worst;
}

static void mark_dirty(void)
{
    int64_t now = esp_timer_get_time();
    if (!s_dirty) s_dirty_us = now;
    s_dirty = true;
    s_gen++;
}

static int alloc_node(void)
{
    if (s_n >= RC_MAX_NODES) evict_worst_node();
    if (s_n >= RC_MAX_NODES) return -1;
    int i = s_n++;
    memset(&s_nodes[i], 0, sizeof(s_nodes[i]));
    s_head[i] = RC_EDGE_NONE;
    return i;
}

static int intern(const uint8_t* k, int kn)
{
    if (!k || kn < 1) return -1;
    if (key_zero(k, kn)) return -1;
    int i = find_node(k, kn);
    if (i >= 0) {
        /* Upgrade a prefix-only slot when we later learn a longer key. */
        if (kn > (int)s_nodes[i].key_len) {
            memset(s_nodes[i].pubkey, 0, 32);
            memcpy(s_nodes[i].pubkey, k, (size_t)kn);
            s_nodes[i].key_len = (uint8_t)kn;
            if (kn >= 32) s_nodes[i].flags = (uint8_t)(s_nodes[i].flags & ~RC_F_PREFIX);
            mark_dirty();
        }
        return i;
    }
    i = alloc_node();
    if (i < 0) return -1;
    memcpy(s_nodes[i].pubkey, k, (size_t)kn);
    s_nodes[i].key_len = (uint8_t)kn;
    if (kn < 32) s_nodes[i].flags = RC_F_PREFIX;
    mark_dirty();
    return i;
}

static int find_edge(int a, int b)
{
    if (a < 0 || b < 0) return -1;
    if (a > b) { int t = a; a = b; b = t; }
    uint16_t e = s_head[a];
    int guard = 0;
    while (e != RC_EDGE_NONE && e < (uint16_t)s_e && guard++ < RC_MAX_EDGES) {
        if ((s_edges[e].a == (uint16_t)a && s_edges[e].b == (uint16_t)b) ||
            (s_edges[e].a == (uint16_t)b && s_edges[e].b == (uint16_t)a))
            return (int)e;
        e = (s_edges[e].a == (uint16_t)a) ? s_edges[e].next_a : s_edges[e].next_b;
    }
    return -1;
}

static void add_edge(int a, int b, int8_t snr4, bool have_snr, uint32_t when, uint8_t src)
{
    if (a < 0 || b < 0 || a == b) return;
    int ei = find_edge(a, b);
    if (ei < 0) {
        if (s_e >= RC_MAX_EDGES) evict_worst_edge();
        if (s_e >= RC_MAX_EDGES) return;
        ei = s_e++;
        memset(&s_edges[ei], 0, sizeof(s_edges[ei]));
        s_edges[ei].a = (uint16_t)a;
        s_edges[ei].b = (uint16_t)b;
        s_edges[ei].next_a = s_head[a];
        s_head[a] = (uint16_t)ei;
        s_edges[ei].next_b = s_head[b];
        s_head[b] = (uint16_t)ei;
    }
    if (s_edges[ei].count < 0xFFFE) s_edges[ei].count++;
    if (when >= s_edges[ei].last) s_edges[ei].last = when;
    if (have_snr) s_edges[ei].snr4 = snr4;
    if (src) s_edges[ei].src = src;
    if (s_nodes[a].hop_count < 0xFFFE) s_nodes[a].hop_count++;
    if (s_nodes[b].hop_count < 0xFFFE) s_nodes[b].hop_count++;
    mark_dirty();
}

static void bump_seen(int i, uint32_t when, int8_t snr4, bool have_snr)
{
    if (i < 0) return;
    if (s_nodes[i].seen_count < 0xFFFE) s_nodes[i].seen_count++;
    if (when && when >= s_nodes[i].last_heard) s_nodes[i].last_heard = when;
    if (have_snr) s_nodes[i].last_snr4 = snr4;
    mark_dirty();
}

static void save_locked(void)
{
    if (!s_loaded || !s_nodes) return;
    FILE* f = fopen(TMP_PATH, "wb");
    if (!f) {
        ESP_LOGW(TAG, "save: cannot open %s", TMP_PATH);
        return;
    }
    rc_hdr_t h = {};
    h.magic = RC_MAGIC;
    h.version = RC_VERSION;
    h.n_nodes = (uint16_t)s_n;
    h.n_edges = (uint16_t)s_e;
    if (fwrite(&h, sizeof(h), 1, f) != 1) { fclose(f); remove(TMP_PATH); return; }
    for (int i = 0; i < s_n; ++i) {
        rc_disk_node_t d = {};
        memcpy(d.pubkey, s_nodes[i].pubkey, 32);
        memcpy(d.name, s_nodes[i].name, 32);
        d.type = s_nodes[i].type;
        d.flags = s_nodes[i].flags;
        d.key_len = s_nodes[i].key_len;
        d.lat_e6 = s_nodes[i].lat_e6;
        d.lon_e6 = s_nodes[i].lon_e6;
        d.last_heard = s_nodes[i].last_heard;
        d.last_advert = s_nodes[i].last_advert;
        d.last_snr4 = s_nodes[i].last_snr4;
        d.seen_count = s_nodes[i].seen_count;
        d.hop_count = s_nodes[i].hop_count;
        d.last_asked = s_nodes[i].last_asked;
        if (fwrite(&d, sizeof(d), 1, f) != 1) { fclose(f); remove(TMP_PATH); return; }
    }
    for (int i = 0; i < s_e; ++i) {
        rc_disk_edge_t d = {};
        int a = s_edges[i].a, b = s_edges[i].b;
        if (a < s_n) memcpy(d.a, s_nodes[a].pubkey, 8);
        if (b < s_n) memcpy(d.b, s_nodes[b].pubkey, 8);
        d.count = s_edges[i].count;
        d.last = s_edges[i].last;
        d.snr4 = s_edges[i].snr4;
        d.src = s_edges[i].src;
        if (fwrite(&d, sizeof(d), 1, f) != 1) { fclose(f); remove(TMP_PATH); return; }
    }
    fclose(f);
    remove(FILE_PATH);
    if (rename(TMP_PATH, FILE_PATH) != 0) {
        ESP_LOGW(TAG, "save: rename failed");
        return;
    }
    s_dirty = false;
    s_last_save_us = esp_timer_get_time();
    ESP_LOGI(TAG, "saved %d nodes, %d edges to %s", s_n, s_e, FILE_PATH);
}

static void load_locked(void)
{
    FILE* f = fopen(FILE_PATH, "rb");
    if (!f) {
        ESP_LOGI(TAG, "no existing cache at %s", FILE_PATH);
        s_loaded = true;
        return;
    }
    rc_hdr_t h = {};
    if (fread(&h, sizeof(h), 1, f) != 1 || h.magic != RC_MAGIC || h.version != RC_VERSION) {
        ESP_LOGW(TAG, "cache file unreadable or wrong version (magic %08lx ver %u)",
                 (unsigned long)h.magic, h.version);
        fclose(f);
        s_loaded = true;
        return;
    }
    int nn = h.n_nodes > RC_MAX_NODES ? RC_MAX_NODES : h.n_nodes;
    int ne = h.n_edges > RC_MAX_EDGES ? RC_MAX_EDGES : h.n_edges;
    s_n = 0;
    s_e = 0;
    for (int i = 0; i < nn; ++i) {
        rc_disk_node_t d;
        if (fread(&d, sizeof(d), 1, f) != 1) break;
        int ix = alloc_node();
        if (ix < 0) break;
        memcpy(s_nodes[ix].pubkey, d.pubkey, 32);
        memcpy(s_nodes[ix].name, d.name, 32);
        s_nodes[ix].type = d.type;
        s_nodes[ix].flags = d.flags;
        s_nodes[ix].key_len = d.key_len ? d.key_len : key_len_of(d.pubkey, (d.flags & RC_F_PREFIX) ? 4 : 32);
        s_nodes[ix].lat_e6 = d.lat_e6;
        s_nodes[ix].lon_e6 = d.lon_e6;
        s_nodes[ix].last_heard = d.last_heard;
        s_nodes[ix].last_advert = d.last_advert;
        s_nodes[ix].last_snr4 = d.last_snr4;
        s_nodes[ix].seen_count = d.seen_count;
        s_nodes[ix].hop_count = d.hop_count;
        s_nodes[ix].last_asked = d.last_asked;
        if (s_nodes[ix].lat_e6 || s_nodes[ix].lon_e6) s_nodes[ix].flags |= RC_F_HAS_POS;
    }
    for (int i = 0; i < ne; ++i) {
        rc_disk_edge_t d;
        if (fread(&d, sizeof(d), 1, f) != 1) break;
        int a = find_node(d.a, 8);
        int b = find_node(d.b, 8);
        if (a < 0 || b < 0 || a == b) continue;
        if (s_e >= RC_MAX_EDGES) break;
        int ei = s_e++;
        memset(&s_edges[ei], 0, sizeof(s_edges[ei]));
        s_edges[ei].a = (uint16_t)a;
        s_edges[ei].b = (uint16_t)b;
        s_edges[ei].count = d.count ? d.count : 1;
        s_edges[ei].last = d.last;
        s_edges[ei].snr4 = d.snr4;
        s_edges[ei].src = d.src;
        s_edges[ei].next_a = s_head[a];
        s_head[a] = (uint16_t)ei;
        s_edges[ei].next_b = s_head[b];
        s_head[b] = (uint16_t)ei;
    }
    fclose(f);
    s_loaded = true;
    s_dirty = false;
    ESP_LOGI(TAG, "loaded %d nodes, %d edges from %s", s_n, s_e, FILE_PATH);
}

/* ---------------- public ingest ---------------- */

void route_cache_upsert_contact(const contact_t* c, bool on_radio)
{
    if (!c || !s_nodes) return;
    if (key_zero(c->pubkey, 32)) return;
    lock();
    int i = intern(c->pubkey, 32);
    if (i >= 0) {
        if (c->name[0]) snprintf(s_nodes[i].name, sizeof(s_nodes[i].name), "%s", c->name);
        if (c->type) s_nodes[i].type = c->type;
        if (c->lat_e6 || c->lon_e6) {
            s_nodes[i].lat_e6 = c->lat_e6;
            s_nodes[i].lon_e6 = c->lon_e6;
            s_nodes[i].flags |= RC_F_HAS_POS;
        }
        if (c->last_advert && c->last_advert >= s_nodes[i].last_advert)
            s_nodes[i].last_advert = c->last_advert;
        uint32_t when = c->last_advert ? c->last_advert : now_unix();
        bump_seen(i, when, 0, false);
        if (on_radio) s_nodes[i].flags |= RC_F_ON_RADIO;
        if (c->flags & MC_CF_FAV) s_nodes[i].flags |= RC_F_FAV;
        else s_nodes[i].flags = (uint8_t)(s_nodes[i].flags & ~RC_F_FAV);
        s_nodes[i].flags = (uint8_t)(s_nodes[i].flags & ~RC_F_PREFIX);
        s_nodes[i].key_len = 32;
    }
    unlock();
    /* Path is ingested separately so the caller can pass our own key as `from`. */
}

void route_cache_touch_key(const uint8_t key[32])
{
    if (!key || !s_nodes) return;
    lock();
    int i = intern(key, 32);
    bump_seen(i, now_unix(), 0, false);
    unlock();
}

void route_cache_ingest_path(const uint8_t* path, int nbytes, int hs,
                             const uint8_t* from_key, const uint8_t* to_key,
                             int8_t snr4, bool have_snr, uint8_t src)
{
    if (!s_nodes || hs < 1) return;
    if (hs > 4) hs = 4;
    int hops = nbytes / hs;
    if (hops < 0) hops = 0;
    if (hops > 64) hops = 64;
    lock();
    int prev = (from_key && !key_zero(from_key, 32)) ? intern(from_key, 32) : -1;
    uint32_t when = now_unix();
    for (int h = 0; h < hops; ++h) {
        int cur = intern(path + h * hs, hs);
        bump_seen(cur, when, (h == hops - 1 && have_snr) ? snr4 : 0, h == hops - 1 && have_snr);
        if (prev >= 0 && cur >= 0)
            add_edge(prev, cur, snr4, have_snr && (h == hops - 1), when, src);
        prev = cur;
    }
    if (to_key && !key_zero(to_key, 32)) {
        int dest = intern(to_key, 32);
        bump_seen(dest, when, have_snr ? snr4 : 0, have_snr);
        if (prev >= 0 && dest >= 0) add_edge(prev, dest, snr4, have_snr, when, src);
    }
    unlock();
}

void route_cache_ingest_trace(const uint8_t* raw, int len)
{
    if (!raw || len < 13 || !s_nodes) return;
    int plen = raw[2];
    int sz = raw[3] & 3;
    int hs = 1 << sz;
    const uint8_t* hashes = raw + 12;
    const uint8_t* snrs = hashes + plen;
    int nsnr = plen >> sz;
    if (12 + plen + nsnr + 1 > len) return;
    lock();
    uint32_t when = now_unix();
    int prev = -1;
    int hops = plen / hs;
    for (int i = 0; i < hops; ++i) {
        int cur = intern(hashes + i * hs, hs);
        bool have = i < nsnr;
        int8_t q = have ? (int8_t)snrs[i] : 0;
        bump_seen(cur, when, q, have);
        if (prev >= 0 && cur >= 0) add_edge(prev, cur, q, have, when, RC_SRC_TRACE);
        prev = cur;
    }
    /* final SNR is the last hop into us; we do not intern "self" here. */
    unlock();
}

void route_cache_ingest_neighbours(const uint8_t queried_key[32], const uint8_t* raw, int len)
{
    if (!raw || !queried_key || !s_nodes) return;
    /* raw: code, reserved, tag(4), then total, cnt, 9-byte entries. */
    if (len < 10) return;
    const uint8_t* d = raw + 6;
    int n = len - 6;
    if (n < 4) return;
    int cnt = (int16_t)(d[2] | (d[3] << 8));
    const uint8_t* e = d + 4;
    uint32_t now = now_unix();
    lock();
    int q = intern(queried_key, 32);
    bump_seen(q, now, 0, false);
    if (s_lazy && memcmp(queried_key, s_lazy_key, 32) == 0) {
        s_lazy_last_n = cnt < 0 ? 0 : cnt;
        s_lazy_got = true;
    }
    for (int i = 0; i < cnt && (e + 9) <= d + n; ++i, e += 9) {
        uint32_t age = (uint32_t)e[4] | ((uint32_t)e[5] << 8) | ((uint32_t)e[6] << 16) | ((uint32_t)e[7] << 24);
        int8_t snr4 = (int8_t)e[8];
        uint32_t when = (now && age < 30 * 86400) ? now - age : now;
        int nb = intern(e, 4);
        bump_seen(nb, when, snr4, true);
        if (q >= 0 && nb >= 0) add_edge(q, nb, snr4, true, when, RC_SRC_NEIGHBOURS);
    }
    unlock();
    ESP_LOGI(TAG, "neighbours: %d heard by %02x%02x%02x", cnt,
             queried_key[0], queried_key[1], queried_key[2]);
}

void route_cache_ingest_path_found(const uint8_t key[32], const uint8_t* raw, int len)
{
    if (!raw || !key || len < 9) return;
    /* reserved + 6-byte prefix already skipped by caller? We accept the full frame. */
    const uint8_t* d = raw;
    int n = len;
    if (n < 9) return;
    uint8_t ol = d[8];
    int ohs = (ol >> 6) + 1;
    int oh = ol & 63;
    int ob = oh * ohs;
    if (9 + ob + 1 > n) return;
    uint8_t il = d[9 + ob];
    int ihs = (il >> 6) + 1;
    int ih = il & 63;
    int ib = ih * ihs;
    self_info_t self = {};
    app_state_get_self(&self);
    const uint8_t* me = self.have_key ? self.pubkey : nullptr;
    route_cache_ingest_path(d + 9, ob, ohs, me, key, 0, false, RC_SRC_PATH);
    if (ib > 0 && 10 + ob + ib <= n)
        route_cache_ingest_path(d + 10 + ob, ib, ihs, key, me, 0, false, RC_SRC_PATH);
}

void route_cache_on_deleted(const uint8_t key[32])
{
    if (!key || !s_nodes) return;
    lock();
    int i = find_node(key, 32);
    if (i >= 0) {
        s_nodes[i].flags = (uint8_t)(s_nodes[i].flags & ~RC_F_ON_RADIO);
        mark_dirty();
        ESP_LOGI(TAG, "radio dropped %s, kept in route cache",
                 s_nodes[i].name[0] ? s_nodes[i].name : "node");
    } else {
        ESP_LOGI(TAG, "radio dropped a contact (not yet in cache)");
    }
    unlock();
}

void route_cache_on_contacts_full(void)
{
    ESP_LOGW(TAG, "radio contacts table is full; new adverts stay in the route cache only");
}

void route_cache_ingest_contacts(const app_snapshot_t* snap)
{
    if (!snap || !s_nodes) return;
    const uint8_t* me = snap->self.have_key ? snap->self.pubkey : nullptr;
    for (int i = 0; i < snap->n_contacts; ++i) {
        const contact_t* c = &snap->contacts[i];
        route_cache_upsert_contact(c, true);
        if (c->path_len > 0) {
            int hs = c->hash_sz ? c->hash_sz : 1;
            int n = (int)c->path_len * hs;
            if (n > (int)sizeof(c->path)) n = (int)sizeof(c->path);
            route_cache_ingest_path(c->path, n, hs, me, c->pubkey, 0, false, RC_SRC_PATH);
        }
    }
}

int route_cache_lookup_hash(const uint8_t* hash, int bytes, bool relays_only,
                            rc_cand_t* out, int max)
{
    if (!hash || bytes < 1 || !s_nodes) return 0;
    if (bytes > 4) bytes = 4;
    int found = 0;
    lock();
    for (int i = 0; i < s_n; ++i) {
        const rc_node_t* n = &s_nodes[i];
        if (relays_only && n->type && !is_path_node(n->type) && !(n->flags & RC_F_PREFIX))
            continue;
        if (!keys_match(n, hash, bytes)) continue;
        if (found < max && out) {
            rc_cand_t* c = &out[found];
            memset(c, 0, sizeof(*c));
            memcpy(c->pubkey, n->pubkey, 32);
            memcpy(c->name, n->name, sizeof(c->name));
            c->type = n->type;
            c->flags = n->flags;
            c->key_len = n->key_len;
            c->has_pos = (n->flags & RC_F_HAS_POS) && (n->lat_e6 || n->lon_e6);
            c->lat_e6 = n->lat_e6;
            c->lon_e6 = n->lon_e6;
            c->last_heard = n->last_heard;
            c->last_snr4 = n->last_snr4;
            c->seen_count = n->seen_count;
            c->hop_count = n->hop_count;
        }
        found++;
    }
    unlock();
    return found;
}

bool route_cache_get(const uint8_t key[32], rc_node_t* out)
{
    if (!key || !out || !s_nodes) return false;
    lock();
    int i = find_node(key, 32);
    bool ok = i >= 0;
    if (ok) *out = s_nodes[i];
    unlock();
    return ok;
}

bool route_cache_name(const uint8_t* prefix, int n, char* out, uint32_t out_len, bool* ambiguous)
{
    if (ambiguous) *ambiguous = false;
    if (!prefix || n < 1 || !out || out_len < 1 || !s_nodes) return false;
    out[0] = 0;
    int hits = 0;
    lock();
    for (int i = 0; i < s_n; ++i) {
        if (!keys_match(&s_nodes[i], prefix, n)) continue;
        if (!s_nodes[i].name[0]) continue;
        if (!hits) snprintf(out, out_len, "%s", s_nodes[i].name);
        hits++;
    }
    unlock();
    if (hits > 1 && ambiguous) *ambiguous = true;
    return hits == 1;
}

int route_cache_edge_count(const uint8_t* a, int a_n, const uint8_t* b, int b_n)
{
    if (!s_nodes || !a || !b) return 0;
    lock();
    int ia = find_node(a, a_n), ib = find_node(b, b_n);
    int ei = find_edge(ia, ib);
    int c = (ei >= 0) ? s_edges[ei].count : 0;
    unlock();
    return c;
}

int8_t route_cache_edge_snr(const uint8_t* a, int a_n, const uint8_t* b, int b_n, bool* have)
{
    if (have) *have = false;
    if (!s_nodes || !a || !b) return 0;
    lock();
    int ia = find_node(a, a_n), ib = find_node(b, b_n);
    int ei = find_edge(ia, ib);
    int8_t q = 0;
    if (ei >= 0) { q = s_edges[ei].snr4; if (have) *have = true; }
    unlock();
    return q;
}

uint32_t route_cache_gen(void) { return s_gen; }
int route_cache_n_nodes(void) { return s_n; }
int route_cache_n_edges(void) { return s_e; }

void route_cache_flush(void)
{
    lock();
    if (s_dirty) save_locked();
    unlock();
}

void route_cache_note_ambiguous(const uint8_t* hash, int bytes, const uint8_t keys[][32], int n_keys)
{
    if (!hash || bytes < 1) return;
    if (bytes > 4) bytes = 4;
    if (n_keys > 8) n_keys = 8;
    lock();
    rc_hint_t* h = &s_hints[s_hint_i];
    memset(h, 0, sizeof(*h));
    memcpy(h->hash, hash, (size_t)bytes);
    h->bytes = (uint8_t)bytes;
    h->n_keys = (uint8_t)(n_keys < 0 ? 0 : n_keys);
    for (int i = 0; i < h->n_keys; ++i) memcpy(h->keys[i], keys[i], 32);
    s_hint_i = (s_hint_i + 1) % HINT_N;
    if (s_hint_n < HINT_N) s_hint_n++;
    unlock();
}

void route_cache_note_unknown(const uint8_t* hash, int bytes,
                              const uint8_t* prev_key, const uint8_t* next_key)
{
    if (!hash || bytes < 1) return;
    if (bytes > 4) bytes = 4;
    lock();
    rc_hint_t* h = &s_hints[s_hint_i];
    memset(h, 0, sizeof(*h));
    memcpy(h->hash, hash, (size_t)bytes);
    h->bytes = (uint8_t)bytes;
    h->unknown = true;
    if (prev_key) { memcpy(h->prev, prev_key, 32); h->has_prev = 1; }
    if (next_key) { memcpy(h->next, next_key, 32); h->has_next = 1; }
    s_hint_i = (s_hint_i + 1) % HINT_N;
    if (s_hint_n < HINT_N) s_hint_n++;
    unlock();
}

/* ---------------- lazy discover ---------------- */

bool route_cache_req_idle(void)
{
    mc_req_t r = {};
    ble_transport_req_get(&r);
    return r.state == RS_IDLE || r.state == RS_DONE || r.state == RS_FAILED || r.state == RS_TIMEOUT;
}

static int involved_score(const uint8_t key[32])
{
    int sc = 0;
    for (int i = 0; i < s_hint_n; ++i) {
        const rc_hint_t* h = &s_hints[i];
        if (!h->unknown) {
            for (int k = 0; k < h->n_keys; ++k)
                if (memcmp(h->keys[k], key, 32) == 0) sc += 8;
        } else {
            if (h->has_prev && memcmp(h->prev, key, 32) == 0) sc += 4;
            if (h->has_next && memcmp(h->next, key, 32) == 0) sc += 4;
            /* A node whose prefix matches the unknown hop would resolve it. */
            if (h->bytes && memcmp(key, h->hash, h->bytes) == 0) sc += 10;
        }
    }
    return sc;
}

static double dist_m(int32_t lata, int32_t lona, int32_t latb, int32_t lonb)
{
    const double R = 6371000.0;
    double p1 = (lata / 1e6) * M_PI / 180.0;
    double p2 = (latb / 1e6) * M_PI / 180.0;
    double dp = p2 - p1;
    double dl = ((lonb - lona) / 1e6) * M_PI / 180.0;
    double s = sin(dp / 2.0);
    double t = sin(dl / 2.0);
    double a = s * s + cos(p1) * cos(p2) * t * t;
    if (a < 0) a = 0;
    if (a > 1) a = 1;
    return 2.0 * R * atan2(sqrt(a), sqrt(1.0 - a));
}

static bool on_ask_cooldown(uint32_t last_asked, uint32_t now)
{
    return now && last_asked && now >= last_asked
        && now - last_asked < RC_ASK_COOLDOWN_S;
}

static bool is_self_key(const app_snapshot_t* snap, const uint8_t* k)
{
    return snap && snap->self.have_key && k && memcmp(snap->self.pubkey, k, 32) == 0;
}

static bool snap_has_key(const app_snapshot_t* snap, const uint8_t* k)
{
    if (!snap || !k) return false;
    for (int i = 0; i < snap->n_contacts; ++i) {
        if (memcmp(snap->contacts[i].pubkey, k, 32) == 0) return true;
    }
    return false;
}

static bool lazy_key_skipped(const uint8_t* k)
{
    if (!k) return false;
    for (int i = 0; i < s_lazy_nskip; ++i) {
        if (memcmp(s_lazy_skip[i], k, 32) == 0) return true;
    }
    return false;
}

static void lazy_note_skip(const uint8_t* k)
{
    if (!k || s_lazy_nskip >= RC_LAZY_SKIP_MAX) return;
    memcpy(s_lazy_skip[s_lazy_nskip++], k, 32);
}

static bool can_query(const contact_t* c, uint32_t now)
{
    if (!c) return false;
    if (c->type != MC_ADV_REPEATER && c->type != MC_ADV_ROOM) return false;
    /* path_len == -1 (flood-only) is allowed; pick_target prefers known-path. */
    if (key_zero(c->pubkey, 32)) return false;
    int i = find_node(c->pubkey, 32);
    if (i >= 0 && on_ask_cooldown(s_nodes[i].last_asked, now)) return false;
    return true;
}

static bool cache_key_full(const rc_node_t* n)
{
    if (!n) return false;
    if (n->flags & RC_F_PREFIX) return false;
    int nlen = n->key_len ? n->key_len : 32;
    return nlen >= 32 && !key_zero(n->pubkey, 32);
}

static bool can_query_cache(const rc_node_t* n, uint32_t now)
{
    if (!n) return false;
    if (n->type != MC_ADV_REPEATER && n->type != MC_ADV_ROOM) return false;
    if (!cache_key_full(n)) return false;
    if (on_ask_cooldown(n->last_asked, now)) return false;
    if (lazy_key_skipped(n->pubkey)) return false;
    return true;
}

typedef struct {
    uint8_t  key[32];
    char     name[RC_NAME_LEN];
    uint8_t  type;
    int32_t  lat_e6, lon_e6;
    bool     from_cache;
} lazy_pick_t;

typedef struct {
    bool        have;
    lazy_pick_t p;
    double      d;
    int         sc;
} lazy_best_t;

static void take_better_close(lazy_best_t* b, const lazy_pick_t* p, double d)
{
    if (!b->have || d < b->d) { b->have = true; b->p = *p; b->d = d; }
}

static void take_better_inv(lazy_best_t* b, const lazy_pick_t* p, int sc)
{
    if (sc > 0 && (!b->have || sc > b->sc)) { b->have = true; b->p = *p; b->sc = sc; }
}

static int pick_target(const app_snapshot_t* snap, lazy_pick_t* out, int* remain)
{
    uint32_t now = now_unix();
    int32_t slat = 0, slon = 0;
    bool have_self = false;
    if (snap->self.lat_e6 || snap->self.lon_e6) {
        slat = snap->self.lat_e6; slon = snap->self.lon_e6; have_self = true;
    } else if (snap->self.tel_gps) {
        slat = snap->self.tel_lat_e6; slon = snap->self.tel_lon_e6; have_self = true;
    } else {
        slat = CONFIG_MCP4_DEFAULT_LAT_E6; slon = CONFIG_MCP4_DEFAULT_LON_E6; have_self = true;
    }

    lazy_best_t close[3] = {}, inv[3] = {}, any[3] = {};
    int nq = 0, n_contact = 0, n_cache = 0, n_prefix = 0, n_cool = 0;

    for (int i = 0; i < snap->n_contacts; ++i) {
        const contact_t* c = &snap->contacts[i];
        if (c->type != MC_ADV_REPEATER && c->type != MC_ADV_ROOM) continue;
        if (key_zero(c->pubkey, 32)) continue;
        if (is_self_key(snap, c->pubkey)) continue;
        int ni = find_node(c->pubkey, 32);
        if (ni >= 0 && on_ask_cooldown(s_nodes[ni].last_asked, now)) { n_cool++; continue; }
        if (!can_query(c, now)) continue;
        int tier = (c->path_len >= 0) ? 0 : 1;
        lazy_pick_t p = {};
        memcpy(p.key, c->pubkey, 32);
        snprintf(p.name, sizeof(p.name), "%s", c->name[0] ? c->name : "repeater");
        p.type = c->type;
        p.lat_e6 = c->lat_e6;
        p.lon_e6 = c->lon_e6;
        p.from_cache = false;
        nq++;
        n_contact++;
        if (!any[tier].have) { any[tier].have = true; any[tier].p = p; }
        if (have_self && (c->lat_e6 || c->lon_e6))
            take_better_close(&close[tier], &p, dist_m(slat, slon, c->lat_e6, c->lon_e6));
        take_better_inv(&inv[tier], &p, involved_score(c->pubkey));
    }

    for (int i = 0; i < s_n; ++i) {
        const rc_node_t* n = &s_nodes[i];
        if (n->type != MC_ADV_REPEATER && n->type != MC_ADV_ROOM) continue;
        if (is_self_key(snap, n->pubkey)) continue;
        if (snap_has_key(snap, n->pubkey)) continue; /* already considered as a contact */
        if (!cache_key_full(n)) { n_prefix++; continue; }
        if (on_ask_cooldown(n->last_asked, now)) { n_cool++; continue; }
        if (!can_query_cache(n, now)) continue;
        const int tier = 2;
        lazy_pick_t p = {};
        memcpy(p.key, n->pubkey, 32);
        snprintf(p.name, sizeof(p.name), "%s", n->name[0] ? n->name : "repeater");
        p.type = n->type;
        p.lat_e6 = n->lat_e6;
        p.lon_e6 = n->lon_e6;
        p.from_cache = true;
        nq++;
        n_cache++;
        if (!any[tier].have) { any[tier].have = true; any[tier].p = p; }
        if (have_self && (n->flags & RC_F_HAS_POS) && (n->lat_e6 || n->lon_e6))
            take_better_close(&close[tier], &p, dist_m(slat, slon, n->lat_e6, n->lon_e6));
        take_better_inv(&inv[tier], &p, involved_score(n->pubkey));
    }

    if (remain) *remain = nq;
    int tier = -1;
    for (int t = 0; t < 3; ++t) {
        if (any[t].have || close[t].have || inv[t].have) { tier = t; break; }
    }
    if (tier < 0) {
        ESP_LOGI(TAG, "lazy: no eligible targets (contacts=%d cache-only=%d prefix-only skipped=%d cooldown skipped=%d)",
                 n_contact, n_cache, n_prefix, n_cool);
        return 0;
    }
    const lazy_pick_t* pick = nullptr;
    /* Known-path (tier 0) before flood contacts (1) before cache-only (2).
     * First request of a run: closest with a position. Later: most involved. */
    if (s_lazy_asked == 0 && close[tier].have) pick = &close[tier].p;
    else if (inv[tier].have) pick = &inv[tier].p;
    else if (close[tier].have) pick = &close[tier].p;
    else pick = &any[tier].p;
    if (!pick || !out) return 0;
    *out = *pick;
    return 1;
}

static bool lazy_take_tmp(uint8_t key[32])
{
    if (!s_lazy_tmp) return false;
    if (key) memcpy(key, s_lazy_tmp_key, 32);
    s_lazy_tmp = false;
    return true;
}

static void lazy_drop_tmp_unlocked(const uint8_t key[32])
{
    if (!key) return;
    ble_transport_remove_contact(key);
    ESP_LOGI(TAG, "lazy: temporary contact removed (no auto-add)");
}

static void lazy_stop_locked(const char* why)
{
    if (!s_lazy) return;
    s_lazy = false;
    s_lazy_id = 0;
    ESP_LOGI(TAG, "lazy discover stopped (%s): asked %d", why ? why : "done", s_lazy_asked);
}

void route_cache_lazy_start(void)
{
    lock();
    s_lazy = true;
    s_lazy_start_us = esp_timer_get_time();
    s_lazy_next_us = s_lazy_start_us + RC_LAZY_FIRST_US;
    s_lazy_asked = 0;
    s_lazy_id = 0;
    s_lazy_queued = 0;
    s_lazy_name[0] = 0;
    s_lazy_got = false;
    s_lazy_last_n = -2;
    s_lazy_tmp = false;
    s_lazy_nskip = 0;
    unlock();
    ESP_LOGI(TAG, "lazy discover started (user): 1 neighbours request/min, 60 min cap, no auto-add (flood-only and route-cache nodes included)");
}

void route_cache_lazy_stop(void)
{
    uint8_t tmpk[32];
    lock();
    bool drop = lazy_take_tmp(tmpk);
    lazy_stop_locked("user");
    unlock();
    if (drop) lazy_drop_tmp_unlocked(tmpk);
}

bool route_cache_lazy_running(void) { return s_lazy; }

void route_cache_lazy_status(rc_lazy_status_t* out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    lock();
    out->running = s_lazy;
    out->asked = s_lazy_asked;
    out->queued = s_lazy_queued;
    out->asking = s_lazy && s_lazy_id != 0;
    out->last_n = s_lazy_last_n;
    memcpy(out->last_name, s_lazy_name, sizeof(out->last_name));
    if (s_lazy) {
        int64_t now = esp_timer_get_time();
        int64_t left = RC_LAZY_CAP_US - (now - s_lazy_start_us);
        if (left < 0) left = 0;
        out->left_s = (int)(left / 1000000);
        int64_t nxt = s_lazy_next_us - now;
        if (nxt < 0) nxt = 0;
        out->next_s = (int)(nxt / 1000000);
    }
    unlock();
}

static void lazy_tick(void)
{
    if (!s_lazy) return;
    int64_t now = esp_timer_get_time();
    if (now - s_lazy_start_us >= RC_LAZY_CAP_US) {
        uint8_t tmpk[32];
        lock();
        bool drop = lazy_take_tmp(tmpk);
        lazy_stop_locked("60 min");
        unlock();
        if (drop) lazy_drop_tmp_unlocked(tmpk);
        return;
    }
    /* If a previous request is still in flight, wait. */
    if (s_lazy_id) {
        mc_req_t r = {};
        ble_transport_req_get(&r);
        if (r.id == s_lazy_id && (r.state == RS_QUEUED || r.state == RS_WAITING))
            return;
        if (!s_lazy_got) s_lazy_last_n = -1; /* timed out or dropped */
        s_lazy_id = 0; /* finished or replaced; already marked asked at send */
        uint8_t tmpk[32];
        lock();
        bool drop = lazy_take_tmp(tmpk);
        unlock();
        if (drop) lazy_drop_tmp_unlocked(tmpk);
    }
    if (now < s_lazy_next_us) return;
    if (!route_cache_req_idle()) return; /* don't steal the user's page request */

    app_snapshot_t* snap = (app_snapshot_t*)heap_caps_malloc(sizeof(app_snapshot_t), MALLOC_CAP_SPIRAM);
    if (!snap) return;
    app_state_snapshot(snap);
    if (snap->stage != CONN_ONLINE) { heap_caps_free(snap); return; }

    lazy_pick_t pick = {};
    int remain = 0;
    lock();
    int ok = pick_target(snap, &pick, &remain);
    s_lazy_queued = remain;
    unlock();
    heap_caps_free(snap);
    if (!ok) {
        lock();
        lazy_stop_locked("no targets");
        unlock();
        return;
    }

    /* Cache-only nodes are not on the radio contact list. CMD_SEND_BINARY_REQ
     * fails with NOT_FOUND unless a contact exists, so add a flood-only
     * contact for the send and remove it when the request finishes. */
    if (pick.from_cache) {
        contact_t tmp = {};
        memcpy(tmp.pubkey, pick.key, 32);
        snprintf(tmp.name, sizeof(tmp.name), "%s", pick.name[0] ? pick.name : "node");
        tmp.type = pick.type ? pick.type : MC_ADV_REPEATER;
        tmp.path_len = -1;
        tmp.hash_sz = 1;
        tmp.lat_e6 = pick.lat_e6;
        tmp.lon_e6 = pick.lon_e6;
        if (!ble_transport_add_contact(&tmp)) {
            ESP_LOGW(TAG, "lazy: skip cache-only %s - cannot queue temporary contact",
                     pick.name[0] ? pick.name : "node");
            lock();
            lazy_note_skip(pick.key);
            unlock();
            return; /* try another target next tick; do not mark asked */
        }
        lock();
        memcpy(s_lazy_tmp_key, pick.key, 32);
        s_lazy_tmp = true;
        unlock();
        ESP_LOGI(TAG, "lazy: temporary contact for cache-only %s (will remove, no auto-add)",
                 pick.name[0] ? pick.name : "node");
    }

    uint32_t id = ble_transport_request(RQ_NEIGHBOURS, pick.key, nullptr, 0);
    if (!id) {
        if (pick.from_cache) {
            uint8_t tmpk[32];
            lock();
            bool drop = lazy_take_tmp(tmpk);
            unlock();
            if (drop) lazy_drop_tmp_unlocked(tmpk);
            /* Radio dropped the request after the add was queued. Skip this
             * node for the rest of the run so we do not loop on it. */
            lock();
            lazy_note_skip(pick.key);
            unlock();
        }
        return; /* radio dropped it; try again next tick, do not mark asked */
    }
    lock();
    int i = intern(pick.key, 32);
    if (i >= 0) {
        uint32_t u = now_unix();
        if (u) s_nodes[i].last_asked = u;
        else s_nodes[i].last_asked = 1; /* session-only marker if the clock is unset */
        mark_dirty();
    }
    s_lazy_asked++;
    s_lazy_id = id;
    s_lazy_got = false;
    s_lazy_next_us = now + RC_LAZY_PERIOD_US;
    memcpy(s_lazy_key, pick.key, 32);
    snprintf(s_lazy_name, sizeof(s_lazy_name), "%s", pick.name[0] ? pick.name : "repeater");
    s_lazy_queued = remain > 0 ? remain - 1 : 0;
    ESP_LOGI(TAG, "lazy discover: asking %s%s (%d left in 6h window)",
             s_lazy_name, pick.from_cache ? " [cache]" : "",
             s_lazy_queued);
    unlock();
}

static void cache_task(void*)
{
    /* Wait for the msgs FAT (/data) to be mounted. */
    for (int i = 0; i < 200 && !msg_store_ready(); ++i)
        vTaskDelay(pdMS_TO_TICKS(100));
    if (!msg_store_ready())
        ESP_LOGW(TAG, "msgs store not ready; cache will try to load anyway");
    lock();
    load_locked();
    unlock();
    ESP_LOGI(TAG, "ready: %d nodes, %d edges, PSRAM used ~%u KB",
             s_n, s_e,
             (unsigned)((RC_MAX_NODES * (sizeof(rc_node_t) + sizeof(uint16_t))
                         + RC_MAX_EDGES * sizeof(rc_edge_t) + 1023) / 1024));
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        lazy_tick();
        int64_t now = esp_timer_get_time();
        lock();
        if (s_dirty && s_loaded) {
            bool due = (now - s_dirty_us >= RC_SAVE_DEBOUNCE_US)
                    || (s_last_save_us && now - s_last_save_us >= RC_SAVE_MAX_US)
                    || (!s_last_save_us && now - s_dirty_us >= RC_SAVE_DEBOUNCE_US);
            if (due) save_locked();
        }
        unlock();
    }
}

void route_cache_start(void)
{
    if (s_nodes) return;
    s_mu = xSemaphoreCreateMutex();
    s_nodes = (rc_node_t*)heap_caps_calloc(RC_MAX_NODES, sizeof(rc_node_t), MALLOC_CAP_SPIRAM);
    s_edges = (rc_edge_t*)heap_caps_calloc(RC_MAX_EDGES, sizeof(rc_edge_t), MALLOC_CAP_SPIRAM);
    s_head  = (uint16_t*)heap_caps_malloc(RC_MAX_NODES * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (!s_nodes || !s_edges || !s_head) {
        ESP_LOGE(TAG, "PSRAM alloc failed");
        return;
    }
    for (int i = 0; i < RC_MAX_NODES; ++i) s_head[i] = RC_EDGE_NONE;
    ESP_LOGI(TAG, "allocated %u KB PSRAM (%d nodes, %d edges)",
             (unsigned)((RC_MAX_NODES * (sizeof(rc_node_t) + sizeof(uint16_t))
                         + RC_MAX_EDGES * sizeof(rc_edge_t) + 1023) / 1024),
             RC_MAX_NODES, RC_MAX_EDGES);
    xTaskCreatePinnedToCore(cache_task, "repcache", 6144, nullptr, 2, nullptr, 1);
}
