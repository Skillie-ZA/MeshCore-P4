// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once
/* Turn a received message's hop hashes into named points (Cardputer MESSAGING-10).
 * Hashes are matched to contacts by public-key prefix; only repeaters, rooms and
 * sensors count, because those are the nodes that appear in a path. */
#include <stdint.h>
#include <stdbool.h>
#include "app_state.h"
#include "ble_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    ROUTE_HOP_ENDPOINT = 0,
    ROUTE_HOP_SINGLE,
    ROUTE_HOP_AMBIGUOUS,
    ROUTE_HOP_UNKNOWN,
};

#define ROUTE_NAME_LEN     32
#define ROUTE_MAX_HOPS     MC_ROUTE_MAX
#define ROUTE_MAX_POINTS   (ROUTE_MAX_HOPS + 2)
#define ROUTE_MAX_CANDIDATES 8

typedef struct {
    uint8_t  state;
    uint8_t  candidates;
    uint8_t  hash[4];
    uint8_t  hash_bytes;
    uint8_t  pubkey[32];
    uint8_t  has_key;
    uint8_t  has_pos;
    int32_t  lat_e6, lon_e6;
    char     name[ROUTE_NAME_LEN];
    uint8_t  conf;     /* 0..100, hop confidence after chain scoring */
} route_point_t;

typedef struct {
    const char*    name;
    const uint8_t* pubkey;   /* 32 bytes, or NULL */
    bool           has_pos;
    int32_t        lat_e6, lon_e6;
} route_end_t;

typedef struct {
    route_point_t points[ROUTE_MAX_POINTS];
    int  count;
    int  hops;       /* hop count from the message, if known */
    int  held;       /* hops we have hashes for */
    int  not_held;   /* hops the radio reported but the stored path does not have */
    int  placed;     /* hops (not endpoints) with a position */
    int  ambiguous;
    int  unknown;
    bool have_route; /* a route record was found for this message */
    bool direct;     /* heard with no repeater path */
} resolved_route_t;

/* rt may be NULL when the hop list was not kept (restart, old message).
 * have_meta / meta_hops come from MC_IN_KNOWN / MC_IN_HOPS (0xFF = direct). */
void route_resolve(const mc_route_t* rt, bool have_meta, int meta_hops,
                   const route_end_t* start, const route_end_t* end,
                   const app_snapshot_t* snap, resolved_route_t* out);

/* Contacts whose public-key prefix matches hash (1..4 bytes).
 * relays_only: only repeaters, rooms and sensors (nodes that appear in a path).
 * Returns the number found (may be greater than max); writes up to max into out. */
int route_lookup_hash(const app_snapshot_t* snap, const uint8_t* hash, int bytes,
                      bool relays_only, const contact_t** out, int max);
/* Channels whose secret hashes to this 1-byte id (SHA-256 of the 16-byte secret). */
int route_lookup_channel(const app_snapshot_t* snap, uint8_t hash,
                         const channel_t** out, int max);

/* One-shot: resolve a short fake route on the calling task (the LVGL
 * task stack is 32 KB; this proves chain_select no longer overflows it). */
void route_resolve_stack_probe(const app_snapshot_t* snap);


#ifdef __cplusplus
}
#endif
