// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once
/* Device-side route cache: remembers more repeaters than the radio's contact
 * table, learns a neighbour graph, and feeds route_resolve. Persisted on the
 * msgs FAT at /data/repcache.bin — never NVS. */
#include <stdbool.h>
#include <stdint.h>
#include "app_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RC_MAX_NODES 2000
#define RC_MAX_EDGES 8000
#define RC_NAME_LEN  32

enum {
    RC_F_HAS_POS = 0x01,
    RC_F_PREFIX  = 0x02, /* pubkey is only a prefix (rest zero) */
    RC_F_ON_RADIO = 0x04,
    RC_F_FAV     = 0x08,
};

enum {
    RC_SRC_PATH       = 1,
    RC_SRC_TRACE      = 2,
    RC_SRC_NEIGHBOURS = 3,
    RC_SRC_ADVERT     = 4,
};

typedef struct {
    uint8_t  pubkey[32];
    char     name[RC_NAME_LEN];
    uint8_t  type;
    uint8_t  flags;
    uint8_t  key_len;     /* 1..32 significant bytes */
    int32_t  lat_e6, lon_e6;
    uint32_t last_heard;  /* unix seconds, 0 unknown */
    uint32_t last_advert;
    int8_t   last_snr4;
    uint16_t seen_count;
    uint16_t hop_count;
    uint32_t last_asked;  /* unix: last lazy-discover neighbours request */
} rc_node_t;

typedef struct {
    uint8_t  pubkey[32];
    char     name[RC_NAME_LEN];
    uint8_t  type;
    uint8_t  flags;
    uint8_t  key_len;
    uint8_t  has_pos;
    int32_t  lat_e6, lon_e6;
    uint32_t last_heard;
    int8_t   last_snr4;
    uint16_t seen_count;
    uint16_t hop_count;
} rc_cand_t;

typedef struct {
    bool running;
    bool asking;    /* neighbours request currently in flight */
    int  asked;     /* requests sent this run */
    int  left_s;    /* seconds until the 60-minute cap */
    int  queued;    /* remaining queryable targets */
    int  next_s;    /* seconds until the next ask (0 if due) */
    int  last_n;    /* last result: >=0 neighbours, -1 no reply, -2 none yet */
    char last_name[RC_NAME_LEN];
} rc_lazy_status_t;

void route_cache_start(void);
void route_cache_flush(void);
int  route_cache_n_nodes(void);
int  route_cache_n_edges(void);

void route_cache_upsert_contact(const contact_t* c, bool on_radio);
void route_cache_touch_key(const uint8_t key[32]);
void route_cache_ingest_path(const uint8_t* path, int nbytes, int hs,
                             const uint8_t* from_key, const uint8_t* to_key,
                             int8_t snr4, bool have_snr, uint8_t src);
void route_cache_ingest_trace(const uint8_t* raw, int len);
void route_cache_ingest_neighbours(const uint8_t queried_key[32], const uint8_t* raw, int len);
void route_cache_ingest_path_found(const uint8_t key[32], const uint8_t* raw, int len);
void route_cache_on_deleted(const uint8_t key[32]);
void route_cache_on_contacts_full(void);
void route_cache_ingest_contacts(const app_snapshot_t* snap);

/* Candidates whose key (or stored prefix) starts with hash. */
int  route_cache_lookup_hash(const uint8_t* hash, int bytes, bool relays_only,
                             rc_cand_t* out, int max);
bool route_cache_get(const uint8_t key[32], rc_node_t* out);
/* Name of the unique prefix match (contacts are the caller's problem). */
bool route_cache_name(const uint8_t* prefix, int n, char* out, uint32_t out_len, bool* ambiguous);
int  route_cache_edge_count(const uint8_t* a, int a_n, const uint8_t* b, int b_n);
int8_t route_cache_edge_snr(const uint8_t* a, int a_n, const uint8_t* b, int b_n, bool* have);
uint32_t route_cache_gen(void);

/* Tell lazy discover which hashes were hard to resolve on a recent route. */
void route_cache_note_ambiguous(const uint8_t* hash, int bytes, const uint8_t keys[][32], int n_keys);
void route_cache_note_unknown(const uint8_t* hash, int bytes,
                              const uint8_t* prev_key, const uint8_t* next_key);

/* Lazy discover: user-initiated only. One neighbours request per minute. */
void route_cache_lazy_start(void);
void route_cache_lazy_stop(void);
bool route_cache_lazy_running(void);
void route_cache_lazy_status(rc_lazy_status_t* out);
/* True when a neighbours request may be started (radio online, no in-flight req). */
bool route_cache_req_idle(void);

#ifdef __cplusplus
}
#endif
