// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "pkt_tracer.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/* MeshCore packet header (same values as Cardputer PacketLog / MeshCore Packet.h). */
enum { RT_TFLOOD = 0, RT_FLOOD = 1, RT_DIRECT = 2, RT_TDIRECT = 3 };
enum {
    PL_REQ = 0, PL_RESP = 1, PL_TXT = 2, PL_ACK = 3, PL_ADVERT = 4, PL_GRP_TXT = 5,
    PL_GRP_DATA = 6, PL_ANON_REQ = 7, PL_PATH = 8, PL_TRACE = 9, PL_MULTI = 0x0A,
    PL_CTRL = 0x0B, PL_RAW = 0x0F
};

typedef struct {
    pkt_tr_node_t nodes[PKT_TR_MAX_NODES];
    pkt_tr_link_t links[PKT_TR_MAX_LINKS];
    int      me;
    int      packets;
    uint32_t version;
    uint32_t order;
    uint32_t minute;
    bool     started;
    uint8_t  packet_minutes[PKT_TR_WINDOW_MIN];
    uint8_t  packet_hop_minutes[7][PKT_TR_WINDOW_MIN]; /* [1..6] originator hops from you */
} pkt_tr_t;

static pkt_tr_t*          s_tr;
static SemaphoreHandle_t  s_mux;

static int sum(const uint8_t* minutes)
{
    int s = 0;
    for (int i = 0; i < PKT_TR_WINDOW_MIN; ++i) s += minutes[i];
    return s;
}

static void bump(pkt_tr_t* t, uint8_t* minutes)
{
    uint8_t* m = &minutes[t->minute % PKT_TR_WINDOW_MIN];
    if (*m < 255) (*m)++;
}

static int usage_i(const pkt_tr_t* t, int i)
{
    if (i < 0 || i >= PKT_TR_MAX_NODES || !t->nodes[i].used) return 0;
    return sum(t->nodes[i].minutes);
}

static int link_usage_i(const pkt_tr_t* t, int i)
{
    if (i < 0 || i >= PKT_TR_MAX_LINKS || !t->links[i].used) return 0;
    return sum(t->links[i].minutes);
}

static int n_used(const pkt_tr_t* t)
{
    int n = 0;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) n += t->nodes[i].used;
    return n;
}

static void advance_locked(pkt_tr_t* t, uint32_t now_ms)
{
    const uint32_t minute = now_ms / 60000;
    if (!t->started) {
        t->started = true;
        t->minute = minute;
        return;
    }
    if (minute <= t->minute) return;
    const uint32_t steps = minute - t->minute;
    bool removed = false;
    for (uint32_t k = 0; k < steps && k < (uint32_t)PKT_TR_WINDOW_MIN; ++k) {
        const int slot = (int)((t->minute + 1 + k) % PKT_TR_WINDOW_MIN);
        for (int i = 0; i < PKT_TR_MAX_NODES; ++i) t->nodes[i].minutes[slot] = 0;
        for (int i = 0; i < PKT_TR_MAX_LINKS; ++i) t->links[i].minutes[slot] = 0;
        t->packet_minutes[slot] = 0;
        for (int h = 1; h <= 6; ++h) t->packet_hop_minutes[h][slot] = 0;
    }
    t->minute = minute;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        pkt_tr_node_t* n = &t->nodes[i];
        if (!n->used || i == t->me || sum(n->minutes)) continue;
        memset(n, 0, sizeof(*n));
        removed = true;
    }
    for (int i = 0; i < PKT_TR_MAX_LINKS; ++i) {
        pkt_tr_link_t* l = &t->links[i];
        if (l->used && (!sum(l->minutes) || !t->nodes[l->a].used || !t->nodes[l->b].used)) {
            memset(l, 0, sizeof(*l));
            removed = true;
        }
    }
    if (t->me >= 0 && n_used(t) == 1) {
        memset(&t->nodes[t->me], 0, sizeof(t->nodes[t->me]));
        t->me = -1;
        removed = true;
    }
    t->packets = sum(t->packet_minutes);
    if (removed) t->version++;
}

static int weakest_node(const pkt_tr_t* t)
{
    int w = -1;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        if (!t->nodes[i].used || i == t->me) continue;
        if (w < 0 || usage_i(t, i) < usage_i(t, w) ||
            (usage_i(t, i) == usage_i(t, w) && (int32_t)(t->nodes[i].last_ms - t->nodes[w].last_ms) < 0))
            w = i;
    }
    return w;
}

static int find_or_add(pkt_tr_t* t, const uint8_t* id, int bytes, uint8_t kind, uint32_t now_ms)
{
    if (kind == PKT_TR_ME) {
        if (t->me >= 0) return t->me;
    } else {
        int found = -1;
        if (bytes > PKT_TR_ID_LEN) bytes = PKT_TR_ID_LEN;
        for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
            const pkt_tr_node_t* n = &t->nodes[i];
            if (!n->used || n->kind == PKT_TR_ME) continue;
            const int common = n->id_bytes < bytes ? n->id_bytes : bytes;
            if (common <= 0 || memcmp(n->id, id, (size_t)common) != 0) continue;
            if (found < 0 || n->id_bytes == bytes) found = i;
        }
        if (found >= 0) {
            pkt_tr_node_t* n = &t->nodes[found];
            if (bytes > n->id_bytes) {
                memcpy(n->id, id, (size_t)bytes);
                n->id_bytes = (uint8_t)bytes;
                n->lookup = PKT_TR_PENDING;
            }
            if (kind == PKT_TR_ROUTER) n->kind = PKT_TR_ROUTER;
            return found;
        }
    }
    int slot = -1;
    for (int i = 0; i < PKT_TR_MAX_NODES && slot < 0; ++i)
        if (!t->nodes[i].used) slot = i;
    if (slot < 0) {
        slot = weakest_node(t);
        if (slot < 0) return -1;
        for (int i = 0; i < PKT_TR_MAX_LINKS; ++i) {
            pkt_tr_link_t* l = &t->links[i];
            if (l->used && (l->a == slot || l->b == slot)) memset(l, 0, sizeof(*l));
        }
    }
    pkt_tr_node_t* n = &t->nodes[slot];
    memset(n, 0, sizeof(*n));
    n->used = 1;
    n->kind = kind;
    n->hops_from_me = 0xFF;
    if (bytes > PKT_TR_ID_LEN) bytes = PKT_TR_ID_LEN;
    if (bytes > 0 && id) memcpy(n->id, id, (size_t)bytes);
    n->id_bytes = (uint8_t)(bytes > 0 ? bytes : 0);
    n->order = t->order++;
    n->last_ms = now_ms;
    if (kind == PKT_TR_ME) {
        t->me = slot;
        n->hops_from_me = 0;
        n->lookup = PKT_TR_KNOWN;
    }
    return slot;
}

static int link_of(pkt_tr_t* t, int a, int b)
{
    int free_i = -1, weakest = -1;
    for (int i = 0; i < PKT_TR_MAX_LINKS; ++i) {
        pkt_tr_link_t* l = &t->links[i];
        if (!l->used) {
            if (free_i < 0) free_i = i;
            continue;
        }
        if ((l->a == a && l->b == b) || (l->a == b && l->b == a)) return i;
        if (weakest < 0 || link_usage_i(t, i) < link_usage_i(t, weakest)) weakest = i;
    }
    const int slot = free_i >= 0 ? free_i : weakest;
    if (slot < 0) return -1;
    pkt_tr_link_t* l = &t->links[slot];
    memset(l, 0, sizeof(*l));
    l->used = 1;
    l->a = (uint8_t)a;
    l->b = (uint8_t)b;
    return slot;
}

void pkt_tracer_init(void)
{
    if (s_tr) return;
    s_mux = xSemaphoreCreateMutex();
    s_tr = (pkt_tr_t*)heap_caps_calloc(1, sizeof(pkt_tr_t), MALLOC_CAP_SPIRAM);
    if (s_tr) s_tr->me = -1;
}

void pkt_tracer_on_rx(const uint8_t* d, int len, int8_t snr4, int8_t rssi)
{
    if (!d || len < 3) return;
    if (!s_tr) pkt_tracer_init();
    if (!s_tr || !s_mux) return;

    uint8_t route = d[0] & 3, pt = (d[0] >> 2) & 15;
    int i = 1;
    if (route == RT_TFLOOD || route == RT_TDIRECT) i += 4; /* transport codes */
    if (i >= len) return;
    uint8_t pl = d[i++];
    int hops = pl & 63, hs = (pl >> 6) + 1, nb = hops * hs;
    if (i + nb > len) return;
    const uint8_t* path = d + i;
    const uint8_t* p = d + i + nb;
    int pn = len - (i + nb);
    bool flood = (route == RT_FLOOD || route == RT_TFLOOD);

    uint8_t from[PKT_TR_ID_LEN] = {};
    int from_len = 0;
    bool have_src = false;
    switch (pt) {
    case PL_REQ: case PL_RESP: case PL_TXT: case PL_PATH:
        if (pn >= 2) { from[0] = p[1]; from_len = 1; have_src = true; }
        break;
    case PL_ANON_REQ:
        if (pn >= 2) {
            int k = pn - 1 < PKT_TR_ID_LEN ? pn - 1 : PKT_TR_ID_LEN;
            memcpy(from, p + 1, (size_t)k);
            from_len = k;
            have_src = true;
        }
        break;
    case PL_ADVERT:
        if (pn >= 1) {
            int k = pn < PKT_TR_ID_LEN ? pn : PKT_TR_ID_LEN;
            memcpy(from, p, (size_t)k);
            from_len = k;
            have_src = true;
        }
        break;
    case PL_GRP_TXT: case PL_GRP_DATA:
        if (pn >= 1) { from[0] = p[0]; from_len = 1; have_src = true; }
        break;
    case PL_CTRL:
        if (pn >= 7 && (p[0] & 0xF0) == 0x90) {
            int k = pn - 6 < PKT_TR_ID_LEN ? pn - 6 : PKT_TR_ID_LEN;
            memcpy(from, p + 6, (size_t)k);
            from_len = k;
            have_src = true;
        }
        break;
    default:
        break; /* ACK, TRACE, MULTIPART, RAW: no sender in the clear */
    }

    /* A flood's path is the route it took; a direct packet spends its path on
     * the way, so only its sender is known (Cardputer TrafficTracer). */
    int path_hops = flood ? hops : 0;
    if (!have_src && path_hops <= 0) return;

    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    xSemaphoreTake(s_mux, portMAX_DELAY);
    pkt_tr_t* t = s_tr;
    advance_locked(t, now_ms);

    int chain[66];
    int n = 0;
    if (have_src) {
        int s = find_or_add(t, from, from_len, PKT_TR_CLIENT, now_ms);
        if (s >= 0) chain[n++] = s;
    }
    for (int h = 0; h < path_hops && n < 64; ++h) {
        int x = find_or_add(t, path + h * hs, hs, PKT_TR_ROUTER, now_ms);
        if (x >= 0) chain[n++] = x;
    }
    if (!n) {
        xSemaphoreGive(s_mux);
        return;
    }
    int me = find_or_add(t, nullptr, 0, PKT_TR_ME, now_ms);
    if (me < 0) {
        xSemaphoreGive(s_mux);
        return;
    }
    chain[n++] = me;

    /* Radio quality is for the last hop we heard (or the sender, if direct). */
    int heard = (path_hops > 0) ? chain[n - 2] : chain[0];
    if (heard >= 0 && heard < PKT_TR_MAX_NODES) {
        t->nodes[heard].last_snr4 = snr4;
        t->nodes[heard].last_rssi = rssi;
        t->nodes[heard].has_radio = 1;
    }

    for (int k = 0; k < n; ++k) {
        pkt_tr_node_t* x = &t->nodes[chain[k]];
        bump(t, x->minutes);
        x->last_ms = now_ms;
        int from_me = n - 1 - k;
        if (from_me < x->hops_from_me) x->hops_from_me = (uint8_t)from_me;
        if (k + 1 < n && chain[k] != chain[k + 1]) {
            int l = link_of(t, chain[k], chain[k + 1]);
            if (l >= 0) bump(t, t->links[l].minutes);
        }
    }
    bump(t, t->packet_minutes);
    t->packets = sum(t->packet_minutes);
    {
        int oh = n - 1; /* originator (or first known hop) distance from you */
        if (oh >= 1 && oh <= 6) bump(t, t->packet_hop_minutes[oh]);
    }
    t->version++;
    xSemaphoreGive(s_mux);
}

void pkt_tracer_advance(uint32_t now_ms)
{
    if (!s_tr || !s_mux) return;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    advance_locked(s_tr, now_ms);
    xSemaphoreGive(s_mux);
}

void pkt_tracer_clear(void)
{
    if (!s_tr || !s_mux) return;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    memset(s_tr->nodes, 0, sizeof(s_tr->nodes));
    memset(s_tr->links, 0, sizeof(s_tr->links));
    memset(s_tr->packet_minutes, 0, sizeof(s_tr->packet_minutes));
    memset(s_tr->packet_hop_minutes, 0, sizeof(s_tr->packet_hop_minutes));
    s_tr->me = -1;
    s_tr->packets = 0;
    s_tr->version++;
    xSemaphoreGive(s_mux);
}

void pkt_tracer_snapshot(pkt_tr_snap_t* out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->me = -1;
    if (!s_tr || !s_mux) return;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    const pkt_tr_t* t = s_tr;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        out->nodes[i] = t->nodes[i];
        if (out->nodes[i].used) out->nodes[i].usage = (uint16_t)sum(t->nodes[i].minutes);
    }
    for (int i = 0; i < PKT_TR_MAX_LINKS; ++i) {
        out->links[i] = t->links[i];
        if (out->links[i].used) out->links[i].usage = (uint16_t)sum(t->links[i].minutes);
    }
    out->me = t->me;
    out->packets = t->packets;
    for (int h = 1; h <= 6; ++h) out->packets_hops[h] = sum(t->packet_hop_minutes[h]);
    out->version = t->version;
    xSemaphoreGive(s_mux);
    out->now_ms = (uint32_t)(esp_timer_get_time() / 1000);
}

uint32_t pkt_tracer_version(void)
{
    if (!s_tr || !s_mux) return 0;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    uint32_t v = s_tr->version;
    xSemaphoreGive(s_mux);
    return v;
}

int pkt_tracer_next_pending(void)
{
    if (!s_tr || !s_mux) return -1;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    int found = -1;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        if (s_tr->nodes[i].used && s_tr->nodes[i].kind != PKT_TR_ME &&
            s_tr->nodes[i].lookup == PKT_TR_PENDING) {
            found = i;
            break;
        }
    }
    xSemaphoreGive(s_mux);
    return found;
}

void pkt_tracer_resolve(int node, const char* name, int candidates,
                        bool has_pos, int32_t lat_e6, int32_t lon_e6)
{
    if (!s_tr || !s_mux || node < 0 || node >= PKT_TR_MAX_NODES) return;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    pkt_tr_node_t* n = &s_tr->nodes[node];
    if (n->used) {
        uint8_t next_lookup = n->lookup;
        uint8_t next_pos = n->has_pos;
        int32_t nlat = n->lat_e6, nlon = n->lon_e6;
        char nname[PKT_TR_NAME_LEN];
        memcpy(nname, n->name, sizeof(nname));
        if (candidates <= 0) {
            /* A later retry that misses must not throw away a name we already have. */
            if (n->lookup == PKT_TR_PENDING) next_lookup = PKT_TR_UNKNOWN;
        } else {
            if (name && name[0]) snprintf(nname, sizeof(nname), "%s", name);
            next_lookup = candidates == 1 ? PKT_TR_KNOWN : PKT_TR_AMBIGUOUS;
            next_pos = (candidates == 1 && has_pos) ? 1 : 0;
            nlat = lat_e6;
            nlon = lon_e6;
        }
        if (n->lookup != next_lookup || n->has_pos != next_pos
            || memcmp(n->name, nname, sizeof(nname)) != 0
            || (next_pos && (n->lat_e6 != nlat || n->lon_e6 != nlon))) {
            n->lookup = next_lookup;
            n->has_pos = next_pos;
            n->lat_e6 = nlat;
            n->lon_e6 = nlon;
            memcpy(n->name, nname, sizeof(nname));
            s_tr->version++;
        }
    }
    xSemaphoreGive(s_mux);
}

uint32_t pkt_tracer_heat(int usage)
{
    float t = (float)usage / (float)PKT_TR_BUSY;
    if (t > 1) t = 1;
    if (t < 0) t = 0;
    /* Green -> yellow -> red (a straight mix is a dull olive in the middle). */
    const int r = t < 0.5f ? (int)(510 * t) : 255;
    const int g = t < 0.5f ? 255 : (int)(510 * (1 - t));
    return ((uint32_t)r << 16) | ((uint32_t)g << 8);
}

bool pkt_tracer_path_from(const uint8_t* id, int id_bytes, pkt_tr_path_t* out)
{
    if (out) memset(out, 0, sizeof(*out));
    if (!id || id_bytes <= 0 || !out || !s_tr || !s_mux) return false;
    if (id_bytes > PKT_TR_ID_LEN) id_bytes = PKT_TR_ID_LEN;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    const pkt_tr_t* t = s_tr;
    int found = -1;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        const pkt_tr_node_t* n = &t->nodes[i];
        if (!n->used || n->kind == PKT_TR_ME || n->id_bytes <= 0) continue;
        int common = n->id_bytes < id_bytes ? n->id_bytes : id_bytes;
        if (memcmp(n->id, id, (size_t)common) != 0) continue;
        if (found < 0 || n->id_bytes == id_bytes) found = i;
    }
    if (found < 0 || t->me < 0) {
        xSemaphoreGive(s_mux);
        return false;
    }
    if (found == t->me || t->nodes[found].hops_from_me == 0) {
        out->found = true;
        out->direct = true;
        out->hs = 1;
        xSemaphoreGive(s_mux);
        return true;
    }
    int chain[PKT_TR_MAX_NODES];
    int nch = 0;
    int cur = found;
    bool ok = false;
    for (int guard = 0; guard < PKT_TR_MAX_NODES; ++guard) {
        if (cur == t->me) { ok = true; break; }
        chain[nch++] = cur;
        int best = -1;
        int best_h = 0xFF;
        for (int i = 0; i < PKT_TR_MAX_LINKS; ++i) {
            const pkt_tr_link_t* l = &t->links[i];
            if (!l->used || (l->a != cur && l->b != cur)) continue;
            int o = l->a == cur ? l->b : l->a;
            if (o < 0 || o >= PKT_TR_MAX_NODES || !t->nodes[o].used) continue;
            int h = t->nodes[o].hops_from_me;
            if (o == t->me) { best = o; best_h = 0; break; }
            if (h < t->nodes[cur].hops_from_me && h <= best_h) {
                best = o;
                best_h = h;
            }
        }
        if (best < 0) break;
        cur = best;
    }
    if (cur == t->me) ok = true;
    if (!ok || nch <= 0) {
        xSemaphoreGive(s_mux);
        return false;
    }
    /* chain[0] is the sender; the rest (before me) are repeaters. */
    int hs = 1;
    for (int i = 1; i < nch; ++i) {
        int b = t->nodes[chain[i]].id_bytes;
        if (b > 0 && (i == 1 || b < hs)) hs = b;
    }
    if (hs < 1) hs = 1;
    if (hs > 4) hs = 4;
    int hops = 0;
    for (int i = 1; i < nch; ++i) {
        if ((hops + 1) * hs > PKT_TR_PATH_MAX) break;
        const pkt_tr_node_t* n = &t->nodes[chain[i]];
        int nb = n->id_bytes < hs ? n->id_bytes : hs;
        memcpy(out->path + hops * hs, n->id, (size_t)nb);
        hops++;
    }
    out->found = true;
    out->direct = (hops == 0);
    out->hops = (uint8_t)hops;
    out->hs = (uint8_t)hs;
    xSemaphoreGive(s_mux);
    return true;
}
