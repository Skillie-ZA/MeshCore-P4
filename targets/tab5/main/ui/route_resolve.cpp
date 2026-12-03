// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "route_resolve.h"
#include "mc_proto.h"
#include "route_cache.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <time.h>

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "mbedtls/sha256.h"

static bool is_path_node(uint8_t type)
{
    return type == MC_ADV_REPEATER || type == MC_ADV_ROOM || type == MC_ADV_SENSOR;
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

static void set_end(route_point_t* p, const route_end_t* e)
{
    memset(p, 0, sizeof(*p));
    p->state = ROUTE_HOP_ENDPOINT;
    if (e->name && e->name[0]) snprintf(p->name, sizeof(p->name), "%s", e->name);
    if (e->pubkey) {
        memcpy(p->pubkey, e->pubkey, 32);
        p->has_key = 1;
    }
    p->has_pos = e->has_pos && (e->lat_e6 || e->lon_e6);
    p->lat_e6 = e->lat_e6;
    p->lon_e6 = e->lon_e6;
}

/* Collect path-node contacts whose key starts with hash. Returns how many matched
 * (may be more than max). Fills up to max of out[], preferring those with a position
 * when packing, but always includes every match in the count. */
int route_lookup_hash(const app_snapshot_t* snap, const uint8_t* hash, int bytes,
                      bool relays_only, const contact_t** out, int max)
{
    int found = 0;
    if (!snap || !hash || bytes <= 0) return 0;
    if (bytes > 4) bytes = 4;
    for (int i = 0; i < snap->n_contacts; ++i) {
        const contact_t* c = &snap->contacts[i];
        if (relays_only && !is_path_node(c->type)) continue;
        if (memcmp(c->pubkey, hash, (size_t)bytes) != 0) continue;
        if (found < max && out) out[found] = c;
        found++;
    }
    return found;
}

int route_lookup_channel(const app_snapshot_t* snap, uint8_t hash,
                         const channel_t** out, int max)
{
    int found = 0;
    if (!snap) return 0;
    uint8_t dig[32];
    for (int i = 0; i < MC_MAX_CHANNELS; ++i) {
        const channel_t* ch = &snap->channels[i];
        if (!ch->present || !ch->have_secret) continue;
        mbedtls_sha256(ch->secret, 16, dig, 0);
        if (dig[0] != hash) continue;
        if (found < max && out) out[found] = ch;
        found++;
    }
    return found;
}

static int find_hops(const app_snapshot_t* snap, const uint8_t* hash, int bytes,
                     const contact_t** out, int max)
{
    return route_lookup_hash(snap, hash, bytes, true, out, max);
}


typedef struct {
    rc_cand_t c;
    bool      from_contact;
} hop_cand_t;

static void cand_from_contact(hop_cand_t* h, const contact_t* c)
{
    memset(h, 0, sizeof(*h));
    memcpy(h->c.pubkey, c->pubkey, 32);
    snprintf(h->c.name, sizeof(h->c.name), "%s", c->name);
    h->c.type = c->type;
    h->c.key_len = 32;
    h->c.has_pos = (c->lat_e6 || c->lon_e6) ? 1 : 0;
    h->c.lat_e6 = c->lat_e6;
    h->c.lon_e6 = c->lon_e6;
    h->c.last_heard = c->last_advert;
    h->from_contact = true;
}

static void place_from_cand(route_point_t* p, const hop_cand_t* h)
{
    memcpy(p->pubkey, h->c.pubkey, 32);
    p->has_key = h->c.key_len >= 32 ? 1 : (h->c.key_len ? 1 : 0);
    p->has_pos = h->c.has_pos && (h->c.lat_e6 || h->c.lon_e6) ? 1 : 0;
    p->lat_e6 = h->c.lat_e6;
    p->lon_e6 = h->c.lon_e6;
    if (h->c.name[0]) snprintf(p->name, sizeof(p->name), "%s", h->c.name);
}

/* Merge official contacts and the route cache, unique by public key. */
static int gather_cands(const app_snapshot_t* snap, const uint8_t* hash, int bytes,
                        hop_cand_t* out, int max)
{
    int n = 0;
    const contact_t* hits[ROUTE_MAX_CANDIDATES];
    int nc = find_hops(snap, hash, bytes, hits, ROUTE_MAX_CANDIDATES);
    int ncc = nc < ROUTE_MAX_CANDIDATES ? nc : ROUTE_MAX_CANDIDATES;
    for (int i = 0; i < ncc && n < max; ++i)
        cand_from_contact(&out[n++], hits[i]);

    rc_cand_t cache[ROUTE_MAX_CANDIDATES];
    int nrc = route_cache_lookup_hash(hash, bytes, true, cache, ROUTE_MAX_CANDIDATES);
    int nrr = nrc < ROUTE_MAX_CANDIDATES ? nrc : ROUTE_MAX_CANDIDATES;
    for (int i = 0; i < nrr; ++i) {
        int exist = -1;
        for (int j = 0; j < n; ++j) {
            int m = out[j].c.key_len < cache[i].key_len ? out[j].c.key_len : cache[i].key_len;
            if (m < 1) m = 32;
            if (memcmp(out[j].c.pubkey, cache[i].pubkey, (size_t)m) == 0) { exist = j; break; }
        }
        if (exist >= 0) {
            /* Fill gaps from the cache (name / position / recency). */
            hop_cand_t* h = &out[exist];
            if (!h->c.name[0] && cache[i].name[0])
                snprintf(h->c.name, sizeof(h->c.name), "%s", cache[i].name);
            if (!h->c.has_pos && cache[i].has_pos) {
                h->c.has_pos = 1;
                h->c.lat_e6 = cache[i].lat_e6;
                h->c.lon_e6 = cache[i].lon_e6;
            }
            if (cache[i].last_heard && cache[i].last_heard > h->c.last_heard)
                h->c.last_heard = cache[i].last_heard;
            if (cache[i].last_snr4) h->c.last_snr4 = cache[i].last_snr4;
            h->c.seen_count = cache[i].seen_count;
            h->c.hop_count = cache[i].hop_count;
            continue;
        }
        if (n >= max) continue;
        memset(&out[n], 0, sizeof(out[n]));
        out[n].c = cache[i];
        n++;
    }
    (void)nc;
    (void)nrc;
    return n; /* packed count, not the overflow total */
}

static double recency_score(uint32_t last_heard)
{
    if (!last_heard) return 0;
    time_t now = time(nullptr);
    if (now < 1735689600) return 4; /* clock unset: a small courtesy bonus */
    double age_h = ((double)now - (double)last_heard) / 3600.0;
    if (age_h < 0) age_h = 0;
    return 18.0 * exp(-age_h / (24.0 * 7.0));
}

static double snr_score(int8_t snr4, bool have)
{
    if (!have) return 0;
    double db = snr4 / 4.0;
    if (db < -20) db = -20;
    if (db > 10) db = 10;
    return (db + 20.0) * (12.0 / 30.0);
}

static double type_score(uint8_t type, uint8_t flags)
{
    if (type == MC_ADV_REPEATER || type == MC_ADV_ROOM || type == MC_ADV_SENSOR) return 15;
    if (type == MC_ADV_CHAT) return 0;
    if (flags & RC_F_PREFIX) return 6;
    return 8;
}

static double geo_score(bool have_a, int32_t lata, int32_t lona,
                        bool have_b, int32_t latb, int32_t lonb)
{
    if (!have_a || !have_b) return 0;
    if (!(lata || lona) || !(latb || lonb)) return 0;
    double d = dist_m(lata, lona, latb, lonb);
    if (d < 40000) return 12;
    if (d < 80000) return 6;
    if (d < 150000) return 0;
    if (d < 250000) return -20;
    return -45;
}

static double adj_score(const uint8_t* a, int a_n, const uint8_t* b, int b_n)
{
    if (!a || !b || a_n < 1 || b_n < 1) return 0;
    int c = route_cache_edge_count(a, a_n, b, b_n);
    if (c <= 0) return 0;
    double s = 10.0 * (log((double)c + 1.0) / log(2.0));
    if (s > 24) s = 24;
    bool have = false;
    int8_t q = route_cache_edge_snr(a, a_n, b, b_n, &have);
    if (have) s += snr_score(q, true) * 0.4;
    return s;
}

static double node_score(const hop_cand_t* h)
{
    if (!h || !h->c.key_len) return 0;
    double s = type_score(h->c.type, h->c.flags);
    s += recency_score(h->c.last_heard);
    s += snr_score(h->c.last_snr4, h->c.last_snr4 != 0 || h->c.seen_count > 0);
    if (h->from_contact) s += 4;
    if (h->c.has_pos) s += 3;
    if (h->c.key_len >= 32 && h->c.name[0]) s += 4;
    return s;
}

static double trans_score(const hop_cand_t* prev, const hop_cand_t* cur,
                          const route_point_t* left_end)
{
    double s = node_score(cur);
    const uint8_t* pk = nullptr;
    int pn = 0;
    bool have_pos = false;
    int32_t la = 0, lo = 0;
    if (prev && prev->c.key_len) {
        pk = prev->c.pubkey;
        pn = prev->c.key_len;
        have_pos = prev->c.has_pos;
        la = prev->c.lat_e6;
        lo = prev->c.lon_e6;
    } else if (left_end && left_end->has_key) {
        pk = left_end->pubkey;
        pn = 32;
        have_pos = left_end->has_pos;
        la = left_end->lat_e6;
        lo = left_end->lon_e6;
    }
    if (pk && cur && cur->c.key_len)
        s += adj_score(pk, pn, cur->c.pubkey, cur->c.key_len);
    if (cur && cur->c.has_pos)
        s += geo_score(have_pos, la, lo, true, cur->c.lat_e6, cur->c.lon_e6);
    return s;
}

static uint8_t conf_from_gap(int ncand, double best, double second)
{
    if (ncand <= 0) return 0;
    if (ncand == 1) return 95;
    double gap = best - second;
    if (gap >= 25) return 80;
    if (gap >= 12) return 60;
    if (gap >= 5) return 45;
    return 30;
}

static void hex_name(route_point_t* p, const uint8_t* hash, int bytes)
{
    int k = 0;
    p->name[0] = 0;
    for (int i = 0; i < bytes && k + 3 < (int)sizeof(p->name); ++i)
        k += snprintf(p->name + k, sizeof(p->name) - k, "%02x", hash[i]);
}

static void identify(const app_snapshot_t* snap, const uint8_t* hash, int bytes, route_point_t* p)
{
    memset(p, 0, sizeof(*p));
    if (bytes > 4) bytes = 4;
    if (bytes < 0) bytes = 0;
    memcpy(p->hash, hash, (size_t)bytes);
    p->hash_bytes = (uint8_t)bytes;
    hop_cand_t hits[ROUTE_MAX_CANDIDATES];
    int packed = gather_cands(snap, hash, bytes, hits, ROUTE_MAX_CANDIDATES);
    int shown = find_hops(snap, hash, bytes, nullptr, 0);
    int nrc = route_cache_lookup_hash(hash, bytes, true, nullptr, 0);
    int found = packed;
    if (shown + nrc > found) found = shown + nrc;
    /* Prefer the unique packed set for state; overflow still marks ambiguous. */
    if (packed == 0) found = 0;
    p->candidates = (uint8_t)(found > 255 ? 255 : found);
    if (packed == 0) {
        p->state = ROUTE_HOP_UNKNOWN;
        p->conf = 0;
        hex_name(p, hash, bytes);
    } else if (packed == 1 && found <= 1) {
        p->state = ROUTE_HOP_SINGLE;
        place_from_cand(p, &hits[0]);
        p->conf = 95;
    } else {
        p->state = ROUTE_HOP_AMBIGUOUS;
        place_from_cand(p, &hits[0]); /* provisional; chain scoring may replace it */
        p->has_pos = 0;
        p->lat_e6 = p->lon_e6 = 0;
        p->conf = 40;
    }
}

/* The Viterbi tables are ~50 KB (66 hops x 8 candidates). The LVGL task
 * stack is only 32 KB (lcd_tools.cpp), so these must not be locals. */
typedef struct {
    hop_cand_t cands[ROUTE_MAX_POINTS][ROUTE_MAX_CANDIDATES];
    double     sc[ROUTE_MAX_POINTS][ROUTE_MAX_CANDIDATES];
    int8_t     prev[ROUTE_MAX_POINTS][ROUTE_MAX_CANDIDATES];
    int        nc[ROUTE_MAX_POINTS];
    int8_t     pick[ROUTE_MAX_POINTS];
} chain_work_t;

static chain_work_t* s_work;

static chain_work_t* chain_work(void)
{
    if (!s_work) {
        s_work = (chain_work_t*)heap_caps_malloc(sizeof(chain_work_t), MALLOC_CAP_SPIRAM);
        if (s_work)
            ESP_LOGI("route", "chain work buffer %u KB in PSRAM", (unsigned)((sizeof(chain_work_t) + 1023) / 1024));
        else
            ESP_LOGE("route", "chain work buffer alloc failed");
    }
    return s_work;
}

static void chain_select(const app_snapshot_t* snap, resolved_route_t* r)
{
    /* Viterbi over hops 1..count-2 (endpoints are fixed). */
    int first = 1, last = r->count - 2;
    if (last < first) return;

    chain_work_t* w = chain_work();
    if (!w) return;
    hop_cand_t (*cands)[ROUTE_MAX_CANDIDATES] = w->cands;
    int* nc = w->nc;
    double (*sc)[ROUTE_MAX_CANDIDATES] = w->sc;
    int8_t (*prev)[ROUTE_MAX_CANDIDATES] = w->prev;
    memset(nc, 0, sizeof(w->nc));
    for (int i = first; i <= last; ++i) {
        route_point_t* p = &r->points[i];
        nc[i] = gather_cands(snap, p->hash, p->hash_bytes, cands[i], ROUTE_MAX_CANDIDATES);
    }

    memset(sc, 0, sizeof(w->sc));
    memset(prev, -1, sizeof(w->prev));

    for (int k = 0; k < nc[first]; ++k)
        sc[first][k] = trans_score(nullptr, &cands[first][k], &r->points[0]);

    for (int i = first + 1; i <= last; ++i) {
        if (nc[i] == 0) continue;
        if (nc[i - 1] == 0) {
            for (int k = 0; k < nc[i]; ++k)
                sc[i][k] = trans_score(nullptr, &cands[i][k], nullptr);
            continue;
        }
        for (int k = 0; k < nc[i]; ++k) {
            double best = -1e300;
            int bj = -1;
            for (int j = 0; j < nc[i - 1]; ++j) {
                double s = sc[i - 1][j] + trans_score(&cands[i - 1][j], &cands[i][k], nullptr);
                if (s > best) { best = s; bj = j; }
            }
            sc[i][k] = best;
            prev[i][k] = (int8_t)bj;
        }
    }

    /* Add a right-side term against the destination, then backtrack. */
    int end_k = -1;
    double end_best = -1e300;
    if (nc[last] == 0) {
        /* leave unknowns as they are */
    } else {
        for (int k = 0; k < nc[last]; ++k) {
            double s = sc[last][k];
            const route_point_t* dest = &r->points[r->count - 1];
            if (dest->has_key && cands[last][k].c.key_len)
                s += adj_score(cands[last][k].c.pubkey, cands[last][k].c.key_len,
                               dest->pubkey, 32);
            if (dest->has_pos && cands[last][k].c.has_pos)
                s += geo_score(true, cands[last][k].c.lat_e6, cands[last][k].c.lon_e6,
                               true, dest->lat_e6, dest->lon_e6);
            sc[last][k] = s;
            if (s > end_best) { end_best = s; end_k = k; }
        }
    }

    int8_t* pick = w->pick;
    memset(pick, -1, sizeof(w->pick));
    pick[last] = (int8_t)end_k;
    for (int i = last; i > first; --i) {
        if (pick[i] < 0) continue;
        pick[i - 1] = prev[i][pick[i]];
    }
    if (nc[first] && pick[first] < 0) {
        int bk = 0;
        for (int k = 1; k < nc[first]; ++k)
            if (sc[first][k] > sc[first][bk]) bk = k;
        pick[first] = (int8_t)bk;
    }

    /* One refinement pass using both neighbours of the chosen chain. */
    for (int i = first; i <= last; ++i) {
        if (nc[i] < 2) continue;
        const hop_cand_t* L = (i > first && pick[i - 1] >= 0) ? &cands[i - 1][pick[i - 1]] : nullptr;
        const hop_cand_t* R = (i < last && pick[i + 1] >= 0) ? &cands[i + 1][pick[i + 1]] : nullptr;
        const route_point_t* left_end = (i == first) ? &r->points[0] : nullptr;
        const route_point_t* right_end = (i == last) ? &r->points[r->count - 1] : nullptr;
        double best = -1e300;
        int bk = pick[i] >= 0 ? pick[i] : 0;
        for (int k = 0; k < nc[i]; ++k) {
            double s = trans_score(L, &cands[i][k], left_end);
            if (R && R->c.key_len)
                s += adj_score(cands[i][k].c.pubkey, cands[i][k].c.key_len, R->c.pubkey, R->c.key_len)
                   + geo_score(cands[i][k].c.has_pos, cands[i][k].c.lat_e6, cands[i][k].c.lon_e6,
                               R->c.has_pos, R->c.lat_e6, R->c.lon_e6);
            else if (right_end && right_end->has_key)
                s += adj_score(cands[i][k].c.pubkey, cands[i][k].c.key_len, right_end->pubkey, 32)
                   + geo_score(cands[i][k].c.has_pos, cands[i][k].c.lat_e6, cands[i][k].c.lon_e6,
                               right_end->has_pos, right_end->lat_e6, right_end->lon_e6);
            if (s > best) { best = s; bk = k; }
        }
        pick[i] = (int8_t)bk;
    }

    for (int i = first; i <= last; ++i) {
        route_point_t* p = &r->points[i];
        if (nc[i] == 0 || pick[i] < 0) {
            p->state = ROUTE_HOP_UNKNOWN;
            p->conf = 0;
            if (!p->name[0]) hex_name(p, p->hash, p->hash_bytes);
            const uint8_t* pk_l = nullptr;
            const uint8_t* pk_r = nullptr;
            if (i > first && pick[i - 1] >= 0) pk_l = cands[i - 1][pick[i - 1]].c.pubkey;
            else if (i == first && r->points[0].has_key) pk_l = r->points[0].pubkey;
            if (i < last && pick[i + 1] >= 0) pk_r = cands[i + 1][pick[i + 1]].c.pubkey;
            else if (i == last && r->points[r->count - 1].has_key) pk_r = r->points[r->count - 1].pubkey;
            route_cache_note_unknown(p->hash, p->hash_bytes, pk_l, pk_r);
            continue;
        }
        place_from_cand(p, &cands[i][pick[i]]);
        /* Confidence from the score gap at this hop, neighbours held fixed. */
        const hop_cand_t* L = (i > first && pick[i - 1] >= 0) ? &cands[i - 1][pick[i - 1]] : nullptr;
        const hop_cand_t* R = (i < last && pick[i + 1] >= 0) ? &cands[i + 1][pick[i + 1]] : nullptr;
        const route_point_t* left_end = (i == first) ? &r->points[0] : nullptr;
        const route_point_t* right_end = (i == last) ? &r->points[r->count - 1] : nullptr;
        double best = -1e300, second = -1e300;
        for (int k = 0; k < nc[i]; ++k) {
            double s = trans_score(L, &cands[i][k], left_end);
            if (R && R->c.key_len)
                s += adj_score(cands[i][k].c.pubkey, cands[i][k].c.key_len, R->c.pubkey, R->c.key_len)
                   + geo_score(cands[i][k].c.has_pos, cands[i][k].c.lat_e6, cands[i][k].c.lon_e6,
                               R->c.has_pos, R->c.lat_e6, R->c.lon_e6);
            else if (right_end && right_end->has_key)
                s += adj_score(cands[i][k].c.pubkey, cands[i][k].c.key_len, right_end->pubkey, 32)
                   + geo_score(cands[i][k].c.has_pos, cands[i][k].c.lat_e6, cands[i][k].c.lon_e6,
                               right_end->has_pos, right_end->lat_e6, right_end->lon_e6);
            if (s > best) { second = best; best = s; }
            else if (s > second) second = s;
        }
        p->candidates = (uint8_t)(nc[i] > 255 ? 255 : nc[i]);
        if (nc[i] <= 1) {
            p->state = ROUTE_HOP_SINGLE;
            p->conf = 95;
        } else {
            p->state = ROUTE_HOP_AMBIGUOUS;
            p->conf = conf_from_gap(nc[i], best, second);
        }
        if (nc[i] > 1) {
            uint8_t keys[ROUTE_MAX_CANDIDATES][32];
            for (int k = 0; k < nc[i]; ++k) memcpy(keys[k], cands[i][k].c.pubkey, 32);
            route_cache_note_ambiguous(p->hash, p->hash_bytes, keys, nc[i]);
        }
    }
}

void route_resolve(const mc_route_t* rt, bool have_meta, int meta_hops,
                   const route_end_t* start, const route_end_t* end,
                   const app_snapshot_t* snap, resolved_route_t* out)
{
    memset(out, 0, sizeof(*out));
    route_end_t empty = {};
    if (!start) start = &empty;
    if (!end) end = &empty;

    int hs = 1, held = 0;
    if (rt) {
        out->have_route = true;
        hs = rt->hs ? rt->hs : 1;
        if (hs < 1) hs = 1;
        if (hs > 4) hs = 4;
        held = rt->n / hs;
        if (held > ROUTE_MAX_HOPS) held = ROUTE_MAX_HOPS;
        out->direct = (rt->n == 0);
    }
    out->held = held;

    int hops = held;
    if (have_meta && meta_hops != 0xFF) hops = meta_hops;
    if (have_meta && meta_hops == 0xFF) { out->direct = true; hops = 0; }
    out->hops = hops;
    out->not_held = hops > held ? hops - held : 0;

    set_end(&out->points[out->count++], start);
    out->points[0].conf = 100;
    if (rt) {
        for (int i = 0; i < held; ++i)
            identify(snap, rt->path + i * hs, hs, &out->points[out->count++]);
    }
    set_end(&out->points[out->count++], end);
    if (out->count > 0) out->points[out->count - 1].conf = 100;

    chain_select(snap, out);

    for (int i = 1; i < out->count - 1; ++i) {
        const route_point_t* p = &out->points[i];
        if (p->has_pos) out->placed++;
        if (p->state == ROUTE_HOP_AMBIGUOUS) out->ambiguous++;
        if (p->state == ROUTE_HOP_UNKNOWN) out->unknown++;
    }
}

void route_resolve_stack_probe(const app_snapshot_t* snap)
{
    static bool done;
    if (done) return;
    done = true;
    mc_route_t rt = {};
    rt.n = 3;
    rt.hs = 1;
    rt.hops = 3;
    rt.path[0] = 0x11;
    rt.path[1] = 0x22;
    rt.path[2] = 0x33;
    route_end_t a = {}, b = {};
    a.name = "probe-a";
    b.name = "probe-b";
    resolved_route_t out = {};
    route_resolve(&rt, true, 3, &a, &b, snap, &out);
    ESP_LOGI("route", "Live View resolve path ok (%d points, %d hops)", out.count, out.held);
}
