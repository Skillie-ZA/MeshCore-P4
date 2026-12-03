// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once
/* Live packet tracer (Cardputer TrafficTracer): last 20 minutes of heard
 * floods, per-node and per-link counts. The model lives in PSRAM; the
 * transport task records packets, the LVGL task snapshots and draws. */
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PKT_TR_MAX_NODES   48
#define PKT_TR_MAX_LINKS   96
#define PKT_TR_WINDOW_MIN  20
#define PKT_TR_BUSY        30   /* packets in the window for full red */
#define PKT_TR_ID_LEN      4
#define PKT_TR_NAME_LEN    32

enum {
    PKT_TR_ME = 0,
    PKT_TR_ROUTER,
    PKT_TR_CLIENT,
};

enum {
    PKT_TR_PENDING = 0,
    PKT_TR_KNOWN,
    PKT_TR_AMBIGUOUS,
    PKT_TR_UNKNOWN,
};

typedef struct {
    uint8_t  id[PKT_TR_ID_LEN];
    uint8_t  id_bytes;
    uint8_t  kind;
    uint8_t  hops_from_me;   /* 0xFF until seen on a path */
    uint8_t  minutes[PKT_TR_WINDOW_MIN];
    uint32_t last_ms;
    uint32_t order;
    uint8_t  lookup;
    uint8_t  has_pos;
    uint8_t  used;
    uint8_t  has_radio;
    int8_t   last_snr4;
    int8_t   last_rssi;
    int32_t  lat_e6, lon_e6;
    char     name[PKT_TR_NAME_LEN];
    uint16_t usage;          /* filled on snapshot: sum of minutes */
} pkt_tr_node_t;

typedef struct {
    uint8_t  a, b;           /* node indexes, a on the sender's side */
    uint8_t  used;
    uint8_t  minutes[PKT_TR_WINDOW_MIN];
    uint16_t usage;          /* filled on snapshot */
} pkt_tr_link_t;

typedef struct {
    pkt_tr_node_t nodes[PKT_TR_MAX_NODES];
    pkt_tr_link_t links[PKT_TR_MAX_LINKS];
    int      me;             /* -1 before the first packet */
    int      packets;        /* floods in the window (approx) */
    int      packets_hops[7]; /* floods whose originator is this many hops from you; [0] unused */
    uint32_t version;
    uint32_t now_ms;
} pkt_tr_snap_t;

void pkt_tracer_init(void);
/* Called from the MC_PUSH_LOG_RX (0x88) handler. Does not consume the RX-log
 * ring (Find My still uses ble_transport_next_rx_log()). */
void pkt_tracer_on_rx(const uint8_t* raw, int len, int8_t snr4, int8_t rssi);
void pkt_tracer_advance(uint32_t now_ms);
void pkt_tracer_clear(void);
void pkt_tracer_snapshot(pkt_tr_snap_t* out);
uint32_t pkt_tracer_version(void);
int  pkt_tracer_next_pending(void);
void pkt_tracer_resolve(int node, const char* name, int candidates,
                        bool has_pos, int32_t lat_e6, int32_t lon_e6);
/* 0xRRGGBB, green (quiet) to red (BUSY packets in the window). */
uint32_t pkt_tracer_heat(int usage);

/* Reconstruct a repeater path from a sender id toward this radio, using the
 * last 20 minutes of heard floods. hops/path are the repeaters only (not the
 * sender or me). direct means the sender was heard with no repeater. */
#define PKT_TR_PATH_MAX 64
typedef struct {
    bool    found;
    bool    direct;
    uint8_t hops;
    uint8_t hs;
    uint8_t path[PKT_TR_PATH_MAX];
} pkt_tr_path_t;
bool pkt_tracer_path_from(const uint8_t* id, int id_bytes, pkt_tr_path_t* out);

#ifdef __cplusplus
}
#endif
