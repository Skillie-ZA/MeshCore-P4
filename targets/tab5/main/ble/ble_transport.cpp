// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
#include <sys/time.h>
#include <stdlib.h>
#include "ble_transport.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include <time.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "os/os_mbuf.h"

#include "mbedtls/sha256.h"
#include "mbedtls/aes.h"
#include "esp_random.h"

#include "app_state.h"
#include "mc_proto.h"
#include "route_cache.h"
#include "settings.h"
#include "pkt_tracer.h"
#ifdef UI_HAS_MBUS
#include "serial_link.h"
#include "native_node.h"
#include "ext_power.h"
#endif

static const char* TAG = "mc-ble";

/* Declared by NimBLE's store config, not by the public header. */
extern "C" void ble_store_config_init(void);

/* Nordic UART, little-endian on the air. */
static const ble_uuid128_t k_svc = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);
static const ble_uuid128_t k_rx = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);
static const ble_uuid128_t k_tx = BLE_UUID128_INIT(
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);
static const ble_uuid16_t k_cccd = BLE_UUID16_INIT(0x2902);

enum {
    MODE_IDLE = 0,
    MODE_SCAN,
    MODE_CONNECT,
};

enum {
    WAIT_NONE = 0,
    WAIT_SELF,
    WAIT_DEV,
    WAIT_TIME,
    WAIT_CONTACTS,
    WAIT_CHANNEL,
    WAIT_SET_CHAN,
    WAIT_SYNC,
    WAIT_ONE,
    WAIT_CONTACT1,  /* CMD_GET_CONTACT_BY_KEY: one contact frame (or ERR) */
};

enum {
    Q_APP_START = 1,
    Q_DEVINFO,
    Q_SET_TIME,
    Q_CONTACTS,
    Q_CHANNEL,
    Q_SET_CHANNEL,
    Q_SYNC,
    Q_BATT,
    Q_ADVERT,
    Q_SEND_CHAN,
    Q_SEND_DM,
    Q_RESET_PATH,
    Q_REMOVE,
    Q_SHARE,
    Q_GET_VARS,
    Q_TELEM,
    Q_SET_GPS,
    Q_ADVERT_MODE,  /* arg 1 = flood */
    Q_SET_LATLON,
    Q_SET_NAME,
    Q_SET_RADIO,
    Q_SET_TX,
    Q_SET_PATH,
    Q_REQ,          /* remote request, arg = RQ_* */
    Q_SEND_CHAN_DATA, /* group datagram: arg = channel, a = data_type, data/dlen = payload */
    Q_SET_OTHER,    /* c = manual_add, d = telemetry modes byte, e = adv_loc, arg = multi_acks */
    Q_FLAGS_GET,    /* key, c = mask, e = value: read the contact, then Q_FLAGS_PUT */
    Q_FLAGS_PUT,    /* write s_flag_frame (CMD_ADD_UPDATE_CONTACT) */
    Q_PUT_TIME,     /* CMD_SET_DEVICE_TIME: board clock -> radio (serial companion) */
    Q_LOGOUT,       /* CMD_LOGOUT: local only, stops the radio's keep-alive for that login */
};

#define Q_MAX 16
/* Working companions request 185. The radio's own cap is about 176, and a
 * contact frame is 136 bytes, so the payload that fits in 185 is enough.
 * A 512-byte offer does not fit this controller's 255-byte ACL buffer. */
#define MC_ATT_MTU 185
#define MC_NOTIFY_MAX (MC_ATT_MTU - 3)

typedef struct {
    uint16_t len;
    uint8_t  data[MC_NOTIFY_MAX];
} notify_slot_t;

/* Notify ring in PSRAM: the radio can burst a backlog (and contact list)
 * faster than the pump can run. The old 64-slot internal queue dropped
 * frames ('notify queue full, dropped N'). 1024 x 184 B is ~188 KB in PSRAM. */
#define NQ_CAP 1024
static notify_slot_t* s_nq;
static volatile uint16_t s_nq_w, s_nq_r;
static portMUX_TYPE s_nq_mux = portMUX_INITIALIZER_UNLOCKED;

typedef struct {
    uint8_t  cmd;
    uint8_t  arg;
    uint8_t  prefix[6];
    char     text[MC_TEXT_LEN];
    uint32_t id;         /* message id for sends */
    uint32_t ts;         /* original timestamp, kept on retries */
    uint8_t  attempt;
    uint8_t  key[32];    /* full public key for key commands / DMs */
    uint8_t  secret[16]; /* raw channel secret */
    bool     raw_secret;
    uint8_t  data[64];   /* trace path / contact out path */
    uint8_t  dlen;
    int32_t  a, b;       /* lat/lon, freq/bw ... */
    uint8_t  c, d;       /* sf/cr, path byte, contact type ... */
    uint8_t  e;          /* contact flags */
    uint32_t u;          /* contact last advert */
} q_item_t;

/* Direct messages waiting for RESP_SENT and then the ACK push. */
#define DM_TRIES 3
typedef struct {
    bool     used;
    uint32_t id;
    uint8_t  key[32];
    uint32_t ts;
    uint8_t  attempt;
    uint32_t ack;
    int64_t  deadline_us; /* 0 = waiting for RESP_SENT */
    char     text[MC_TEXT_LEN];
} dm_pending_t;
static dm_pending_t s_dm[8];
static q_item_t     s_last_item;
static dm_pending_t* dm_find(uint32_t id);

static struct {
    uint16_t conn;
    uint16_t svc_start;
    uint16_t svc_end;
    uint16_t rx_handle;
    uint16_t tx_handle;
    uint16_t cccd_handle;
} s_link;

/* The C6's first connection handle is 0. A test of s_link.conn treats that
 * as "no link", so pairing never starts and a later connect returns EDONE. */
static bool s_up;

static struct {
    bool     have;
    uint8_t  addr[6];
    uint8_t  addr_type;
    uint32_t pin;
    char     name[MC_NAME_LEN];
    bool     pin_failed;
} s_target;

static QueueHandle_t s_cmds;
static int           s_wait;
static int64_t       s_wait_deadline;
static int           s_mode;
static bool          s_ready;
static bool          s_online;
static bool          s_need_sync;
static bool          s_sync_armed;
static bool          s_contacts_started;
static int8_t        s_gps = -1; /* -1 unknown, 0 none, 1 off, 2 on */
static int32_t       s_time_corr_s; /* board - radio, seconds, for the SET-time log */
static int           s_sync_miss;
static int           s_sync_got;     /* messages pulled in the current drain */
static bool          s_sync_drain;   /* one-at-a-time SYNC_NEXT until NO_MORE */
static bool          s_sync_report;  /* log the count when this drain ends */
static bool          s_tx_retry;
static int           s_tx_retry_n;
static int64_t       s_tx_retry_us;
static bool          s_write_inflight; /* GATT write awaiting write_cb */
static bool          s_need_contacts;
static bool          s_reconnect;
#ifdef UI_HAS_MBUS
static int           s_radio_if = -1; /* RADIO_IF_*; -1 until read from NVS */
static int radio_if_now(void)
{
    if (s_radio_if < 0) s_radio_if = settings_get_radio_if();
    return s_radio_if;
}
/* "Local detect": true once the SX1262 answered and the in-process node is the radio.
 * Local picked but nothing found: false, and the Bluetooth companion is used instead. */
static bool          s_local_active;
static bool local_detect(void)
{
    native_probe_t p;
    bool found = native_radio_probe(&p);
    ESP_LOGI(TAG, "local detect: %s", p.detail);
#if NATIVE_SELFTEST_NO_RADIO
    if (!found) { ESP_LOGW(TAG, "SELFTEST: pretending the SX1262 was found"); return true; }
#endif
    return found;
}
#endif

#ifdef UI_HAS_MBUS
static bool ble_allowed(void) { return !radio_if_is_serial(radio_if_now()) && !s_local_active; }
#else
static bool ble_allowed(void) { return true; }
#endif

#ifdef UI_HAS_MBUS
static bool serial_time_push(void) { return radio_if_is_serial(radio_if_now()) || s_local_active; }
#else
static bool serial_time_push(void) { return false; }
#endif

/* Trust a clock only from 2025-01-01 00:00:00 UTC onwards. */
static bool time_is_valid(time_t t) { return t >= 1735689600; }

#ifdef UI_HAS_MBUS
static void serial_bringup(void);
#endif

static bool          s_connecting;
static bool          s_need_security;
static bool          s_bonded;
static bool          s_passkey_sent;
static bool          s_await_pin;
static bool          s_need_scan;
static int           s_sec_tries;
static int64_t       s_connect_us;
static int64_t       s_sec_us;
static int64_t       s_sec_retry_us;
static uint8_t       s_max_channels;
static bool          s_chan_walk;
static bool          s_chan_done;
static uint8_t       s_chan_idx;
static uint8_t       s_chan_limit;
static uint8_t       s_chan_tries;          /* timeouts on the slot being walked */
static uint64_t      s_chan_redo;           /* slots to (re)read after the walk: missed or rescan */
static uint8_t       s_chan_redo_tries[MC_MAX_CHANNELS];
static int           s_chan_late = -1;      /* slot of the one-off read in flight, -1 none */
static int64_t       s_chan_redo_us;        /* next one-off read not before */
static uint8_t       s_set_idx;
static int64_t       s_last_sync_us;
static bool          s_arm_boot;
static bool          s_need_subscribe;
static bool          s_discovering;
static bool          s_connect_after_scan;
static int64_t       s_disc_us;
static int64_t       s_sub_us;
static int           s_sub_tries;
static int           s_sub_token;
static bool          s_give_up;
static TaskHandle_t  s_pump;
static ble_addr_t    s_peer;
static bool          s_have_peer;
static volatile bool s_mtu_done;
static volatile bool s_encrypted;
static uint16_t      s_mtu;
static int           s_mtu_tries;
static int64_t       s_mtu_us;
static int           s_boot_queued;
static int           s_setup_fails;
static int64_t       s_retry_us;
static int           s_retry_shift;

static int gap_event(struct ble_gap_event* event, void* arg);
static void request_mtu(void);

/* ---------- remote request state (read by the UI) ---------- */
static portMUX_TYPE s_req_mux = portMUX_INITIALIZER_UNLOCKED;
static mc_req_t     s_req;
static uint32_t     s_req_ids;
static int64_t      s_req_deadline;
static int64_t      s_req_start_us;

#define CLI_LOG 40
static cli_line_t   s_cli[CLI_LOG];
static int          s_cli_n;
static volatile uint32_t s_cli_gen;

/* Group datagrams heard (RESP 27), handed to the UI thread. RAM only. */
#define RXL_RING 16
static rx_log_t     s_rxl_ring[RXL_RING];
static int          s_rxl_head, s_rxl_tail;
/* bit 9 = heard live on the air, bit 8 = valid, bits 0..7 = SNR x4. One word, so the UI can read it. */
static volatile uint32_t s_last_snr_pack;

static void note_last_snr(int8_t snr4, bool live)
{
    uint32_t cur = s_last_snr_pack;
    if (!live && (cur & 0x200u)) return; /* a packet on the air wins over a queued text frame */
    s_last_snr_pack = (live ? 0x200u : 0u) | 0x100u | (uint8_t)snr4;
}

/* Route of received text messages: the radio's RX log (0x88) carries the raw packet with the path (hop
 * hashes of the repeaters it came through); the message frame that follows only has SNR and path length.
 * Text packets from the log wait in a PSRAM ring for 20 minutes and are matched to a message frame by
 * packet type, hop count and (DMs) the sender's 1-byte hash; SNR is used to break ties. Once matched,
 * the route is kept in a PSRAM cache by message id for at least 20 minutes, and longer while there is
 * room (not just 64 short-lived RAM slots). */
typedef struct {
    uint8_t  pt, route, hops, hs, n, src;
    int8_t   snr4;
    bool     used;
    int64_t  t_us;
    uint8_t  path[MC_ROUTE_MAX];
} rx_txt_t;
#define RXT_RING      48
#define RXT_KEEP_US   (20LL * 60 * 1000000)
#define MROUTE_N      256
#define MROUTE_KEEP_MS (20u * 60u * 1000u)
static rx_txt_t*    s_rxt;
static int          s_rxt_head;
static mc_route_t*  s_mroute;

static void mroute_init(void)
{
    if (s_mroute && s_rxt) return;
    if (!s_rxt)
        s_rxt = (rx_txt_t*)heap_caps_calloc(RXT_RING, sizeof(rx_txt_t), MALLOC_CAP_SPIRAM);
    if (!s_mroute)
        s_mroute = (mc_route_t*)heap_caps_calloc(MROUTE_N, sizeof(mc_route_t), MALLOC_CAP_SPIRAM);
}

static void rxt_note(const uint8_t* d, int len, int8_t snr4)
{
    if (len < 3) return;
    uint8_t route = d[0] & 3, pt = (d[0] >> 2) & 15;
    if (pt != 2 && pt != 5) return; /* TXT_MSG (DM) / GRP_TXT (channel) */
    int i = 1;
    if (route == 0 || route == 3) i += 4; /* transport codes */
    if (i >= len) return;
    uint8_t pl = d[i++];
    int hops = pl & 63, hs = (pl >> 6) + 1, nb = hops * hs;
    int avail = len - i;
    if (avail < 0) return;
    /* A truncated 0x88 frame still yields the hops that arrived, rather than nothing. */
    if (nb > avail) nb = (hs > 0) ? (avail / hs) * hs : 0;
    if (nb > MC_ROUTE_MAX) nb = (hs > 0) ? (MC_ROUTE_MAX / hs) * hs : 0;
    mroute_init();
    if (!s_rxt) return;
    rx_txt_t x = {};
    x.pt = pt; x.route = route; x.hops = (uint8_t)hops; x.hs = (uint8_t)hs; x.snr4 = snr4; x.used = false;
    x.n = (uint8_t)nb;
    if (nb > 0) memcpy(x.path, d + i, (size_t)nb);
    int pay = i + hops * hs; /* payload starts after the advertised path, even if we truncated */
    x.src = (pay + 1 < len) ? d[pay + 1] : 0; /* DM payload: dest hash, src hash, ... */
    x.t_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_req_mux);
    s_rxt[s_rxt_head] = x;
    s_rxt_head = (s_rxt_head + 1) % RXT_RING;
    portEXIT_CRITICAL(&s_req_mux);
}

/* raw_path_len: from the message frame (0xFF = came by a direct route). have_path false: hop
 * count is unknown (an older frame); then a unique type/src match is enough. */
static bool rxt_match(bool dm, bool have_path, uint8_t raw_path_len, int8_t snr4, bool have_snr, uint8_t src, mc_route_t* out)
{
    mroute_init();
    if (!s_rxt) return false;
    bool got = false;
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_req_mux);
    int best_exact = -1, best_loose = -1, n_exact = 0, n_loose = 0;
    for (int k = 1; k <= RXT_RING; ++k) {
        int idx = (s_rxt_head - k + RXT_RING) % RXT_RING;
        rx_txt_t* x = &s_rxt[idx];
        if (!x->t_us || x->used || now - x->t_us > RXT_KEEP_US) continue;
        if (x->pt != (dm ? 2 : 5)) continue;
        if (have_path) {
            if (raw_path_len == 0xFF) { if (x->route != 2) continue; }
            else if (x->route == 2 || x->hops != (raw_path_len & 63)) continue;
        }
        if (dm && x->src != src) continue;
        n_loose++;
        if (best_loose < 0) best_loose = idx;
        if (!have_snr || x->snr4 == snr4) {
            n_exact++;
            if (best_exact < 0) best_exact = idx;
        }
    }
    int pick = -1;
    if (n_exact > 0) pick = best_exact;           /* newest exact (SNR + hops + src) */
    else if (!have_snr && n_loose > 0) pick = best_loose;
    else if (n_loose == 1) pick = best_loose;     /* only one candidate: allow an SNR mismatch */
    if (pick >= 0) {
        rx_txt_t* x = &s_rxt[pick];
        x->used = true;
        memset(out, 0, sizeof(*out));
        out->n = x->route == 2 ? 0 : x->n; /* a direct packet's path field is the remaining route, empty on arrival */
        out->hs = x->hs ? x->hs : 1;
        out->hops = x->route == 2 ? 0xFF : x->hops;
        out->snr4 = x->snr4;
        out->source = MC_ROUTE_FROM_LOG;
        out->t_ms = (uint32_t)(x->t_us / 1000);
        if (out->n) memcpy(out->path, x->path, out->n);
        got = true;
    }
    portEXIT_CRITICAL(&s_req_mux);
    return got;
}

static void mroute_put(uint32_t id, const mc_route_t* r)
{
    if (!id || !r) return;
    mroute_init();
    if (!s_mroute) return;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    portENTER_CRITICAL(&s_req_mux);
    int slot = -1, oldest = -1, stale = -1;
    for (int i = 0; i < MROUTE_N; ++i) {
        mc_route_t* e = &s_mroute[i];
        if (e->id == id) { slot = i; break; }
        if (!e->id || !e->t_ms) {
            if (slot < 0) slot = i;
            continue;
        }
        if (oldest < 0 || (int32_t)(e->t_ms - s_mroute[oldest].t_ms) < 0) oldest = i;
        if (now - e->t_ms >= MROUTE_KEEP_MS) {
            if (stale < 0 || (int32_t)(e->t_ms - s_mroute[stale].t_ms) < 0) stale = i;
        }
    }
    if (slot < 0) slot = (stale >= 0) ? stale : oldest; /* keep entries past 20 min until the table is full */
    if (slot >= 0) {
        s_mroute[slot] = *r;
        s_mroute[slot].id = id;
        if (!s_mroute[slot].t_ms) s_mroute[slot].t_ms = now;
    }
    mc_route_t keep = {};
    if (slot >= 0) keep = s_mroute[slot];
    portEXIT_CRITICAL(&s_req_mux);
    if (slot >= 0 && keep.n > 0 && keep.hs > 0)
        route_cache_ingest_path(keep.path, keep.n, keep.hs, nullptr, nullptr,
                                keep.snr4, keep.snr4 != 0, 1 /* RC_SRC_PATH */);
}

/* ---------- "Heard by N": repeaters heard relaying our own posts / DMs (RAM only) ----------
 * After we send, the RX log (0x88) shows the same packet coming back from repeaters that relayed it.
 * Channel posts are recognised exactly: the first AES block decrypted with the channel key holds our
 * timestamp. DMs (key not known to the board) by dest/src hash and ciphertext size, then by identical
 * payload bytes. One entry per repeater (last hop hash; for direct routes the hop from the contact's path). */
#define HEARD_N 16
#define HEARD_WINDOW_US (30LL * 1000000)
typedef struct {
    uint32_t id;
    bool     used, dm, expired, unconfirmed, have_sig, have_key;
    uint8_t  chan, dest, src;
    uint8_t  key[16];
    uint16_t enc_len;
    uint32_t ts, sig;
    int64_t  t0_us;
    int8_t   path_len; uint8_t path_hs; uint8_t path[16]; /* DM contact's out path (direct routes) */
    mc_heard_t h;
} heard_t;
static heard_t  s_heard[HEARD_N];
static int      s_heard_head;
static volatile uint32_t s_heard_gen;
static uint8_t  s_chan_key[64][16];
static uint64_t s_chan_key_have;

static uint32_t fnv32(const uint8_t* p, int n)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

static void heard_start(const heard_t* e)
{
    portENTER_CRITICAL(&s_req_mux);
    int slot = -1;
    for (int i = 0; i < HEARD_N; ++i) if (s_heard[i].used && s_heard[i].id == e->id) { slot = i; break; }
    if (slot < 0) { slot = s_heard_head; s_heard_head = (s_heard_head + 1) % HEARD_N; s_heard[slot] = *e; }
    s_heard[slot].used = true;
    s_heard[slot].t0_us = esp_timer_get_time();
    s_heard_gen++;
    portEXIT_CRITICAL(&s_req_mux);
}

/* the packet is (re)transmitted now: new window, and a DM retry is a new packet */
static void heard_dispatch(uint32_t id)
{
    portENTER_CRITICAL(&s_req_mux);
    for (auto& e : s_heard)
        if (e.used && e.id == id) { e.t0_us = esp_timer_get_time(); e.expired = false; e.have_sig = false; s_heard_gen++; break; }
    portEXIT_CRITICAL(&s_req_mux);
}

static void heard_unconfirmed(uint32_t id)
{
    portENTER_CRITICAL(&s_req_mux);
    for (auto& e : s_heard) if (e.used && e.id == id) { e.unconfirmed = true; e.h.unconfirmed = true; s_heard_gen++; break; }
    portEXIT_CRITICAL(&s_req_mux);
}

static void heard_note(const uint8_t* d, int len, int8_t snr4)
{
    if (len < 3) return;
    uint8_t route = d[0] & 3, pt = (d[0] >> 2) & 15;
    if (pt != 2 && pt != 5) return;
    int i = 1;
    if (route == 0 || route == 3) i += 4;
    if (i >= len) return;
    uint8_t pl = d[i++];
    int hops = pl & 63, hs = (pl >> 6) + 1, nb = hops * hs;
    if (i + nb > len) return;
    const uint8_t* path = d + i;
    const uint8_t* pay = d + i + nb;
    int plen = len - i - nb;
    bool direct = route == 2 || route == 3;
    if (!direct && hops == 0) return; /* nobody relayed it */
    int64_t now = esp_timer_get_time();
    static heard_t cand[HEARD_N];
    int nc = 0;
    portENTER_CRITICAL(&s_req_mux);
    for (auto& e : s_heard)
        if (e.used && !e.expired && now - e.t0_us < HEARD_WINDOW_US && e.dm == (pt == 2)) cand[nc++] = e;
    portEXIT_CRITICAL(&s_req_mux);
    for (int c = 0; c < nc; ++c) {
        heard_t* e = &cand[c];
        bool match = false;
        uint32_t sig = fnv32(pay, plen);
        if (!e->dm) {
            if (!e->have_key || plen < 3 + 16) continue;
            uint8_t out[16];
            mbedtls_aes_context aes;
            mbedtls_aes_init(&aes);
            mbedtls_aes_setkey_dec(&aes, e->key, 128);
            mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, pay + 3, out);
            mbedtls_aes_free(&aes);
            uint32_t ts = (uint32_t)out[0] | ((uint32_t)out[1] << 8) | ((uint32_t)out[2] << 16) | ((uint32_t)out[3] << 24);
            match = ts == e->ts && (out[4] >> 2) == 0;
        } else {
            if (plen < 4 + 16 || pay[0] != e->dest || pay[1] != e->src) continue;
            if (e->have_sig) match = sig == e->sig;
            else match = plen - 4 == e->enc_len;
        }
        if (!match) continue;
        /* who relayed it */
        mc_heard_rep_t r = {};
        r.snr4 = snr4;
        if (!direct) {
            r.hs = (uint8_t)(hs > 4 ? 4 : hs);
            memcpy(r.hash, path + (hops - 1) * hs, r.hs);
        } else {
            int L = e->path_len > 0 ? e->path_len : 0, k = L - hops - 1; /* hops = remaining route */
            if (L && k >= 0 && (k + 1) * e->path_hs <= (int)sizeof(e->path)) {
                r.hs = (uint8_t)(e->path_hs > 4 ? 4 : e->path_hs);
                memcpy(r.hash, e->path + k * e->path_hs, r.hs);
            } else { r.hs = 0; r.hash[0] = (uint8_t)hops; } /* unknown hop: keyed by remaining hops */
        }
        bool upgrade = false;
        portENTER_CRITICAL(&s_req_mux);
        for (auto& x : s_heard) {
            if (!x.used || x.id != e->id) continue;
            if (x.dm && !x.have_sig) { x.have_sig = true; x.sig = sig; }
            int j = 0;
            for (; j < x.h.n; ++j)
                if (x.h.rep[j].hs == r.hs && memcmp(x.h.rep[j].hash, r.hash, r.hs ? r.hs : 1) == 0) break;
            if (j < x.h.n) { if (r.snr4 > x.h.rep[j].snr4) x.h.rep[j].snr4 = r.snr4; }
            else if (x.h.n < MC_HEARD_MAX) x.h.rep[x.h.n++] = r;
            else x.h.more++;
            upgrade = !x.dm;
            s_heard_gen++;
            break;
        }
        portEXIT_CRITICAL(&s_req_mux);
        ESP_LOGI(TAG, "own %s %08lx relayed (hops %d, snr %.1f)", e->dm ? "dm" : "post", (unsigned long)e->id, hops, snr4 / 4.0);
        if (upgrade) { /* a repeater relayed it, so it went out even if the radio's OK was missed */
            mc_msg_t m;
            if (app_state_get_msg(e->id, &m) && m.status == MC_ST_SENDING) app_state_update_msg(e->id, MC_ST_SENT, 0, 0);
        }
        break;
    }
}

/* window ends; a channel post the radio never confirmed stops showing "Sending..." */
static void heard_tick(void)
{
    int64_t now = esp_timer_get_time();
    uint32_t chk[HEARD_N];
    int n = 0;
    portENTER_CRITICAL(&s_req_mux);
    for (auto& e : s_heard) {
        if (!e.used || e.expired) continue;
        if (now - e.t0_us >= HEARD_WINDOW_US) { e.expired = true; e.h.expired = true; s_heard_gen++; }
        else if (!e.dm && now - e.t0_us > 15LL * 1000000) chk[n++] = e.id;
    }
    portEXIT_CRITICAL(&s_req_mux);
    for (int i = 0; i < n; ++i) {
        mc_msg_t m;
        if (app_state_get_msg(chk[i], &m) && m.status == MC_ST_SENDING) {
            ESP_LOGW(TAG, "post %08lx: no reply from the radio in 15 s, shown as Sent?", (unsigned long)chk[i]);
            heard_unconfirmed(chk[i]);
            app_state_update_msg(chk[i], MC_ST_SENT, 0, 0);
        }
    }
}

bool ble_transport_msg_heard(uint32_t id, mc_heard_t* out)
{
    bool got = false;
    if (!id) return false;
    portENTER_CRITICAL(&s_req_mux);
    for (auto& e : s_heard)
        if (e.used && e.id == id) { if (out) { *out = e.h; out->tracking = true; out->expired = e.expired; out->unconfirmed = e.unconfirmed; } got = true; break; }
    portEXIT_CRITICAL(&s_req_mux);
    return got;
}
uint32_t ble_transport_heard_gen(void) { return s_heard_gen; }

bool ble_transport_msg_route(uint32_t id, mc_route_t* out)
{
    bool got = false;
    if (!id) return false;
    mroute_init();
    if (!s_mroute) return false;
    portENTER_CRITICAL(&s_req_mux);
    for (int i = 0; i < MROUTE_N; ++i)
        if (s_mroute[i].id == id) { if (out) *out = s_mroute[i]; got = true; break; }
    portEXIT_CRITICAL(&s_req_mux);
    return got;
}

void ble_transport_msg_route_put(uint32_t id, const mc_route_t* r)
{
    mroute_put(id, r);
}

bool ble_transport_msg_route_fill(uint32_t id, bool dm, uint8_t src_hash,
                                  bool have_meta, uint8_t meta_hops,
                                  int8_t snr4, bool have_snr, mc_route_t* out)
{
    if (!id) return false;
    mc_route_t rt = {};
    if (ble_transport_msg_route(id, &rt)) {
        if (out) *out = rt;
        return true;
    }
    uint8_t path_len = have_meta ? meta_hops : 0;
    if (rxt_match(dm, have_meta, path_len, snr4, have_snr, src_hash, &rt)) {
        rt.id = id;
        mroute_put(id, &rt);
        if (out) *out = rt;
        return true;
    }
    if (have_meta && meta_hops == 0xFF) {
        memset(&rt, 0, sizeof(rt));
        rt.id = id;
        rt.hs = 1;
        rt.hops = 0xFF;
        rt.snr4 = snr4;
        rt.source = MC_ROUTE_FROM_LOG;
        mroute_put(id, &rt);
        if (out) *out = rt;
        return true;
    }
    return false;
}
#define CD_RING 16
static chan_data_t  s_cd_ring[CD_RING];
static int          s_cd_head, s_cd_tail;
static volatile uint32_t s_cd_ok, s_cd_fail;

static void req_set_state(uint8_t st)
{
    portENTER_CRITICAL(&s_req_mux);
    s_req.state = st;
    s_req.seq++;
    portEXIT_CRITICAL(&s_req_mux);
}

static void req_done(uint8_t st, const uint8_t* data, int len)
{
    portENTER_CRITICAL(&s_req_mux);
    if (len > (int)sizeof(s_req.data)) len = sizeof(s_req.data);
    if (len < 0) len = 0;
    if (len) memcpy(s_req.data, data, (size_t)len);
    s_req.len = (uint16_t)len;
    s_req.state = st;
    s_req.rtt_ms = (uint32_t)((esp_timer_get_time() - s_req_start_us) / 1000);
    s_req.seq++;
    portEXIT_CRITICAL(&s_req_mux);
}

static bool req_waiting(uint8_t kind)
{
    return s_req.kind == kind && (s_req.state == RS_WAITING || s_req.state == RS_QUEUED);
}

static void cli_log(const uint8_t prefix[6], bool out, const char* text)
{
    portENTER_CRITICAL(&s_req_mux);
    if (s_cli_n == CLI_LOG) { memmove(&s_cli[0], &s_cli[1], sizeof(cli_line_t) * (CLI_LOG - 1)); s_cli_n--; }
    cli_line_t* l = &s_cli[s_cli_n++];
    memcpy(l->prefix, prefix, 6);
    l->out = out;
    l->ts = (uint32_t)time(nullptr);
    size_t i = 0;
    for (; text && text[i] && i + 1 < sizeof(l->text); ++i) l->text[i] = text[i];
    l->text[i] = 0;
    s_cli_gen++;
    portEXIT_CRITICAL(&s_req_mux);
}

/* Own-radio command results for the UI ("saved" / "refused"). */
static volatile uint32_t s_op_gen;
static volatile int      s_op_ok;
/* contact flag writes */
static uint8_t           s_flag_key[32];
static uint8_t           s_flag_mask, s_flag_val, s_flag_new;
static uint8_t           s_flag_frame[144];
static int               s_flag_len;
static volatile uint32_t s_flag_ok, s_flag_fail, s_flag_gen;
static volatile int      s_flag_pending;
static uint16_t s_cf_n, s_cf_b, s_cf_l, s_cf_e;
static char     s_cf_names[200];
static void flag_result(bool ok, const char* why)
{
    if (ok) s_flag_ok++; else s_flag_fail++;
    if (s_flag_pending > 0) s_flag_pending--;
    s_flag_gen++;
    ESP_LOGI(TAG, "contact flags %02x%02x%02x: %s (%s)", s_flag_key[0], s_flag_key[1], s_flag_key[2], ok ? "saved" : "failed", why);
}

static void kick(void)
{
    if (s_pump) xTaskNotifyGive(s_pump);
}

static void copy_fit(char* dst, size_t cap, const char* src)
{
    if (!dst || cap == 0) return;
    if (!src) src = "";
    size_t i = 0;
    for (; i + 1 < cap && src[i]; ++i) dst[i] = src[i];
    dst[i] = 0;
}

static bool contains_meshcore(const char* name)
{
    char buf[MC_NAME_LEN];
    int n = 0;
    for (; name[n] && n + 1 < (int)sizeof(buf); ++n) {
        char c = name[n];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        buf[n] = c;
    }
    buf[n] = 0;
    return strstr(buf, "meshcore") != nullptr;
}

static void q_push(const q_item_t* item)
{
    if (s_cmds) xQueueSend(s_cmds, item, 0);
    kick();
}

static void q_simple(uint8_t cmd, uint8_t arg)
{
    q_item_t it = {};
    it.cmd = cmd;
    it.arg = arg;
    q_push(&it);
}

static void remember_radio(void)
{
    if (!s_target.have) return;
    saved_device_t dev = {};
    memcpy(dev.addr, s_target.addr, 6);
    dev.addr_type = s_target.addr_type;
    snprintf(dev.name, sizeof(dev.name), "%s", s_target.name[0] ? s_target.name : "MeshCore");
    snprintf(dev.pin, sizeof(dev.pin), "%06u", (unsigned)(s_target.pin % 1000000));
    settings_set_active(&dev);
    ESP_LOGI(TAG, "remembered %s", dev.name);
}

static void show_connected(void)
{
    char buf[48];
    if (s_target.name[0]) snprintf(buf, sizeof(buf), "CONNECTED  %s", s_target.name);
    else snprintf(buf, sizeof(buf), "CONNECTED");
    app_state_set_conn(CONN_ONLINE, buf);
}

static void show_connecting(void)
{
    char buf[48];
    if (s_target.name[0]) snprintf(buf, sizeof(buf), "CONNECTING  %s", s_target.name);
    else snprintf(buf, sizeof(buf), "CONNECTING");
    app_state_set_conn(CONN_CONNECTING, buf);
}

static void mark_online(void)
{
    if (!s_online) {
        s_online = true;
        if (ble_allowed()) remember_radio();
    }
    show_connected();
}

static void enqueue_boot(void)
{
    s_wait = WAIT_NONE;
    s_sync_armed = false;
    s_contacts_started = true;
    s_sync_miss = 0;
    s_need_sync = false;
    s_sync_drain = false;
    s_sync_got = 0;
    s_sync_report = false;
    s_tx_retry = false;
    s_tx_retry_n = 0;
    s_write_inflight = false;
    if (s_cmds) xQueueReset(s_cmds);
    s_flag_pending = 0;
    /* Companion protocol order. Sync is queued when the channel walk ends,
     * so a sync that never answers cannot sit in front of contacts. */
    q_simple(Q_APP_START, 0);
    q_simple(Q_DEVINFO, 0);
    q_simple(Q_GET_VARS, 0);  /* does the radio have GPS? decides the time source */
    q_simple(Q_SET_TIME, 0);
    q_simple(Q_CONTACTS, 0);
}

static void reset_retry(void)
{
    s_retry_shift = 0;
    s_retry_us = 0;
    s_setup_fails = 0;
}

/* Idle radios drop the link. Wait 1 s, then 2, 4, 8, 16, then 30 s. */
static void schedule_retry(void)
{
    int64_t now = esp_timer_get_time();
    if (s_retry_us > now) return;
    int shift = s_retry_shift > 5 ? 5 : s_retry_shift;
    int64_t delay_us = shift >= 5 ? 30000000 : (1000000LL << shift);
    if (s_retry_shift < 6) s_retry_shift++;
    s_retry_us = esp_timer_get_time() + delay_us;
    s_need_scan = false;
    ESP_LOGI(TAG, "reconnect in %u ms", (unsigned)(delay_us / 1000));
}

static void clear_session(void)
{
    s_mtu_done = false;
    s_encrypted = false;
    s_mtu = 0;
    s_mtu_tries = 0;
    s_mtu_us = 0;
    __atomic_store_n(&s_boot_queued, 0, __ATOMIC_RELEASE);
}

/* SELF_INFO is about 90 bytes. Sending app-start at the default MTU of 23
 * makes the radio's reply impossible, and the bar then says NO REPLY. */
static void maybe_boot(void)
{
    if (!s_ready || !s_up) return;
    if (!s_mtu_done || s_mtu < 64) return;
    if (__atomic_exchange_n(&s_boot_queued, 1, __ATOMIC_ACQ_REL)) return;
    reset_retry();
    enqueue_boot();
}

static void fmt_addr(const uint8_t val[6], char* out, size_t n)
{
    snprintf(out, n, "%02x:%02x:%02x:%02x:%02x:%02x",
             val[5], val[4], val[3], val[2], val[1], val[0]);
}

static const char* disc_why(int reason)
{
    if (reason >= 0x200 && reason < 0x300) reason -= 0x200;
    switch (reason) {
    case 0x05: return "AUTH FAIL";
    case 0x08: return "TIMEOUT";
    case 0x13: return "REMOTE HANGUP";
    case 0x16: return "LOCAL HANGUP";
    case 0x3e: return "CONN FAIL";
    default: return "";
    }
}

static int start_scan(void);

/* Public and static-random addresses survive reboot. A resolvable private
 * address changes, so it is not what we store for the next boot. */
static bool addr_stable(uint8_t type, const uint8_t val[6])
{
    if (type == BLE_ADDR_PUBLIC) return true;
    if (type == BLE_ADDR_RANDOM && (val[5] & 0xc0) == 0xc0) return true;
    return false;
}

static bool peer_has_bond(uint16_t conn)
{
    struct ble_gap_conn_desc desc;
    if (ble_gap_conn_find(conn, &desc) != 0) return false;
    struct ble_store_key_sec key;
    struct ble_store_value_sec val;
    memset(&key, 0, sizeof(key));
    memset(&val, 0, sizeof(val));
    key.peer_addr = desc.peer_id_addr;
    if (ble_store_read_peer_sec(&key, &val) == 0 && val.ltk_present) return true;
    memset(&val, 0, sizeof(val));
    key.peer_addr = desc.peer_ota_addr;
    return ble_store_read_peer_sec(&key, &val) == 0 && val.ltk_present;
}

/* Default supervision is 2.56 s. Pairing round-trips over the SDIO tunnel
 * go quiet for longer than that and the radio drops the link. */
static struct ble_gap_conn_params link_params(void)
{
    struct ble_gap_conn_params p = {};
    p.scan_itvl = 0x0010;
    p.scan_window = 0x0010;
    p.itvl_min = 12;
    p.itvl_max = 24;
    p.latency = 0;
    p.supervision_timeout = 600;
    return p;
}

static void begin_connect(void)
{
    if (!ble_allowed()) return;
    if (!s_target.have || s_up || s_connecting) return;
    ble_addr_t peer = {};
    peer.type = s_target.addr_type;
    memcpy(peer.val, s_target.addr, 6);
    uint8_t own = 0;
    ble_hs_id_infer_auto(0, &own);
    struct ble_gap_conn_params params = link_params();
    int rc = ble_gap_connect(own, &peer, 30000, &params, gap_event, nullptr);
    char mac[24];
    fmt_addr(s_target.addr, mac, sizeof(mac));
    ESP_LOGI(TAG, "connect %s type %u pin %s name '%s' rc=%d", /* never log the PIN itself */
             mac, s_target.addr_type, s_target.pin ? "set" : "none", s_target.name, rc);
    if (rc == 0 || rc == BLE_HS_EALREADY) {
        s_connecting = true;
        s_reconnect = false;
        if (s_connect_us == 0) s_connect_us = esp_timer_get_time();
        return;
    }
    /* Right after a disconnect the controller is often still scanning. */
    if (rc == BLE_HS_EBUSY) {
        ble_gap_disc_cancel();
        s_reconnect = true;
        return;
    }
    s_connecting = false;
    s_reconnect = false;
    app_state_set_conn(CONN_ERROR, "CONNECT FAIL");
    schedule_retry();
}

/* Connect only after the scan has stopped. Connecting mid-scan returns busy. */
static void arm_connect(void)
{
    if (s_up || s_connecting || s_connect_after_scan || !s_target.have) return;
    s_connect_after_scan = true;
    show_connecting();
    int rc = ble_gap_disc_cancel();
    ESP_LOGI(TAG, "stop scan for connect rc=%d", rc);
    /* disc_cancel stops the controller and does not raise DISC_COMPLETE
     * on this NimBLE. If that event did run, it already cleared the flag. */
    if (!s_connect_after_scan) return;
    s_connect_after_scan = false;
    begin_connect();
}

static void note_scan(const struct ble_gap_disc_desc* d)
{
    struct ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, d->data, d->length_data) != 0) return;

    bool nus = false;
    for (int i = 0; i < f.num_uuids128; ++i) {
        if (ble_uuid_cmp(&f.uuids128[i].u, &k_svc.u) == 0) nus = true;
    }

    char name[MC_NAME_LEN] = {};
    bool named = f.name && f.name_len > 0;
    if (named) {
        int n = f.name_len;
        if (n >= MC_NAME_LEN) n = MC_NAME_LEN - 1;
        memcpy(name, f.name, (size_t)n);
        name[n] = 0;
    }
    if (!nus && !contains_meshcore(name)) return;
    if (name[0] == 0) snprintf(name, sizeof(name), "MeshCore");

    char mac[24];
    fmt_addr(d->addr.val, mac, sizeof(mac));
    ESP_LOGI(TAG, "adv ev %u %s type %u rssi %d nus %d name '%s'",
             d->event_type, mac, d->addr.type, d->rssi, nus ? 1 : 0, name);

    scan_item_t item = {};
    memcpy(item.addr, d->addr.val, 6);
    item.addr_type = d->addr.type;
    item.rssi = d->rssi;
    snprintf(item.name, sizeof(item.name), "%s", name);
    app_state_add_scan(&item);

    if (s_mode == MODE_CONNECT && s_target.have && !s_up) {
        bool addr_match = memcmp(d->addr.val, s_target.addr, 6) == 0 && d->addr.type == s_target.addr_type;
        /* "MeshCore" is the nameless-advert placeholder, not a saved radio. */
        bool name_match = s_target.name[0] && strcmp(s_target.name, "MeshCore") != 0 &&
                          strcmp(name, s_target.name) == 0;
        if (!addr_match && !name_match) return;
        memcpy(s_target.addr, d->addr.val, 6);
        s_target.addr_type = d->addr.type;
        if (named && strcmp(name, "MeshCore") != 0)
            copy_fit(s_target.name, sizeof(s_target.name), name);
        arm_connect();
    }
}

/* One GET_CHANNEL at a time. The command queue is 16 deep, and a radio can
 * have 40 slots, so a burst would drop the tail. Every in-range slot replies
 * with CHANNEL_INFO, including unused ones. Out of range is an error. */
static void sync_start_or_continue(bool report);
static void abandon_link(const char* why);

static void start_channel_walk(void)
{
    if (s_chan_walk) return;
    uint8_t limit = s_max_channels >= 1 ? s_max_channels : 8;
    if (limit > MC_MAX_CHANNELS) limit = MC_MAX_CHANNELS;
    s_chan_limit = limit;
    s_chan_idx = 0;
    s_chan_tries = 0;
    s_chan_redo = 0;
    s_chan_late = -1;
    memset(s_chan_redo_tries, 0, sizeof(s_chan_redo_tries));
    s_chan_walk = true;
    s_chan_done = false;
    app_state_clear_channels();
    ESP_LOGI(TAG, "read %u channel slots", limit);
    q_simple(Q_CHANNEL, 0);
}

static void channel_walk_advance(void)
{
    s_wait = WAIT_NONE;
    if (!s_chan_walk) { s_chan_late = -1; return; }
    s_chan_tries = 0;
    if ((uint16_t)s_chan_idx + 1 < s_chan_limit) {
        s_chan_idx++;
        q_simple(Q_CHANNEL, s_chan_idx);
        return;
    }
    s_chan_walk = false;
    s_chan_done = true;
    if (s_chan_redo) ESP_LOGW(TAG, "channel walk done, %d slot(s) still unread: retrying them one by one", __builtin_popcountll(s_chan_redo));
    else ESP_LOGI(TAG, "channel walk done, all %u slots read", s_chan_limit);
    s_chan_redo_us = esp_timer_get_time() + 3000000;
    /* Start the offline-message drain. Battery waits until NO_MORE. */
    sync_start_or_continue(true);
    q_simple(Q_BATT, 0);
    kick();
}

/* Public channel key from the companion protocol, hex
 * 8b3387e9c5cdea6ac9e5edbaa115cd72. A hashtag channel is named with a
 * leading '#'. A named slot whose secret is all zeros is the null key. */
/* A late reply (for a slot that already timed out) is applied but must not
 * move the walk on, or the next slot would be skipped. */
static bool chan_reply_is_current(uint8_t ch)
{
    if (s_chan_walk) return ch == s_chan_idx;
    if (s_chan_late >= 0) return ch == (uint8_t)s_chan_late;
    return true; /* single read after a channel save */
}

static uint8_t channel_kind(const mc_frame_t* fr)
{
    static const uint8_t k_public[16] = {
        0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd, 0xea, 0x6a,
        0xc9, 0xe5, 0xed, 0xba, 0xa1, 0x15, 0xcd, 0x72,
    };
    static const uint8_t k_zero[16] = {};
    if (fr->have_secret && memcmp(fr->secret, k_public, 16) == 0) return MC_CHAN_PUBLIC;
    if (fr->have_secret && memcmp(fr->secret, k_zero, 16) == 0) return MC_CHAN_OPEN;
    if (fr->name[0] == '#') return MC_CHAN_HASHTAG;
    if (!fr->have_secret && fr->channel == 0) return MC_CHAN_PUBLIC;
    return MC_CHAN_PRIVATE;
}

static void nq_init(void)
{
    if (s_nq) return;
    s_nq = (notify_slot_t*)heap_caps_calloc(NQ_CAP, sizeof(notify_slot_t), MALLOC_CAP_SPIRAM);
    if (!s_nq) {
        ESP_LOGE(TAG, "notify ring alloc failed");
        return;
    }
    s_nq_w = s_nq_r = 0;
    ESP_LOGI(TAG, "notify ring %d slots in PSRAM", NQ_CAP);
}

static void nq_reset(void)
{
    portENTER_CRITICAL(&s_nq_mux);
    s_nq_w = s_nq_r = 0;
    portEXIT_CRITICAL(&s_nq_mux);
}

static bool nq_push(const uint8_t* data, int len)
{
    if (!s_nq || !data || len <= 0) return false;
    if (len > MC_NOTIFY_MAX) len = MC_NOTIFY_MAX;
    portENTER_CRITICAL(&s_nq_mux);
    uint16_t next = (uint16_t)((s_nq_w + 1) % NQ_CAP);
    if (next == s_nq_r) {
        portEXIT_CRITICAL(&s_nq_mux);
        return false;
    }
    s_nq[s_nq_w].len = (uint16_t)len;
    memcpy(s_nq[s_nq_w].data, data, (size_t)len);
    s_nq_w = next;
    portEXIT_CRITICAL(&s_nq_mux);
    return true;
}

static bool nq_pop(notify_slot_t* out)
{
    if (!s_nq || !out) return false;
    portENTER_CRITICAL(&s_nq_mux);
    if (s_nq_r == s_nq_w) {
        portEXIT_CRITICAL(&s_nq_mux);
        return false;
    }
    *out = s_nq[s_nq_r];
    s_nq_r = (uint16_t)((s_nq_r + 1) % NQ_CAP);
    portEXIT_CRITICAL(&s_nq_mux);
    return true;
}

static void sync_start_or_continue(bool report)
{
    s_sync_armed = true;
    s_need_sync = true;
    if (!s_sync_drain) {
        s_sync_drain = true;
        s_sync_got = 0;
        s_sync_report = report;
        s_sync_miss = 0;
    } else if (report) {
        s_sync_report = true;
    }
}

static void sync_got_reply(bool is_message)
{
    if (s_wait != WAIT_SYNC) return;
    s_wait = WAIT_NONE;
    if (is_message) s_sync_got++;
    s_need_sync = true;
    s_sync_miss = 0;
    s_sync_drain = true;
}

static void sync_finished(void)
{
    if (s_wait == WAIT_SYNC) s_wait = WAIT_NONE;
    if (s_sync_report || s_sync_got > 0)
        ESP_LOGI(TAG, "sync drained %d message%s", s_sync_got, s_sync_got == 1 ? "" : "s");
    s_need_sync = false;
    s_sync_drain = false;
    s_sync_report = false;
    s_sync_miss = 0;
}

static void apply_frame(const mc_frame_t* fr)
{
    switch (fr->code) {
    case MC_SELF_INFO: {
        self_info_t self = {};
        snprintf(self.name, sizeof(self.name), "%s", fr->name);
        memcpy(self.pubkey, fr->pubkey, 32);
        self.have_key = true;
        self.freq_mhz = fr->freq_mhz;
        self.bw_khz = fr->bw_khz;
        self.sf = fr->sf;
        self.cr = fr->cr;
        self.tx = fr->tx;
        self.max_tx = fr->max_tx;
        self.max_channels = s_max_channels;
        self.lat_e6 = fr->lat_e6;
        self.lon_e6 = fr->lon_e6;
        if (fr->have_other) {
            self.other_have = true;
            self.tel_base = fr->tel_modes & 3;
            self.tel_loc = (fr->tel_modes >> 2) & 3;
            self.tel_env = (fr->tel_modes >> 4) & 3;
            self.adv_loc = fr->adv_loc;
            self.manual_add = fr->manual_add;
            self.multi_acks = fr->multi_acks;
            static const char* const mn[4] = { "deny", "allow flagged contacts", "allow all", "?" };
            ESP_LOGI(TAG, "radio sharing: telemetry %s, location %s, environment %s (modes byte 0x%02x), advert location %s, manual_add %u, multi_acks %u",
                     mn[self.tel_base], mn[self.tel_loc], mn[self.tel_env], fr->tel_modes, self.adv_loc ? "share" : "none",
                     self.manual_add, self.multi_acks);
        }
        app_state_set_self(&self);
        if (s_wait == WAIT_SELF) s_wait = WAIT_NONE;
        break;
    }
    case MC_DEVICE_INFO: {
        if (fr->max_channels >= 1 && fr->max_channels <= MC_MAX_CHANNELS)
            s_max_channels = fr->max_channels;
        else if (fr->max_channels > MC_MAX_CHANNELS)
            s_max_channels = MC_MAX_CHANNELS;
        ESP_LOGI(TAG, "radio channels %u", s_max_channels);
        self_info_t self = {};
        app_state_get_self(&self);
        if (fr->model[0]) copy_fit(self.model, sizeof(self.model), fr->model);
        if (fr->ver[0]) copy_fit(self.ver, sizeof(self.ver), fr->ver);
        self.max_channels = s_max_channels;
        if (fr->max_contacts) {
            self.max_contacts = fr->max_contacts;
            ESP_LOGI(TAG, "radio max contacts %u", fr->max_contacts);
        }
        app_state_set_self(&self);
        if (s_wait == WAIT_DEV) s_wait = WAIT_NONE;
        break;
    }
    case MC_OK:
    case MC_CURR_TIME:
        if (fr->code == MC_CURR_TIME) {
            time_t mine = time(nullptr);
            bool gps = s_gps == 2;
            bool board_ok = time_is_valid(mine);
            bool radio_ok = time_is_valid((time_t)fr->timestamp);
            long long delta = (long long)mine - (long long)fr->timestamp;
            ESP_LOGI(TAG, "radio time %lu (board %lld%s)", (unsigned long)fr->timestamp,
                     (long long)mine, gps ? ", GPS" : "");
            if (gps && radio_ok) {
                /* GPS on the radio: its clock is authoritative. */
                if (!board_ok || llabs(delta) > 30) {
                    struct timeval tv = { (time_t)fr->timestamp, 0 };
                    settimeofday(&tv, nullptr);
                }
                app_state_set_time_src(2);
            } else if (board_ok && serial_time_push() && (!radio_ok || llabs(delta) > 5)) {
                /* Serial companion: push the board clock (RTC/SNTP) onto the radio.
                 * Firmware refuses a backwards set; that error is handled on MC_ERR. */
                s_time_corr_s = (int32_t)delta;
                q_item_t it = {};
                it.cmd = Q_PUT_TIME;
                it.ts = (uint32_t)mine;
                q_push(&it);
            } else if (radio_ok && (!board_ok || llabs(delta) > 30)) {
                struct timeval tv = { (time_t)fr->timestamp, 0 };
                settimeofday(&tv, nullptr);
                app_state_set_time_src(1);
                ESP_LOGI(TAG, "board clock set from radio (was %lld)", (long long)mine);
            } else if (radio_ok) {
                app_state_set_time_src(1);
            } else {
                ESP_LOGW(TAG, "radio time unset and board clock is not valid; leaving both");
            }
        }
        if (fr->code == MC_OK && s_wait != WAIT_ONE && s_last_item.cmd == Q_SEND_CHAN && s_last_item.id) {
            ESP_LOGW(TAG, "post %08lx: OK arrived after the wait was cleared (wait %d)", (unsigned long)s_last_item.id, s_wait);
            app_state_update_msg(s_last_item.id, MC_ST_SENT, 0, 0);
            s_last_item.cmd = 0;
        }
        if (fr->code == MC_OK && s_wait == WAIT_ONE) {
            if (s_last_item.cmd == Q_REMOVE) app_state_remove_contact(s_last_item.key);
            if (s_last_item.cmd == Q_SET_GPS) { ESP_LOGI(TAG, "gps set %s", s_last_item.arg ? "on" : "off"); q_simple(Q_GET_VARS, 0); }
            if (s_last_item.cmd == Q_SEND_CHAN && s_last_item.id) {
                app_state_update_msg(s_last_item.id, MC_ST_SENT, 0, 0);
                ESP_LOGI(TAG, "post %08lx sent", (unsigned long)s_last_item.id);
            }
            if (s_last_item.cmd == Q_SEND_CHAN_DATA) { s_cd_ok++; ESP_LOGI(TAG, "channel datagram queued on ch %u", s_last_item.arg); }
            if (s_last_item.cmd == Q_FLAGS_PUT) {
                contact_t c;
                if (app_state_get_contact(s_flag_key, &c)) { c.flags = s_flag_new; app_state_upsert_contact(&c); }
                flag_result(true, "radio OK");
            }
            if (s_last_item.cmd == Q_PUT_TIME) {
                ESP_LOGI(TAG, "Radio time corrected by %d s", (int)s_time_corr_s);
            }
            if (s_last_item.cmd == Q_SET_LATLON || s_last_item.cmd == Q_SET_NAME || s_last_item.cmd == Q_SET_RADIO ||
                s_last_item.cmd == Q_SET_TX || s_last_item.cmd == Q_ADVERT_MODE || s_last_item.cmd == Q_SET_PATH ||
                s_last_item.cmd == Q_SET_OTHER) {
                s_op_ok = 1; s_op_gen++;
                if (s_last_item.cmd != Q_ADVERT_MODE && s_last_item.cmd != Q_SET_PATH) q_simple(Q_APP_START, 0); /* refresh self info */
                if (s_last_item.cmd == Q_SET_PATH) {
                    s_need_contacts = true;
                    contact_t ac = {};
                    memcpy(ac.pubkey, s_last_item.key, 32);
                    copy_fit(ac.name, sizeof(ac.name), s_last_item.text);
                    ac.type = s_last_item.c;
                    ac.flags = s_last_item.e;
                    if (s_last_item.d == 0xFF) { ac.path_len = -1; ac.hash_sz = 1; }
                    else {
                        ac.path_len = (int8_t)(s_last_item.d & 63);
                        ac.hash_sz = (uint8_t)((s_last_item.d >> 6) + 1);
                    }
                    if (s_last_item.dlen) memcpy(ac.path, s_last_item.data, s_last_item.dlen > sizeof(ac.path) ? sizeof(ac.path) : s_last_item.dlen);
                    ac.last_advert = s_last_item.u;
                    ac.lat_e6 = s_last_item.a;
                    ac.lon_e6 = s_last_item.b;
                    app_state_upsert_contact(&ac);
                }
                ESP_LOGI(TAG, "own radio command %u ok", s_last_item.cmd);
            }
            s_last_item.cmd = 0;
        }
        if (s_wait == WAIT_SET_CHAN) {
            uint8_t idx = s_set_idx;
            s_wait = WAIT_NONE;
            ESP_LOGI(TAG, "channel %u saved", idx);
            q_simple(Q_CHANNEL, idx);
            break;
        }
        if (s_wait == WAIT_TIME || s_wait == WAIT_ONE || s_wait == WAIT_SYNC ||
            s_wait == WAIT_DEV) s_wait = WAIT_NONE;
        break;
    case MC_ERR:
        if (s_wait == WAIT_SET_CHAN) {
            ESP_LOGW(TAG, "set channel %u failed (%u)", s_set_idx, fr->err);
            app_state_set_channel(s_set_idx, "", 0);
            s_wait = WAIT_NONE;
            break;
        }
        if (s_wait == WAIT_CHANNEL) {
            ESP_LOGW(TAG, "channel %u empty (err %u)", s_chan_idx, fr->err);
            channel_walk_advance();
            break;
        }
        if (s_wait == WAIT_ONE && s_last_item.cmd == Q_GET_VARS) {
            ESP_LOGI(TAG, "radio has no custom vars (err %u): no GPS", fr->err);
            s_gps = 0; app_state_set_gps(0);
        }
        if (s_wait == WAIT_ONE && s_last_item.cmd == Q_SEND_DM) {
            dm_pending_t* d = dm_find(s_last_item.id);
            if (d) { app_state_update_msg(d->id, MC_ST_FAILED, d->attempt, 0); d->used = false; }
        }
        if (s_wait == WAIT_ONE && s_last_item.cmd == Q_SEND_CHAN && s_last_item.id)
            app_state_update_msg(s_last_item.id, MC_ST_FAILED, 0, 0);
        if (s_wait == WAIT_ONE && s_last_item.cmd == Q_SEND_CHAN_DATA) {
            s_cd_fail++;
            ESP_LOGW(TAG, "radio refused channel datagram on ch %u (err %u)", s_last_item.arg, fr->err);
        }
        if (s_wait == WAIT_ONE && s_last_item.cmd == Q_REQ && s_req.id == s_last_item.id) {
            portENTER_CRITICAL(&s_req_mux); s_req.err = fr->err; portEXIT_CRITICAL(&s_req_mux);
            req_done(RS_FAILED, nullptr, 0);
        }
        if (s_wait == WAIT_CONTACT1) {
            flag_result(false, "contact not found on the radio");
            s_wait = WAIT_NONE; s_last_item.cmd = 0;
            ESP_LOGW(TAG, "radio err %u", fr->err);
            break;
        }
        if (s_wait == WAIT_ONE && s_last_item.cmd == Q_FLAGS_PUT) flag_result(false, "radio refused the update");
        if (s_wait == WAIT_ONE && (s_last_item.cmd == Q_SET_LATLON || s_last_item.cmd == Q_SET_NAME || s_last_item.cmd == Q_SET_RADIO ||
                                   s_last_item.cmd == Q_SET_TX || s_last_item.cmd == Q_ADVERT_MODE || s_last_item.cmd == Q_SET_PATH ||
                                   s_last_item.cmd == Q_SET_OTHER)) {
            s_op_ok = 0; s_op_gen++;
        }
        if (s_wait == WAIT_ONE && s_last_item.cmd == Q_PUT_TIME)
            ESP_LOGW(TAG, "radio time set refused (err %u); clock not moved backwards", fr->err);
        if (s_wait == WAIT_ONE) s_last_item.cmd = 0;
        if (s_wait == WAIT_TIME || s_wait == WAIT_ONE || s_wait == WAIT_SYNC ||
            s_wait == WAIT_DEV) s_wait = WAIT_NONE;
        ESP_LOGW(TAG, "radio err %u", fr->err);
        break;
    case MC_CONTACTS_START:
        app_state_clear_contacts();
        s_cf_n = s_cf_b = s_cf_l = s_cf_e = 0;
        s_cf_names[0] = 0;
        break;
    case MC_CONTACT:
    case MC_PUSH_NEW_ADVERT: {
        contact_t c = {};
        memcpy(c.pubkey, fr->pubkey, 32);
        copy_fit(c.name, sizeof(c.name), fr->name[0] ? fr->name : "node");
        c.type = fr->adv_type;
        c.path_len = fr->path_len;
        memcpy(c.path, fr->path, sizeof(c.path));
        c.last_advert = fr->timestamp;
        c.lat_e6 = fr->lat_e6;
        c.lon_e6 = fr->lon_e6;
        c.flags = fr->flags;
        c.hash_sz = fr->hash_sz ? fr->hash_sz : 1;
        route_cache_upsert_contact(&c, fr->code != MC_PUSH_NEW_ADVERT);
        if (c.path_len > 0) {
            int hs = c.hash_sz ? c.hash_sz : 1;
            int n = (int)c.path_len * hs;
            if (n > (int)sizeof(c.path)) n = (int)sizeof(c.path);
            self_info_t me = {};
            app_state_get_self(&me);
            route_cache_ingest_path(c.path, n, hs, me.have_key ? me.pubkey : nullptr,
                                    c.pubkey, 0, false, 1);
        }
        if (fr->code == MC_PUSH_NEW_ADVERT) {
            /* Heard but not on the radio's list (manual add, hop limit, or table full).
             * Keep the full key in the discovered cache; a contacts sync would drop a local upsert,
             * and DMs would fail until the user adds them. */
            app_state_heard(fr->pubkey, c.name[0] ? c.name : nullptr);
            app_state_put_discovered(&c);
            break;
        }
        app_state_upsert_contact(&c);
        if (s_wait == WAIT_CONTACTS) s_wait_deadline = esp_timer_get_time() + 8000000;
        if (s_wait == WAIT_CONTACTS && fr->code == MC_CONTACT) {
            s_cf_n++;
            if (fr->flags & 0x02) s_cf_b++;
            if (fr->flags & 0x04) s_cf_l++;
            if (fr->flags & 0x08) s_cf_e++;
            size_t o = strlen(s_cf_names);
            if ((fr->flags & 0x0E) && o + 40 < sizeof(s_cf_names))
                snprintf(s_cf_names + o, sizeof(s_cf_names) - o, "%s%.24s(%s%s%s)", o ? ", " : "", c.name,
                         (fr->flags & 2) ? "T" : "", (fr->flags & 4) ? "L" : "", (fr->flags & 8) ? "E" : "");
        }
        if (s_wait == WAIT_CONTACT1 && fr->code == MC_CONTACT && memcmp(fr->pubkey, s_flag_key, 32) == 0) {
            s_wait = WAIT_NONE; s_last_item.cmd = 0;
            if (fr->raw_len < 144) { flag_result(false, "short contact frame"); break; }
            /* Same bytes as the radio sent (type, path byte, 64-byte path, name, advert time, lat/lon);
             * only the command code and the flags byte change. No lastmod: the radio stamps it now. */
            memcpy(s_flag_frame, fr->raw, 144);
            s_flag_frame[0] = MC_CMD_ADD_UPDATE_CONTACT;
            s_flag_new = (uint8_t)((fr->flags & ~s_flag_mask) | (s_flag_val & s_flag_mask));
            s_flag_frame[34] = s_flag_new;
            s_flag_len = 144;
            ESP_LOGI(TAG, "contact %s flags 0x%02x -> 0x%02x", fr->name, fr->flags, s_flag_new);
            if (s_flag_new == fr->flags) { flag_result(true, "already set"); break; }
            q_item_t w = {};
            w.cmd = Q_FLAGS_PUT;
            memcpy(w.key, s_flag_key, 32);
            if (s_cmds) xQueueSendToFront(s_cmds, &w, 0);
            kick();
        }
        break;
    }
    case MC_CONTACTS_END:
        app_state_end_contacts();
        ESP_LOGI(TAG, "contact flags: %u contacts, telemetry %u, location %u, environment %u; allowed: %s", s_cf_n, s_cf_b, s_cf_l,
                 s_cf_e, s_cf_names[0] ? s_cf_names : "none");
        if (s_wait == WAIT_CONTACTS) {
            s_wait = WAIT_NONE;
            if (!s_chan_done) start_channel_walk(); /* only on first sync after connect */
        }
        break;
    case MC_CHANNEL_INFO: {
        /* Firmware skips a slot whose name is empty. That slot is not a
         * channel, even though GET_CHANNEL still returns it. */
        if (!fr->name[0]) {
            ESP_LOGI(TAG, "channel %u unused", fr->channel);
            /* A one-shot read after a failed add drops the optimistic chip.
             * The slot walk already cleared these before it started. */
            if (!s_chan_walk) app_state_set_channel(fr->channel, "", 0);
            if (fr->channel < 64) s_chan_redo &= ~(1ULL << fr->channel);
            if (s_wait == WAIT_CHANNEL && chan_reply_is_current(fr->channel)) channel_walk_advance();
            break;
        }
        uint8_t kind = channel_kind(fr);
        ESP_LOGI(TAG, "channel %u '%s' kind %u", fr->channel, fr->name, kind);
        app_state_set_channel(fr->channel, fr->name, kind);
        if (fr->have_secret) {
            app_state_set_channel_secret(fr->channel, fr->secret);
            if (fr->channel < 64) { memcpy(s_chan_key[fr->channel], fr->secret, 16); s_chan_key_have |= 1ULL << fr->channel; }
        }
        if (fr->channel < 64) s_chan_redo &= ~(1ULL << fr->channel);
        if (s_wait == WAIT_CHANNEL && chan_reply_is_current(fr->channel)) channel_walk_advance();
        break;
    }
    case MC_CUSTOM_VARS: {
        ESP_LOGI(TAG, "radio vars: '%s'", fr->text);
        const char* g = strstr(fr->text, "gps:");
        int8_t was = s_gps;
        s_gps = !g ? 0 : (g[4] == '1' ? 2 : 1);
        app_state_set_gps(s_gps);
        ESP_LOGI(TAG, "radio GPS: %s", s_gps == 2 ? "on" : s_gps == 1 ? "present, off" : "not fitted");
        if (s_wait == WAIT_ONE && s_last_item.cmd == Q_GET_VARS) { s_wait = WAIT_NONE; s_last_item.cmd = 0; }
        if (s_gps == 2) { q_simple(Q_TELEM, 0); if (was != 2 && was != -1) q_simple(Q_SET_TIME, 0); }
        break;
    }
    case MC_PUSH_TELEMETRY: {
        if (fr->raw_len >= 8 && req_waiting(RQ_TELEMETRY) && memcmp(fr->raw + 2, s_req.key, 6) == 0) {
            req_done(RS_DONE, fr->raw, fr->raw_len); /* a contact's telemetry, not ours */
            break;
        }
        /* Cayenne LPP: channel, type, value. Only GPS (136) is kept. */
        const uint8_t* p = (const uint8_t*)fr->text;
        int n = (int)fr->count, i = 0;
        bool gps = false;
        int32_t la = 0, lo = 0, al = 0;
        while (i + 2 <= n) {
            uint8_t type = p[i + 1];
            int sz;
            switch (type) {
            case 0: case 1: case 102: case 104: case 120: case 142: sz = 1; break;
            case 2: case 3: case 101: case 103: case 115: case 116: case 117: case 121: case 125: case 128: case 132: sz = 2; break;
            case 135: sz = 3; break;
            case 118: case 130: case 131: case 133: sz = 4; break;
            case 113: case 134: sz = 6; break;
            case 136: sz = 9; break;
            default: sz = -1; break;
            }
            if (sz < 0 || i + 2 + sz > n) break;
            const uint8_t* v = p + i + 2;
            if (type == 136) {
                auto s24 = [](const uint8_t* b) { int32_t x = (b[0] << 16) | (b[1] << 8) | b[2]; if (x & 0x800000) x |= ~0xFFFFFF; return x; };
                la = s24(v) * 100; lo = s24(v + 3) * 100; al = s24(v + 6); gps = true;
            }
            i += 2 + sz;
        }
        app_state_set_telem(gps, la, lo, al);
        ESP_LOGI(TAG, "self telemetry %d bytes: gps %s lat %.4f lon %.4f alt %.1f m", n, gps ? "yes" : "no",
                 la / 1e6, lo / 1e6, al / 100.0);
        if (s_wait == WAIT_ONE && s_last_item.cmd == Q_TELEM) { s_wait = WAIT_NONE; s_last_item.cmd = 0; }
        break;
    }
    case MC_BATTERY:
        app_state_set_battery(fr->batt_mv);
        if (s_wait == WAIT_ONE && s_last_item.cmd == Q_BATT) { s_wait = WAIT_NONE; s_last_item.cmd = 0; }
        break;
    case MC_SENT:
        if (s_last_item.cmd == Q_SEND_DM) {
            dm_pending_t* d = dm_find(s_last_item.id);
            if (d) {
                uint32_t est = fr->est_timeout ? fr->est_timeout : 10000;
                if (est < 4000) est = 4000;
                if (est > 60000) est = 60000;
                d->ack = fr->ack;
                d->deadline_us = esp_timer_get_time() + (int64_t)est * 1200; /* est + 20 % */
                app_state_update_msg(d->id, MC_ST_SENT, d->attempt, 0);
                ESP_LOGI(TAG, "dm %08lx sent %s ack %08lx timeout %lu ms", (unsigned long)d->id,
                         fr->flood ? "flood" : "direct", (unsigned long)d->ack, (unsigned long)est);
            }
            s_last_item.cmd = 0;
        } else if (s_last_item.cmd == Q_REQ && s_req.id == s_last_item.id) {
            uint32_t est = fr->est_timeout ? fr->est_timeout : 10000;
            if (s_req.kind == RQ_CLI && est < 6000) est = 6000; /* repeater answers CLI after ~0.6 s plus airtime */
            int64_t wait_ms = (int64_t)est * 3 / 2 + 3000;
            if (wait_ms < 8000) wait_ms = 8000;
            if (wait_ms > 90000) wait_ms = 90000;
            portENTER_CRITICAL(&s_req_mux);
            s_req.tag = fr->ack;
            s_req.flood = fr->flood;
            s_req.est_ms = est;
            portEXIT_CRITICAL(&s_req_mux);
            s_req_deadline = esp_timer_get_time() + wait_ms * 1000;
            req_set_state(RS_WAITING);
            ESP_LOGI(TAG, "request %u sent %s tag %08lx, wait %lld ms", s_req.kind, fr->flood ? "flood" : "direct",
                     (unsigned long)fr->ack, (long long)wait_ms);
            s_last_item.cmd = 0;
        } else if (s_last_item.cmd == Q_SEND_CHAN && s_last_item.id) { /* firmware that answers a post with SENT */
            app_state_update_msg(s_last_item.id, MC_ST_SENT, 0, 0);
            s_last_item.cmd = 0;
        }
        if (s_wait == WAIT_ONE) s_wait = WAIT_NONE;
        show_connected();
        break;
    case MC_PUSH_LOGIN_OK:
    case MC_PUSH_LOGIN_FAIL:
        if (fr->raw_len >= 8 && req_waiting(RQ_LOGIN) && memcmp(fr->raw + 2, s_req.key, 6) == 0)
            req_done(fr->code == MC_PUSH_LOGIN_OK ? RS_DONE : RS_FAILED, fr->raw, fr->raw_len);
        ESP_LOGI(TAG, "login %s", fr->code == MC_PUSH_LOGIN_OK ? "ok" : "refused");
        break;
    case MC_PUSH_STATUS:
        if (fr->raw_len >= 8 && req_waiting(RQ_STATUS) && memcmp(fr->raw + 2, s_req.key, 6) == 0)
            req_done(RS_DONE, fr->raw, fr->raw_len);
        break;
    case MC_PUSH_BINARY:
        if (fr->raw_len >= 6 && (req_waiting(RQ_NEIGHBOURS) || req_waiting(RQ_AVG) || req_waiting(RQ_REGIONS)) && memcmp(fr->raw + 2, &s_req.tag, 4) == 0)
            req_done(RS_DONE, fr->raw, fr->raw_len);
        if (s_req.kind == RQ_NEIGHBOURS && fr->raw_len >= 10) {
            uint8_t qk[32];
            memcpy(qk, s_req.key, 32);
            route_cache_ingest_neighbours(qk, fr->raw, fr->raw_len);
        }
        break;
    case MC_PUSH_TRACE:
        if (fr->raw_len >= 12 && req_waiting(RQ_TRACE) && memcmp(fr->raw + 4, &s_req.tag, 4) == 0)
            req_done(RS_DONE, fr->raw, fr->raw_len);
        if (fr->raw_len >= 13)
            route_cache_ingest_trace(fr->raw, fr->raw_len);
        break;
    case MC_PUSH_PATH_FOUND:
        if (fr->raw_len >= 10 && req_waiting(RQ_DISCOVER) && memcmp(fr->raw + 2, s_req.key, 6) == 0)
            req_done(RS_DONE, fr->raw, fr->raw_len);
        if (fr->raw_len >= 9)
            route_cache_ingest_path_found(s_req.key, fr->raw, fr->raw_len);
        break;
    case MC_PUSH_CONTACT_DELETED:
        if (fr->raw_len >= 33)
            route_cache_on_deleted(fr->pubkey);
        break;
    case MC_PUSH_CONTACTS_FULL:
        route_cache_on_contacts_full();
        break;
    case MC_NO_MORE:
        sync_finished();
        mark_online();
        if (!s_contacts_started) {
            s_contacts_started = true;
            q_simple(Q_CONTACTS, 0);
        }
        break;
    case MC_CONTACT_MSG:
    case MC_CONTACT_MSG_V3:
    case MC_CHANNEL_MSG:
    case MC_CHANNEL_MSG_V3: {
        mc_msg_t m = {};
        bool dm = fr->code == MC_CONTACT_MSG || fr->code == MC_CONTACT_MSG_V3;
        if (dm && fr->txt_type == MC_TXT_CLI) {
            /* Command reply from a repeater/room: console only, not chat history. */
            cli_log(fr->prefix, false, fr->text);
            if (req_waiting(RQ_CLI) && memcmp(fr->prefix, s_req.key, 6) == 0)
                req_done(RS_DONE, (const uint8_t*)fr->text, (int)strlen(fr->text) + 1);
            ESP_LOGI(TAG, "cli reply %d bytes", (int)strlen(fr->text));
            sync_got_reply(true);
            break;
        }
        m.rtt_ms = MC_IN_META(fr->raw_path_len == 0xFF ? 0xFF : (fr->raw_path_len & 63), fr->snr4, fr->have_snr);
        if (fr->have_snr) note_last_snr(fr->snr4, false);
        m.kind = dm ? MC_MSG_DM_IN : MC_MSG_CHANNEL;
        m.chan = fr->channel;
        memcpy(m.prefix, fr->prefix, 6);
        m.ts = fr->timestamp;
        copy_fit(m.text, sizeof(m.text), fr->text);
        if (dm && fr->txt_type == MC_TXT_SIGNED) {
            /* Room server post: the author is a 4-byte key prefix. */
            if (!app_state_contact_name_n(fr->author, 4, m.who, sizeof(m.who)))
                snprintf(m.who, sizeof(m.who), "%02x%02x%02x%02x", fr->author[0], fr->author[1], fr->author[2], fr->author[3]);
        } else if (dm) {
            if (!app_state_contact_name(fr->prefix, m.who, sizeof(m.who)))
                snprintf(m.who, sizeof(m.who), "%02x%02x%02x", fr->prefix[0], fr->prefix[1], fr->prefix[2]);
        } else {
            /* Channel text arrives as "<sender>: <text>". */
            const char* sep = strstr(fr->text, ": ");
            if (sep && sep - fr->text > 0 && sep - fr->text < (int)sizeof(m.who)) {
                memcpy(m.who, fr->text, (size_t)(sep - fr->text));
                m.who[sep - fr->text] = 0;
                copy_fit(m.text, sizeof(m.text), sep + 2);
            } else {
                snprintf(m.who, sizeof(m.who), "ch %u", fr->channel);
            }
        }
        if (m.text[0] == 0) {
            ESP_LOGW(TAG, "empty text frame %u len ignored by UI", fr->code);
        } else {
            ESP_LOGI(TAG, "msg ch %u from '%s'", m.chan, m.who);
        }
        if (dm) app_state_heard(m.prefix, nullptr); else app_state_heard(nullptr, m.who);
        mc_route_t rt = {};
        bool have_rt = rxt_match(dm, true, fr->raw_path_len, fr->snr4, fr->have_snr, fr->prefix[0], &rt);
        if (!have_rt && fr->raw_path_len == 0xFF) {
            rt.hs = 1;
            rt.hops = 0xFF;
            rt.snr4 = fr->snr4;
            rt.source = MC_ROUTE_FROM_LOG;
            have_rt = true; /* direct: no repeater path to keep, but record that it was direct */
        }
        uint32_t mid = app_state_add_msg(&m);
        if (have_rt && mid) mroute_put(mid, &rt);
        ESP_LOGI(TAG, "msg route %s (%d path bytes, %u hops)", have_rt ? "matched" : "unknown", have_rt ? rt.n : 0,
                 (unsigned)(have_rt ? rt.hops : (fr->raw_path_len == 0xFF ? 0xFF : (fr->raw_path_len & 63))));
        /* One SYNC_NEXT returns one queued frame; pull the next after this reply. */
        sync_got_reply(true);
        break;
    }
    case MC_PUSH_MSG_WAITING:
        ESP_LOGI(TAG, "messages waiting");
        /* Start or continue the drain; do not send a second SYNC_NEXT while one is in flight. */
        sync_start_or_continue(true);
        kick();
        break;
    case MC_PUSH_ADVERT:
    case MC_PUSH_PATH:
        app_state_heard(fr->pubkey, nullptr);
        route_cache_touch_key(fr->pubkey);
        s_need_contacts = true;
        break;
    case MC_PUSH_CONFIRMED:
        for (auto& d : s_dm) {
            if (!d.used || !d.ack || d.ack != fr->ack) continue;
            ESP_LOGI(TAG, "dm %08lx delivered in %lu ms", (unsigned long)d.id, (unsigned long)fr->rtt_ms);
            app_state_update_msg(d.id, MC_ST_DELIVERED, d.attempt, fr->rtt_ms ? fr->rtt_ms : 1);
            d.used = false;
        }
        show_connected();
        break;
    case MC_PUSH_LOG_RX: {
        /* 0x88, snr x4, rssi, raw packet. A push, not a queued frame: the sync wait is left alone. */
        const uint8_t* r = fr->raw;
        int n = fr->raw_len;
        if (n >= 5) {
            rx_log_t x = {};
            x.snr4 = (int8_t)r[1];
            x.rssi = (int8_t)r[2];
            note_last_snr(x.snr4, true);
            x.len = (uint8_t)(n - 3 > (int)sizeof(x.data) ? sizeof(x.data) : n - 3);
            memcpy(x.data, r + 3, x.len);
            rxt_note(r + 3, n - 3, x.snr4);
            heard_note(r + 3, n - 3, x.snr4);
            pkt_tracer_on_rx(r + 3, n - 3, x.snr4, x.rssi); /* live tracer: its own copy, the RX-log ring is untouched */
            portENTER_CRITICAL(&s_req_mux);
            int next = (s_rxl_head + 1) % RXL_RING;
            if (next == s_rxl_tail) s_rxl_tail = (s_rxl_tail + 1) % RXL_RING;
            s_rxl_ring[s_rxl_head] = x;
            s_rxl_head = next;
            portEXIT_CRITICAL(&s_req_mux);
        }
        break;
    }
    case MC_CHANNEL_DATA: {
        /* 0x1B, snr x4, 2 reserved, channel, path_len, data_type LE, len, payload */
        const uint8_t* r = fr->raw;
        int n = fr->raw_len;
        if (n >= 9 && 9 + r[8] <= n) {
            chan_data_t cd = {};
            cd.snr4 = (int8_t)r[1];
            note_last_snr(cd.snr4, true);
            cd.chan = r[4];
            cd.path_len = r[5];
            cd.dtype = (uint16_t)(r[6] | (r[7] << 8));
            cd.len = r[8] > sizeof(cd.data) ? sizeof(cd.data) : r[8];
            memcpy(cd.data, r + 9, cd.len);
            portENTER_CRITICAL(&s_req_mux);
            int next = (s_cd_head + 1) % CD_RING;
            if (next == s_cd_tail) s_cd_tail = (s_cd_tail + 1) % CD_RING; /* drop the oldest */
            s_cd_ring[s_cd_head] = cd;
            s_cd_head = next;
            portEXIT_CRITICAL(&s_req_mux);
            ESP_LOGI(TAG, "channel datagram ch %u type %04x len %u path %02x", cd.chan, cd.dtype, r[8], cd.path_len);
        }
        sync_got_reply(true);
        break;
    }
    default:
        /* Unrelated pushes must not complete WAIT_SYNC: that used to send
         * another SYNC_NEXT while the previous reply was still outstanding. */
        if (s_wait == WAIT_SYNC)
            ESP_LOGW(TAG, "frame %u during sync wait, leaving the wait up", fr->code);
        break;
    }
}

static void on_notify(const uint8_t* data, int len)
{
    if (len <= 0) return;
    nq_init();
    if (!nq_push(data, len))
        ESP_LOGE(TAG, "notify ring full, dropped %d (should not happen)", len);
    kick();
}

static bool tx_rc_transient(int rc)
{
    return rc == BLE_HS_ENOMEM || rc == BLE_HS_EBUSY;
}

/* Back off and retry the last GATT write. Transient ENOMEM/EBUSY uses a short
 * delay and keeps s_wait so the pump does not start another command. */
static void schedule_tx_retry(int rc)
{
    s_tx_retry_n++;
    int shift = s_tx_retry_n > 4 ? 4 : s_tx_retry_n;
    int64_t gap = tx_rc_transient(rc) ? (50000LL * (1LL << (shift - 1)))
                                     : (250000LL * (1LL << (shift - 1)));
    if (tx_rc_transient(rc) && gap > 400000LL) gap = 400000LL;
    s_tx_retry = true;
    s_tx_retry_us = esp_timer_get_time() + gap;
    if (s_wait != WAIT_NONE)
        s_wait_deadline = esp_timer_get_time() + (s_wait == WAIT_CONTACTS ? 12000000 : 5000000);
}

static int write_cb(uint16_t, const struct ble_gatt_error* error, struct ble_gatt_attr*, void* arg)
{
    /* Subscribe writes carry the token from subscribe_tx. A completion that
     * arrives after the 1.5 s abandon belongs to a write we already gave up. */
    if (arg != nullptr) {
        if ((int)(intptr_t)arg != s_sub_token || !s_arm_boot) return 0;
        s_arm_boot = false;
        if (error->status != 0) {
            ESP_LOGW(TAG, "subscribe status=%d", error->status);
            if (++s_sub_tries > 4) {
                s_give_up = true;
                kick();
                return 0;
            }
            s_need_subscribe = true;
            kick();
            return 0;
        }
        s_sub_tries = 0;
        s_sub_us = 0;
        s_ready = true;
        s_last_sync_us = esp_timer_get_time();
        mark_online();
        struct ble_gap_upd_params up = {};
        up.itvl_min = 12;
        up.itvl_max = 24;
        up.latency = 0;
        up.supervision_timeout = 600;
        ble_gap_update_params(s_link.conn, &up);
        maybe_boot();
        kick();
        return 0;
    }
    s_write_inflight = false;
    if (error->status != 0) {
        ESP_LOGW(TAG, "write status=%d", error->status);
        /* 13 is BLE_HS_ETIMEOUT, not EBUSY. NimBLE's 30 s GATT timer has already
         * decided to ble_gap_terminate after this callback. Do not retry. */
        if (error->status == BLE_HS_ENOTCONN || error->status == BLE_HS_ETIMEOUT) {
            s_wait = WAIT_NONE;
            s_tx_retry = false;
            s_tx_retry_n = 0;
            return 0;
        }
        /* Transient mbuf / procedure-busy errors must be retried, not treated
         * as a finished command. Clearing s_wait here used to let the pump
         * start another GATT write on a starved stack and fail the command. */
        if (tx_rc_transient(error->status) || s_tx_retry_n < 8) {
            schedule_tx_retry(error->status);
            kick();
            return 0;
        }
        ESP_LOGW(TAG, "tx cmd %u write status=%d, dropping this command",
                 s_last_item.cmd, error->status);
        s_wait = WAIT_NONE;
        s_tx_retry = false;
        s_tx_retry_n = 0;
        kick();
    }
    return 0;
}

static dm_pending_t* dm_find(uint32_t id)
{
    for (auto& d : s_dm) if (d.used && d.id == id) return &d;
    return nullptr;
}

static void dm_track(const q_item_t* it)
{
    dm_pending_t* d = dm_find(it->id);
    if (!d) {
        for (auto& e : s_dm) if (!e.used) { d = &e; break; }
        if (!d) { /* table full: drop the oldest */
            d = &s_dm[0];
            for (auto& e : s_dm) if (e.deadline_us < d->deadline_us) d = &e;
        }
        memset(d, 0, sizeof(*d));
        d->used = true;
        d->id = it->id;
        memcpy(d->key, it->key, 32);
        copy_fit(d->text, sizeof(d->text), it->text);
    }
    d->ts = it->ts;
    d->attempt = it->attempt;
    d->ack = 0;
    d->deadline_us = esp_timer_get_time() + 20000000; /* until RESP_SENT arrives */
    app_state_update_msg(d->id, it->attempt ? MC_ST_RETRYING : MC_ST_SENDING, it->attempt, 0);
}

static void dm_queue_attempt(const dm_pending_t* d, uint8_t attempt)
{
    if (attempt == DM_TRIES - 1) { /* last try: forget the path so it floods */
        q_item_t rp = {};
        rp.cmd = Q_RESET_PATH;
        memcpy(rp.key, d->key, 32);
        q_push(&rp);
        s_need_contacts = true;
    }
    q_item_t it = {};
    it.cmd = Q_SEND_DM;
    it.id = d->id;
    it.ts = d->ts;
    it.attempt = attempt;
    memcpy(it.key, d->key, 32);
    copy_fit(it.text, sizeof(it.text), d->text);
    q_push(&it);
}

static void dm_check_timeouts(void)
{
    int64_t now = esp_timer_get_time();
    for (auto& d : s_dm) {
        if (!d.used || now < d.deadline_us) continue;
        if (d.attempt + 1 < DM_TRIES && s_online) {
            ESP_LOGW(TAG, "dm %08lx no ack, retry %u", (unsigned long)d.id, d.attempt + 2);
            uint8_t next = d.attempt + 1;
            d.deadline_us = now + 60000000; /* parked until the retry is sent */
            app_state_update_msg(d.id, MC_ST_RETRYING, next, 0);
            dm_queue_attempt(&d, next);
        } else {
            ESP_LOGW(TAG, "dm %08lx failed", (unsigned long)d.id);
            app_state_update_msg(d.id, MC_ST_FAILED, d.attempt, 0);
            d.used = false;
        }
    }
}

static void send_item(const q_item_t* it)
{
    uint8_t frame[180];
    int n = 0;
    uint32_t now = (uint32_t)time(nullptr);
    switch (it->cmd) {
    case Q_APP_START:  n = mc_build_app_start(frame, sizeof(frame)); s_wait = WAIT_SELF; break;
    case Q_DEVINFO:    n = mc_build_device_query(frame, sizeof(frame)); s_wait = WAIT_DEV; break;
    case Q_SET_TIME:   n = mc_build_get_time(frame, sizeof(frame)); s_wait = WAIT_TIME; break; /* read radio clock; serial may then Q_PUT_TIME */
    case Q_PUT_TIME:   n = mc_build_set_time(frame, sizeof(frame), it->ts ? it->ts : now); s_wait = WAIT_ONE; break;
    case Q_GET_VARS:   n = mc_build_cmd1(frame, sizeof(frame), MC_CMD_GET_VARS); s_wait = WAIT_ONE; break;
    case Q_TELEM: {    uint8_t f[4] = { MC_CMD_TELEMETRY_REQ, 0, 0, 0 }; memcpy(frame, f, 4); n = 4; s_wait = WAIT_ONE; break; }
    case Q_SET_GPS:    n = mc_build_set_var(frame, sizeof(frame), it->arg ? "gps:1" : "gps:0"); s_wait = WAIT_ONE; break;
    case Q_CONTACTS:   n = mc_build_get_contacts(frame, sizeof(frame)); s_wait = WAIT_CONTACTS; break;
    case Q_CHANNEL:    n = mc_build_get_channel(frame, sizeof(frame), it->arg); s_wait = WAIT_CHANNEL; break;
    case Q_SET_CHANNEL: {
        uint8_t hash[32];
        if (it->raw_secret) {
            n = mc_build_set_channel(frame, sizeof(frame), it->arg, it->text, it->secret);
            s_wait = WAIT_SET_CHAN;
            s_set_idx = it->arg;
            break;
        }
        if (mbedtls_sha256((const unsigned char*)it->text, strlen(it->text), hash, 0) != 0) {
            app_state_set_channel(it->arg, "", 0);
            s_wait = WAIT_NONE;
            return;
        }
        n = mc_build_set_channel(frame, sizeof(frame), it->arg, it->text, hash);
        s_wait = WAIT_SET_CHAN;
        s_set_idx = it->arg;
        break;
    }
    case Q_SYNC:
        n = mc_build_sync(frame, sizeof(frame));
        s_wait = WAIT_SYNC;
        s_sync_armed = true;
        break;
    case Q_BATT:       n = mc_build_battery(frame, sizeof(frame)); s_wait = WAIT_ONE; break;
    case Q_ADVERT:     n = mc_build_advert(frame, sizeof(frame)); s_wait = WAIT_ONE; break;
    case Q_SEND_CHAN:
        n = mc_build_send_channel(frame, sizeof(frame), it->arg, it->ts ? it->ts : now, it->text);
        s_wait = WAIT_ONE;
        heard_dispatch(it->id);
        break;
    case Q_SEND_DM:
        n = mc_build_send_dm(frame, sizeof(frame), it->key, it->ts ? it->ts : now, it->attempt, it->text);
        s_wait = WAIT_ONE;
        dm_track(it);
        heard_dispatch(it->id);
        break;
    case Q_RESET_PATH: n = mc_build_key_cmd(frame, sizeof(frame), MC_CMD_RESET_PATH, it->key); s_wait = WAIT_ONE; break;
    case Q_REMOVE:     n = mc_build_key_cmd(frame, sizeof(frame), MC_CMD_REMOVE_CONTACT, it->key); s_wait = WAIT_ONE; break;
    case Q_LOGOUT:     n = mc_build_key_cmd(frame, sizeof(frame), MC_CMD_LOGOUT, it->key); s_wait = WAIT_ONE; break;
    case Q_SHARE:      n = mc_build_key_cmd(frame, sizeof(frame), MC_CMD_SHARE_CONTACT, it->key); s_wait = WAIT_ONE; break;
    case Q_ADVERT_MODE: n = mc_build_advert_mode(frame, sizeof(frame), it->arg != 0); s_wait = WAIT_ONE; break;
    case Q_SET_LATLON: n = mc_build_set_latlon(frame, sizeof(frame), it->a, it->b); s_wait = WAIT_ONE; break;
    case Q_SET_NAME:   n = mc_build_set_name(frame, sizeof(frame), it->text); s_wait = WAIT_ONE; break;
    case Q_SET_RADIO:  n = mc_build_set_radio(frame, sizeof(frame), (uint32_t)it->a, (uint32_t)it->b, it->c, it->d); s_wait = WAIT_ONE; break;
    case Q_SET_TX:     n = mc_build_set_tx(frame, sizeof(frame), (int8_t)it->a); s_wait = WAIT_ONE; break;
    case Q_SET_PATH:
        n = mc_build_update_contact(frame, sizeof(frame), it->key, it->c, it->e, it->d, it->data, it->dlen, it->text,
                                    it->u, it->a, it->b);
        s_wait = WAIT_ONE;
        break;
    case Q_SET_OTHER:
        n = mc_build_set_other(frame, sizeof(frame), it->c, it->d, it->e, it->arg);
        s_wait = WAIT_ONE;
        ESP_LOGI(TAG, "set other params: manual_add %u, modes 0x%02x, advert location %u, multi_acks %u", it->c, it->d, it->e, it->arg);
        break;
    case Q_FLAGS_GET:
        memcpy(s_flag_key, it->key, 32);
        s_flag_mask = it->c;
        s_flag_val = it->e;
        n = mc_build_key_cmd(frame, sizeof(frame), MC_CMD_GET_CONTACT_BY_KEY, it->key);
        s_wait = WAIT_CONTACT1;
        break;
    case Q_FLAGS_PUT:
        if (s_flag_len != 144 || memcmp(it->key, s_flag_key, 32) != 0) { flag_result(false, "stale write"); return; }
        memcpy(frame, s_flag_frame, 144);
        n = 144;
        s_flag_len = 0;
        s_wait = WAIT_ONE;
        break;
    case Q_SEND_CHAN_DATA:
        n = mc_build_send_channel_data(frame, sizeof(frame), it->arg, (uint16_t)it->a, it->data, it->dlen);
        s_wait = WAIT_ONE;
        break;
    case Q_REQ: {
        if (s_req.id != it->id) return; /* replaced by a newer request */
        switch (it->arg) {
        case RQ_LOGIN:     n = mc_build_login(frame, sizeof(frame), it->key, it->text); break;
        case RQ_STATUS:    n = mc_build_key_cmd(frame, sizeof(frame), MC_CMD_SEND_STATUS_REQ, it->key); break;
        case RQ_TELEMETRY: n = mc_build_telemetry_req(frame, sizeof(frame), it->key); break;
        case RQ_DISCOVER:  n = mc_build_path_discovery(frame, sizeof(frame), it->key); break;
        case RQ_NEIGHBOURS: {
            /* version 0, 14 entries, offset 0, strongest first, 4-byte keys, random blob.
             * Optional paging: count, offset (LE), key prefix bytes in data[0..3]. */
            uint8_t rq[11] = { MC_REQ_NEIGHBOURS, 0, 14, 0, 0, 2, 4, 0, 0, 0, 0 };
            if (it->dlen >= 4) { rq[2] = it->data[0]; rq[3] = it->data[1]; rq[4] = it->data[2]; rq[6] = it->data[3]; }
            esp_fill_random(rq + 7, 4);
            n = mc_build_binary_req(frame, sizeof(frame), it->key, rq, sizeof(rq));
            break;
        }
        case RQ_AVG: {
            /* REQ_TYPE_GET_AVG_MIN_MAX: start/end seconds ago, two reserved bytes */
            uint8_t rq[11] = { 0x04 };
            memcpy(rq + 1, it->data, 8);
            n = mc_build_binary_req(frame, sizeof(frame), it->key, rq, sizeof(rq));
            break;
        }
        case RQ_REGIONS: {
            /* CMD_SEND_ANON_REQ (57): key, ANON_REQ_TYPE_REGIONS (0x01), reply path length byte, reply path.
             * The repeater answers only a direct request: its sender timestamp, its clock, then the names of
             * the regions it floods for ("*" = plain floods), comma separated. */
            if (it->dlen < 1 || 34 + it->dlen > (int)sizeof(frame)) return;
            frame[0] = 57;
            memcpy(frame + 1, it->key, 32);
            frame[33] = 0x01;
            memcpy(frame + 34, it->data, it->dlen);
            n = 34 + it->dlen;
            break;
        }
        case RQ_TRACE: {
            uint32_t tag = esp_random();
            portENTER_CRITICAL(&s_req_mux); s_req.tag = tag; portEXIT_CRITICAL(&s_req_mux);
            n = mc_build_trace(frame, sizeof(frame), tag, it->c, it->data, it->dlen);
            break;
        }
        case RQ_CLI:
            n = mc_build_send_cli(frame, sizeof(frame), it->key, now, it->text);
            if (n > 0) cli_log(it->key, true, it->text);
            break;
        default: return;
        }
        s_wait = WAIT_ONE;
        s_req_start_us = esp_timer_get_time();
        break;
    }
    default:
        return;
    }
    const bool serial = !ble_allowed();
    if (n <= 0 || (!serial && s_link.rx_handle == 0)) {
        s_wait = WAIT_NONE;
        if (it->cmd == Q_REQ && s_req.id == it->id) req_done(RS_FAILED, nullptr, 0);
        return;
    }
    s_last_item = *it;
    int rc;
#ifdef UI_HAS_MBUS
    if (serial) rc = s_local_active ? native_node_write_frame(frame, n) : serial_link_write_frame(frame, n);
    else
#endif
    {
        /* Write Without Response: no tracked GATT procedure, so a packet
         * dropped on the hosted SDIO tunnel cannot hit NimBLE's 30 s ATT
         * timeout (write status=13 / BLE_HS_ETIMEOUT) and ble_gap_terminate.
         * A lost write is retried by the existing 5 s command timeout.
         * CCCD subscribe stays on write_flat. */
        rc = ble_gattc_write_no_rsp_flat(s_link.conn, s_link.rx_handle, frame, (uint16_t)n);
        if (rc == BLE_HS_ENOTSUP) {
            rc = ble_gattc_write_flat(s_link.conn, s_link.rx_handle, frame, (uint16_t)n, write_cb, nullptr);
            if (rc == 0) s_write_inflight = true;
        }
    }
    ESP_LOGI(TAG, "tx cmd %u (%d bytes) rc=%d%s", it->cmd, n, rc, serial ? " serial" : (s_write_inflight ? "" : " no_rsp"));
    if (rc != 0) {
        if (tx_rc_transient(rc)) {
            schedule_tx_retry(rc);
            ESP_LOGW(TAG, "tx cmd %u rc=%d, retry %d in %d ms", it->cmd, rc, s_tx_retry_n,
                     (int)(s_tx_retry_us - esp_timer_get_time()) / 1000);
            return;
        }
        s_wait = WAIT_NONE;
        schedule_tx_retry(rc);
        if (s_tx_retry_n > 8) {
            ESP_LOGW(TAG, "tx cmd %u failed %d times, dropping this command", it->cmd, s_tx_retry_n);
            s_tx_retry = false;
            s_tx_retry_n = 0;
            return;
        }
        ESP_LOGW(TAG, "tx cmd %u rc=%d, retry %d in %d ms", it->cmd, rc, s_tx_retry_n,
                 (int)(s_tx_retry_us - esp_timer_get_time()) / 1000);
        return;
    }
    if (serial) s_write_inflight = false;
    s_tx_retry = false;
    s_tx_retry_n = 0;
    s_wait_deadline = esp_timer_get_time() + (s_wait == WAIT_CONTACTS ? 12000000 : 5000000);
}

static void drain_frames(void)
{
    static notify_slot_t slot;
    while (nq_pop(&slot)) {
        if (slot.len < 1 || slot.len > MC_NOTIFY_MAX) continue;
        mc_frame_t fr;
        if (!mc_parse(slot.data, (int)slot.len, &fr)) continue;
        ESP_LOGI(TAG, "frame %u len %u", fr.code, (unsigned)slot.len);
        apply_frame(&fr);
    }
}

static void abandon_link(const char* why)
{
    ESP_LOGW(TAG, "%s", why);
    s_write_inflight = false;
    s_tx_retry = false;
    s_tx_retry_n = 0;
    app_state_set_conn(CONN_DISCONNECTED, "RETRYING");
    if (s_up) ble_gap_terminate(s_link.conn, BLE_ERR_REM_USER_CONN_TERM);
}

/* Same 1.5 s budget Tab5-Meshtastic uses when a FromRadio completion vanishes
 * on the SDIO tunnel. A CCCD write can disappear the same way. Discovery has
 * a longer budget because the callback chain is several procedures long. */
static void recover_bringup(void)
{
    if (!s_up || s_ready) return;
    int64_t now = esp_timer_get_time();
    if (s_arm_boot && s_sub_us && now - s_sub_us > 1500000) {
        ESP_LOGW(TAG, "cccd completion lost over hosted tunnel");
        s_arm_boot = false;
        s_sub_us = 0;
        s_sub_token++;
        if (++s_sub_tries > 4) {
            abandon_link("subscribe wedged");
            return;
        }
        s_need_subscribe = true;
    }
    if (s_discovering && !s_need_subscribe && !s_arm_boot &&
        s_disc_us && now - s_disc_us > 8000000) {
        s_discovering = false;
        abandon_link("discovery stalled");
    }
}

/* Encryption has to be started on the host callback. The pump-only attempt
 * returned once and then left the bar on CONNECTING. Any failure is retried
 * from the pump; a procedure that never finishes is abandoned below. */
static void start_security(void)
{
    if (!s_up || s_ready || s_discovering) {
        s_need_security = false;
        return;
    }
    int64_t now = esp_timer_get_time();
    if (s_sec_us == 0) s_sec_us = now;
    if (s_sec_retry_us && now < s_sec_retry_us) return;
    int rc = ble_gap_security_initiate(s_link.conn);
    ESP_LOGI(TAG, "security initiate bond=%d rc=%d", s_bonded ? 1 : 0, rc);
    if (rc == 0 || rc == BLE_HS_EALREADY) {
        s_need_security = false;
        s_sec_retry_us = 0;
        return;
    }
    s_need_security = true;
    s_sec_retry_us = now + 1000000;
}

/* A connect that returns success and never raises CONNECT, and a link that
 * never encrypts, both used to sit on CONNECTING. Scan again, or drop the link. */
static bool recover_connect(void)
{
    int64_t now = esp_timer_get_time();
    if (s_connecting && !s_up && s_connect_us && now - s_connect_us > 12000000) {
        ESP_LOGW(TAG, "connect stalled, scanning");
        s_connecting = false;
        s_connect_us = 0;
        ble_gap_conn_cancel();
        if (s_mode == MODE_CONNECT && s_target.have && !s_target.pin_failed) {
            if (++s_setup_fails >= 3) {
                app_state_set_conn(CONN_ERROR, "CONNECT FAIL");
            } else {
                schedule_retry();
            }
        }
        return true;
    }
    if (!s_up || s_ready || s_discovering || s_await_pin) return false;
    if (s_sec_us == 0 || now - s_sec_us < 8000000) return false;
    if (s_sec_tries < 1) {
        s_sec_tries++;
        s_sec_us = now;
        s_sec_retry_us = 0;
        ESP_LOGW(TAG, "security stalled, retry");
        start_security();
        return false;
    }
    if (s_bonded && s_have_peer) {
        ESP_LOGW(TAG, "dropping bond that never encrypted");
        ble_gap_unpair(&s_peer);
        s_bonded = false;
        s_have_peer = false;
    }
    abandon_link("security stalled");
    return true;
}

static void subscribe_tx(void)
{
    if (!s_need_subscribe || !s_up || s_link.cccd_handle == 0) return;
    s_need_subscribe = false;
    uint8_t val[2] = { 0x01, 0x00 };
    s_arm_boot = true;
    int token = ++s_sub_token;
    int rc = ble_gattc_write_flat(s_link.conn, s_link.cccd_handle, val, sizeof(val),
                                  write_cb, (void*)(intptr_t)token);
    ESP_LOGI(TAG, "cccd write handle %u rc=%d", s_link.cccd_handle, rc);
    if (rc != 0) {
        s_arm_boot = false;
        s_sub_us = 0;
        if (++s_sub_tries > 4) {
            s_give_up = true;
            return;
        }
        s_need_subscribe = true;
        return;
    }
    s_sub_us = esp_timer_get_time();
}

static void pump(void)
{
    drain_frames();
    { /* re-read the radio clock (and GPS telemetry) every 30 min */
        static int64_t last;
        int64_t now = esp_timer_get_time();
        if (!s_online) last = now;
        else if (now - last > 30LL * 60 * 1000000) {
            last = now;
            q_simple(Q_SET_TIME, 0);
            if (s_gps == 2) q_simple(Q_TELEM, 0);
        }
    }
    { /* while the radio's GPS is on, read our own position every 2 min (BLE only, no airtime) */
        static int64_t last_gps;
        int64_t now = esp_timer_get_time();
        if (!s_online || s_gps != 2) last_gps = now;
        else if (now - last_gps > 120LL * 1000000) { last_gps = now; q_simple(Q_TELEM, 0); }
    }
    dm_check_timeouts();
    heard_tick();
    {   /* remote request that never answered */
        int64_t now = esp_timer_get_time();
        if (s_req.state == RS_WAITING && now > s_req_deadline) req_done(RS_TIMEOUT, nullptr, 0);
        else if (s_req.state == RS_QUEUED && now - s_req_start_us > 30000000) req_done(RS_FAILED, nullptr, 0);
    }
    if (s_give_up) {
        s_give_up = false;
        abandon_link("subscribe wedged");
        return;
    }
    recover_bringup();
    if (s_need_subscribe) subscribe_tx();
    if (s_need_security && s_up && !s_ready && !s_discovering) start_security();
    if (s_encrypted && s_up && !s_mtu_done && !s_ready && !s_discovering &&
        s_mtu_us && esp_timer_get_time() - s_mtu_us > 3000000) {
        if (s_mtu_tries < 2) request_mtu();
        else {
            abandon_link("mtu stalled");
            return;
        }
    }
    if (recover_connect()) return;
    if (s_retry_us && !s_up && !s_connecting &&
        esp_timer_get_time() >= s_retry_us) {
        s_retry_us = 0;
        if (s_mode == MODE_CONNECT && s_target.have && !s_target.pin_failed) start_scan();
    }
    if (s_need_scan && !s_up && !s_connecting) start_scan();
    if (s_reconnect && !s_up && s_mode == MODE_CONNECT &&
        s_target.have && !s_target.pin_failed) {
        s_reconnect = false;
        begin_connect();
    }
    if (!s_ready || !s_up) return;
    if (__atomic_load_n(&s_boot_queued, __ATOMIC_ACQUIRE) == 0) {
        maybe_boot();
        if (__atomic_load_n(&s_boot_queued, __ATOMIC_ACQUIRE) == 0) return;
    }
    /* One GATT write at a time. Retry a failed write before treating the
     * command as timed out, and never start another command while one is
     * still in the stack (that is how rc=6 used to fail cmd 5/16).
     * Command writes normally use write-without-response (no inflight). This
     * path is for a rare write_flat fallback; do not wait the full 30 s ATT
     * timeout or NimBLE will hang up the link. */
    if (s_write_inflight) {
        if (esp_timer_get_time() > s_wait_deadline) {
            ESP_LOGW(TAG, "write completion lost over hosted tunnel, retrying cmd %u", s_last_item.cmd);
            s_write_inflight = false;
            schedule_tx_retry(BLE_HS_ETIMEOUT);
        } else {
            return;
        }
    }
    if (s_tx_retry) {
        if (esp_timer_get_time() < s_tx_retry_us) return;
        s_tx_retry = false;
        send_item(&s_last_item);
        return;
    }
    if (s_wait != WAIT_NONE) {
        if (esp_timer_get_time() > s_wait_deadline) {
            ESP_LOGW(TAG, "command timeout (wait %d)", s_wait);
            int stalled = s_wait;
            s_wait = WAIT_NONE;
            if (stalled == WAIT_SELF) {
                ESP_LOGW(TAG, "app-start timed out, retrying (no reconnect)");
                q_item_t retry = {};
                retry.cmd = Q_APP_START;
                send_item(&retry);
                return;
            }
            if (stalled == WAIT_CONTACTS) {
                if (!s_chan_done) start_channel_walk();
            }
            if (stalled == WAIT_CHANNEL) {
                if (s_chan_walk) {
                    if (s_chan_tries < 2) {
                        s_chan_tries++;
                        ESP_LOGW(TAG, "channel %u timed out, retry %u", s_chan_idx, s_chan_tries);
                        q_simple(Q_CHANNEL, s_chan_idx);
                    } else {
                        ESP_LOGW(TAG, "channel %u timed out 3 times, will retry after the walk", s_chan_idx);
                        if (s_chan_idx < 64) s_chan_redo |= 1ULL << s_chan_idx;
                        channel_walk_advance();
                    }
                } else if (s_chan_late >= 0) {
                    uint8_t sl = (uint8_t)s_chan_late;
                    if (s_chan_redo_tries[sl] >= 4) {
                        s_chan_redo &= ~(1ULL << sl);
                        ESP_LOGW(TAG, "channel %u unreadable after retries", sl);
                    } else ESP_LOGW(TAG, "channel %u late read timed out (%u)", sl, s_chan_redo_tries[sl]);
                    s_chan_late = -1;
                    s_chan_redo_us = esp_timer_get_time() + 3000000;
                } else ESP_LOGW(TAG, "channel read timed out");
            }
            if (stalled == WAIT_SET_CHAN) {
                ESP_LOGW(TAG, "set channel %u timed out", s_set_idx);
                q_simple(Q_CHANNEL, s_set_idx);
            }
            if (stalled == WAIT_SYNC) {
                s_sync_miss++;
                ESP_LOGW(TAG, "sync timed out, retrying (got %d so far, miss %d)", s_sync_got, s_sync_miss);
                if (s_sync_miss >= 3) {
                    s_tx_retry = false;
                    s_tx_retry_n = 0;
                    s_need_sync = false;
                    s_sync_drain = false;
                    abandon_link("sync stalled");
                } else {
                    s_need_sync = true;
                    s_sync_drain = true;
                }
            }
            if (stalled == WAIT_CONTACT1) flag_result(false, "no reply to contact read");
            if (stalled == WAIT_ONE && s_last_item.cmd == Q_FLAGS_PUT) { flag_result(false, "no reply to update"); s_last_item.cmd = 0; }
            if (stalled == WAIT_ONE && s_last_item.cmd == Q_SEND_CHAN && s_last_item.id) {
                ESP_LOGW(TAG, "post %08lx: no reply from the radio, shown as Sent?", (unsigned long)s_last_item.id);
                heard_unconfirmed(s_last_item.id);
                app_state_update_msg(s_last_item.id, MC_ST_SENT, 0, 0);
                s_last_item.cmd = 0;
            }
        } else {
            return;
        }
    }
    /* Offline-message drain: one SYNC_NEXT at a time, and no other
     * command (battery, telemetry, channel redo) until NO_MORE. */
    bool queued = s_cmds && uxQueueMessagesWaiting(s_cmds) > 0;
    if (s_sync_armed && !s_need_sync && !s_sync_drain && !queued &&
        esp_timer_get_time() - s_last_sync_us > 4000000)
        sync_start_or_continue(false);
    if (s_ready && s_sync_armed && s_need_sync) {
        s_need_sync = false;
        q_item_t sync = {};
        sync.cmd = Q_SYNC;
        s_last_sync_us = esp_timer_get_time();
        if (!s_sync_drain) { s_sync_drain = true; s_sync_got = 0; }
        send_item(&sync);
        return;
    }
    if (s_sync_drain) return;
    if (s_online && s_chan_done && !s_chan_walk && s_chan_redo && s_chan_late < 0 && !queued &&
        esp_timer_get_time() >= s_chan_redo_us) {
        for (int i = 0; i < s_chan_limit && i < 64; ++i) {
            if (!(s_chan_redo & (1ULL << i))) continue;
            if (s_chan_redo_tries[i] >= 5) { s_chan_redo &= ~(1ULL << i); continue; }
            s_chan_late = i;
            s_chan_redo_tries[i]++;
            s_chan_redo_us = esp_timer_get_time() + 400000;
            ESP_LOGI(TAG, "re-read channel %d (try %u)", i, s_chan_redo_tries[i]);
            q_item_t one = {};
            one.cmd = Q_CHANNEL;
            one.arg = (uint8_t)i;
            send_item(&one);
            return;
        }
        s_chan_redo = 0;
    }
    q_item_t it;
    if (s_cmds && xQueueReceive(s_cmds, &it, 0) == pdTRUE) {
        if (it.cmd == Q_SYNC) s_last_sync_us = esp_timer_get_time();
        send_item(&it);
        return;
    }
    if (s_online && s_need_contacts) {
        s_need_contacts = false;
        q_simple(Q_CONTACTS, 0);
    }
}

static void pump_task(void*)
{
    int batt = 0;
    while (true) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
        pump();
        if (s_online && s_ready && ++batt >= 120) { /* ~30 s of idle wakes */
            batt = 0;
            q_simple(Q_BATT, 0);
        }
    }
}

static int dsc_cb(uint16_t conn, const struct ble_gatt_error* err, uint16_t chr_handle,
                  const struct ble_gatt_dsc* dsc, void*)
{
    if (err->status == BLE_HS_EDONE) {
        s_discovering = false;
        if (s_link.cccd_handle) {
            /* Write from this callback stalls the host on this stack. The pump sends it. */
            s_need_subscribe = true;
            kick();
        } else {
            ESP_LOGE(TAG, "TX has no CCCD");
            app_state_set_conn(CONN_ERROR, "NO NOTIFY");
        }
        return 0;
    }
    if (err->status == 0 && dsc && ble_uuid_cmp(&dsc->uuid.u, &k_cccd.u) == 0)
        s_link.cccd_handle = dsc->handle;
    (void)chr_handle;
    return 0;
}

static int chr_cb(uint16_t conn, const struct ble_gatt_error* err, const struct ble_gatt_chr* chr, void*)
{
    if (err->status == BLE_HS_EDONE) {
        if (s_link.tx_handle) {
            /* The service end is often 0xFFFF. Searching that far stalled the radio.
             * The notify switch sits in the next few handles after the TX value. */
            uint16_t end = s_link.tx_handle + 5;
            if (s_link.svc_end >= s_link.tx_handle && s_link.svc_end < end) end = s_link.svc_end;
            ESP_LOGI(TAG, "desc %u-%u", s_link.tx_handle, end);
            ble_gattc_disc_all_dscs(conn, s_link.tx_handle, end, dsc_cb, nullptr);
        }
        else {
            s_discovering = false;
            app_state_set_conn(CONN_ERROR, "NO UART");
        }
        return 0;
    }
    if (err->status != 0 || !chr) return 0;
    if (ble_uuid_cmp(&chr->uuid.u, &k_rx.u) == 0) s_link.rx_handle = chr->val_handle;
    if (ble_uuid_cmp(&chr->uuid.u, &k_tx.u) == 0) s_link.tx_handle = chr->val_handle;
    return 0;
}

static int svc_cb(uint16_t conn, const struct ble_gatt_error* err, const struct ble_gatt_svc* svc, void*)
{
    if (err->status == BLE_HS_EDONE) {
        if (s_link.svc_start)
            ble_gattc_disc_all_chrs(conn, s_link.svc_start, s_link.svc_end, chr_cb, nullptr);
        else {
            s_discovering = false;
            app_state_set_conn(CONN_ERROR, "NOT MESHCORE");
        }
        return 0;
    }
    if (err->status == 0 && svc) {
        s_link.svc_start = svc->start_handle;
        s_link.svc_end = svc->end_handle;
    }
    return 0;
}

static void request_mtu(void)
{
    if (!s_up) return;
    s_mtu_done = false;
    s_mtu_tries++;
    s_mtu_us = esp_timer_get_time();
    int rc = ble_gattc_exchange_mtu(s_link.conn, nullptr, nullptr);
    ESP_LOGI(TAG, "mtu exchange try %d rc=%d", s_mtu_tries, rc);
}

static void start_discovery(void)
{
    if (!s_up || s_discovering || s_ready) return;
    s_discovering = true;
    s_disc_us = esp_timer_get_time();
    int rc = ble_gattc_disc_svc_by_uuid(s_link.conn, &k_svc.u, svc_cb, nullptr);
    if (rc != 0) {
        s_discovering = false;
        ESP_LOGW(TAG, "discover rc=%d", rc);
        abandon_link("discovery failed");
    }
}

static int start_scan(void)
{
    if (!ble_allowed()) return 0;
    uint8_t own = 0;
    if (ble_hs_id_infer_auto(0, &own) != 0) {
        s_need_scan = true;
        return BLE_HS_EUNKNOWN;
    }
    struct ble_gap_disc_params disc = {};
    disc.passive = 0;
    disc.filter_duplicates = 0;
    int rc = ble_gap_disc(own, BLE_HS_FOREVER, &disc, gap_event, nullptr);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "scan rc=%d", rc);
        s_need_scan = true;
    } else {
        s_need_scan = false;
    }
    return rc;
}

static int gap_event(struct ble_gap_event* event, void*)
{
    switch (event->type) {
    case BLE_GAP_EVENT_DISC:
        note_scan(&event->disc);
        return 0;

    case BLE_GAP_EVENT_DISC_COMPLETE:
        ESP_LOGI(TAG, "scan stopped reason=%d", event->disc_complete.reason);
        if (s_connect_after_scan) {
            s_connect_after_scan = false;
            begin_connect();
        }
        return 0;

    case BLE_GAP_EVENT_CONNECT:
        s_connecting = false;
        s_reconnect = false;
        s_connect_us = 0;
        if (event->connect.status != 0) {
            ESP_LOGW(TAG, "connect status=%d", event->connect.status);
            s_up = false;
            s_mode = MODE_CONNECT;
            if (++s_setup_fails >= 3) {
                app_state_set_conn(CONN_ERROR, "CONNECT FAIL");
            } else {
                app_state_set_conn(CONN_DISCONNECTED, "CONNECT FAIL");
                schedule_retry();
            }
            return 0;
        }
        s_up = false;
        memset(&s_link, 0, sizeof(s_link));
        s_link.conn = event->connect.conn_handle;
        s_up = true;
        s_ready = false;
        s_online = false;
        s_wait = WAIT_NONE;
        s_write_inflight = false;
        s_tx_retry = false;
        s_tx_retry_n = 0;
        s_discovering = false;
        s_sub_tries = 0;
        s_give_up = false;
        s_disc_us = 0;
        s_sub_us = 0;
        s_max_channels = 0;
        s_chan_walk = false;
        s_chan_done = false;
        s_chan_redo = 0;
        s_chan_late = -1;
        s_chan_idx = 0;
        clear_session();
        s_need_security = false;
        s_passkey_sent = false;
        s_await_pin = false;
        s_bonded = false;
        s_sec_us = 0;
        s_sec_retry_us = 0;
        s_sec_tries = 0;
        app_state_clear_channels();
        if (s_cmds) xQueueReset(s_cmds);
        s_flag_pending = 0;
        {
            struct ble_gap_conn_desc d;
            if (ble_gap_conn_find(s_link.conn, &d) == 0) {
                s_peer = d.peer_id_addr;
                s_have_peer = true;
                s_bonded = peer_has_bond(s_link.conn);
            }
        }
        show_connecting();
        ESP_LOGI(TAG, "link up handle %u bond=%d", s_link.conn, s_bonded ? 1 : 0);
        /* Encryption first. Starting the MTU exchange in this same callback
         * made the hosted controller drop one of the two procedures, and the
         * bar then sat on CONNECTING or NO REPLY. */
        start_security();
        return 0;

    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        uint8_t action = event->passkey.params.action;
        ESP_LOGI(TAG, "passkey action %u", action);
        struct ble_sm_io io = {};
        io.action = action;
        if (action == BLE_SM_IOACT_INPUT) {
            if (s_target.pin != 0 && !s_target.pin_failed) {
                io.passkey = s_target.pin;
                s_passkey_sent = true;
                s_await_pin = false;
                int rc = ble_sm_inject_io(event->passkey.conn_handle, &io);
                ESP_LOGI(TAG, "injected pin (%s) rc=%d", s_target.pin ? "set" : "none", rc);
            } else {
                ESP_LOGI(TAG, "waiting for typed pin");
                s_await_pin = true;
                app_state_set_conn(CONN_ENTER_PIN, "ENTER PIN");
            }
        } else if (action == BLE_SM_IOACT_DISP) {
            /* Responder is typing. Offer the same static PIN the radio holds. */
            if (s_target.pin != 0 && !s_target.pin_failed) {
                io.passkey = s_target.pin;
                s_passkey_sent = true;
                int rc = ble_sm_inject_io(event->passkey.conn_handle, &io);
                ESP_LOGI(TAG, "displayed pin (%s) rc=%d", s_target.pin ? "set" : "none", rc);
            } else {
                s_await_pin = true;
                app_state_set_conn(CONN_ENTER_PIN, "ENTER PIN");
            }
        } else if (action == BLE_SM_IOACT_NUMCMP) {
            io.numcmp_accept = 1;
            int rc = ble_sm_inject_io(event->passkey.conn_handle, &io);
            ESP_LOGI(TAG, "numeric compare accept rc=%d", rc);
        } else if (action == BLE_SM_IOACT_NONE) {
            ESP_LOGI(TAG, "just works");
        } else {
            ESP_LOGW(TAG, "unsupported passkey action %u", action);
            app_state_set_conn(CONN_ERROR, "PAIRING UNSUPPORTED");
        }
        return 0;
    }

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* The radio lost its keys (reboot, or a new PIN) and asked to pair
         * again. Ignoring that request leaves the old bond in place and the
         * link dies on every attempt. Delete the keys and pair on this link.
         * The saved PIN is injected when the passkey action arrives. */
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ESP_LOGW(TAG, "repeat pair, dropping old bond");
            ble_store_util_delete_peer(&desc.peer_id_addr);
            s_bonded = false;
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    case BLE_GAP_EVENT_PARING_COMPLETE:
        ESP_LOGI(TAG, "pairing complete status=%d", event->pairing_complete.status);
        return 0;

    case BLE_GAP_EVENT_IDENTITY_RESOLVED: {
        char mac[24];
        fmt_addr(event->identity_resolved.peer_id_addr.val, mac, sizeof(mac));
        ESP_LOGI(TAG, "identity %s type %u", mac, event->identity_resolved.peer_id_addr.type);
        s_peer = event->identity_resolved.peer_id_addr;
        s_have_peer = true;
        if (addr_stable(s_peer.type, s_peer.val)) {
            memcpy(s_target.addr, s_peer.val, 6);
            s_target.addr_type = s_peer.type;
            s_target.have = true;
            remember_radio();
        }
        return 0;
    }

    case BLE_GAP_EVENT_ENC_CHANGE:
        if (event->enc_change.status == 0) {
            ESP_LOGI(TAG, "encrypted%s", s_passkey_sent ? " after pair" : " from bond");
            s_need_security = false;
            s_await_pin = false;
            s_sec_us = 0;
            s_encrypted = true;
            remember_radio();
            show_connected();
            if (s_mtu_done && s_mtu >= 64) start_discovery();
            else request_mtu();
        } else {
            ESP_LOGW(TAG, "encrypt failed status=%d", event->enc_change.status);
            /* A rejected passkey is a bad PIN. A failed restore is a stale
             * bond: drop the keys and reconnect. ble_gap_unpair also kills
             * the link, so the fresh pair happens on the next connect.
             * Do not forget the PIN, or every later connect stops and asks. */
            if (s_passkey_sent) {
                s_target.pin_failed = true;
                if (s_have_peer) ble_store_util_delete_peer(&s_peer);
                app_state_set_conn(CONN_ENTER_PIN, "BAD PIN");
            } else if (s_bonded || s_have_peer) {
                ESP_LOGW(TAG, "bond rejected");
                if (s_have_peer) ble_store_util_delete_peer(&s_peer);
                s_bonded = false;
                app_state_set_conn(CONN_DISCONNECTED, "ENCRYPT FAIL");
            } else {
                app_state_set_conn(CONN_DISCONNECTED, "ENCRYPT FAIL");
            }
            ble_gap_terminate(s_link.conn, BLE_ERR_REM_USER_CONN_TERM);
        }
        return 0;

    case BLE_GAP_EVENT_NOTIFY_RX: {
        if (event->notify_rx.attr_handle != s_link.tx_handle && s_link.tx_handle != 0) return 0;
        uint16_t len = OS_MBUF_PKTLEN(event->notify_rx.om);
        static uint8_t buf[MC_NOTIFY_MAX];
        if (len > MC_NOTIFY_MAX) {
            ESP_LOGW(TAG, "notify %u truncated to %d", len, MC_NOTIFY_MAX);
            len = MC_NOTIFY_MAX;
        }
        if (len > 0) os_mbuf_copydata(event->notify_rx.om, 0, len, buf);
        on_notify(buf, (int)len);
        return 0;
    }

    case BLE_GAP_EVENT_DISCONNECT: {
        int reason = event->disconnect.reason;
        bool was_ready = s_ready;
        bool sent_pin = s_passkey_sent;
        ESP_LOGW(TAG, "disconnect reason=%d %s", reason, disc_why(reason));
        if (!ble_allowed()) {
            memset(&s_link, 0, sizeof(s_link));
            ESP_LOGI(TAG, "BLE disconnected; serial interface keeps the session");
            return 0;
        }
        s_up = false;
        memset(&s_link, 0, sizeof(s_link));
        s_ready = false;
        s_online = false;
        s_need_subscribe = false;
        s_arm_boot = false;
        s_discovering = false;
        s_disc_us = 0;
        s_sub_us = 0;
        s_give_up = false;
        s_chan_walk = false;
        s_chan_done = false;
        s_chan_redo = 0;
        s_chan_late = -1;
        s_connecting = false;
        s_connect_us = 0;
        s_need_security = false;
        s_passkey_sent = false;
        s_await_pin = false;
        s_sec_us = 0;
        s_sec_retry_us = 0;
        s_sec_tries = 0;
        s_wait = WAIT_NONE;
        s_write_inflight = false;
        s_sync_drain = false;
        s_need_sync = false;
        s_tx_retry = false;
        s_tx_retry_n = 0;
        clear_session();
        nq_reset();
        if (s_cmds) xQueueReset(s_cmds);
        s_flag_pending = 0;
        /* The radio hangs up with a normal remote disconnect when the PIN
         * is wrong. Reconnecting with that PIN never succeeds. */
        if (sent_pin && !was_ready) s_target.pin_failed = true;
        if (s_target.pin_failed) {
            app_state_set_conn(CONN_ENTER_PIN, "BAD PIN");
            return 0;
        }
        if (s_mode == MODE_CONNECT && s_target.have && was_ready) {
            app_state_set_conn(CONN_DISCONNECTED, "RECONNECTING");
            schedule_retry();
            return 0;
        }
        if (s_mode == MODE_CONNECT && s_target.have) {
            const char* why = disc_why(reason);
            if (++s_setup_fails >= 3) {
                app_state_set_conn(CONN_ERROR, why[0] ? why : "CONNECT FAIL");
                return 0;
            }
            app_state_set_conn(CONN_DISCONNECTED, why[0] ? why : "RECONNECTING");
            schedule_retry();
            return 0;
        }
        app_state_set_conn(CONN_NO_DEVICE, "NO DEVICE");
        return 0;
    }

    case BLE_GAP_EVENT_MTU:
        s_mtu = event->mtu.value;
        s_mtu_done = true;
        ESP_LOGI(TAG, "mtu %u", s_mtu);
        if (s_mtu < 64) {
            ESP_LOGW(TAG, "negotiated mtu %u is short for a companion frame", s_mtu);
            if (s_encrypted && !s_ready && s_mtu_tries < 2) request_mtu();
            else if (s_encrypted && !s_ready) {
                app_state_set_conn(CONN_ERROR, "MTU FAILED");
                ble_gap_terminate(s_link.conn, BLE_ERR_REM_USER_CONN_TERM);
            }
            return 0;
        }
        if (s_encrypted && !s_discovering && !s_ready) start_discovery();
        maybe_boot();
        kick();
        return 0;

    default:
        return 0;
    }
}

static void host_task(void*)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void on_sync(void)
{
#ifdef UI_HAS_MBUS
    if (!ble_allowed()) {
        if (s_local_active) {
            ESP_LOGI(TAG, "BLE host up, radio is the local SX1262 node");
            return;
        }
        ESP_LOGI(TAG, "BLE host up, radio interface is serial (%s)", radio_if_now() == RADIO_IF_SERIAL_MBUS ? "M5-Bus G37/G38" : "Port A G54/G53");
        if (!serial_link_is_open()) serial_bringup(); /* normally already up from ble_transport_start_early() */
        return;
    }
#endif
    if (ble_hs_util_ensure_addr(0) != 0) {
        ESP_LOGE(TAG, "no BLE address");
        return;
    }
    /* ble_att_init applies the Kconfig default when the host task starts. */
    int mrc = ble_att_set_preferred_mtu(MC_ATT_MTU);
    if (mrc != 0) ESP_LOGW(TAG, "preferred mtu rc=%d", mrc);
    saved_device_t dev;
    if (settings_get_active(&dev)) {
        memcpy(s_target.addr, dev.addr, 6);
        s_target.addr_type = dev.addr_type;
        s_target.pin = (uint32_t)atoi(dev.pin);
        snprintf(s_target.name, sizeof(s_target.name), "%s", dev.name);
        s_target.have = true;
        s_target.pin_failed = false;
        s_mode = MODE_CONNECT;
        ESP_LOGI(TAG, "auto-connect %s", dev.name);
        show_connecting();
        reset_retry();
        start_scan();
        return;
    }
    s_mode = MODE_SCAN;
    app_state_clear_scan();
    app_state_set_conn(CONN_SCANNING, "SCANNING");
    start_scan();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset %d", reason);
    s_up = false;
    s_ready = false;
    clear_session();
}

#ifdef UI_HAS_MBUS
/* Incoming companion frame already unwrapped ('>' + length stripped). */
static void serial_on_frame(const uint8_t* data, int len)
{
    on_notify(data, len);
}

static void serial_bringup(void)
{
    const bool mbus = radio_if_now() == RADIO_IF_SERIAL_MBUS;
    if (s_local_active) {
        /* Wio-SX1262 runs from the M5-Bus 3V3 rail: no External 5V needed. */
        if (!native_node_start(serial_on_frame)) {
            app_state_set_conn(CONN_ERROR, "LOCAL RADIO FAIL");
            ESP_LOGE(TAG, "local MeshCore node start failed");
            return;
        }
    } else {
    if (!settings_get_ext5v()) settings_set_ext5v(true);
    board_ext5v_enable(true);
    if (!serial_link_open(serial_on_frame, mbus ? SERIAL_PORT_MBUS : SERIAL_PORT_A)) {
        app_state_set_conn(CONN_ERROR, "SERIAL OPEN FAIL");
        ESP_LOGE(TAG, "serial UART open failed");
        return;
    }
    }
    memset(&s_link, 0, sizeof(s_link));
    s_up = true;
    s_ready = true;
    s_discovering = false;
    s_need_security = false;
    s_mode = MODE_CONNECT;
    snprintf(s_target.name, sizeof(s_target.name), "%s", s_local_active ? "Local SX1262" : "Serial");
    s_target.have = true;
    if (s_cmds) xQueueReset(s_cmds);
    s_flag_pending = 0;
    s_wait = WAIT_NONE;
    /* A fresh serial session (boot, or Port A <-> M5-Bus) reads the channels again. */
    s_online = false;
    s_chan_walk = false;
    s_chan_done = false;
    s_chan_redo = 0;
    s_chan_late = -1;
    app_state_clear_channels();
    clear_session();
    s_mtu_done = true;
    s_mtu = 185;
    show_connecting();
    if (s_local_active) ESP_LOGI(TAG, "local MeshCore node link up (in-process loopback)");
    else ESP_LOGI(TAG, "serial link up UART1 %s 115200", mbus ? "TX=G37 RX=G38 (M5-Bus)" : "TX=G54 RX=G53 (Port A)");
    maybe_boot();
    kick();
}
#endif

void ble_transport_set_radio_if(int iface)
{
#ifndef UI_HAS_MBUS
    (void)iface;
#else
    if (!radio_if_is_wired(iface)) iface = RADIO_IF_BLE;
    settings_set_radio_if(iface);
    const int was = radio_if_now();
    if (iface == RADIO_IF_LOCAL) {
        s_radio_if = iface;
        if (s_local_active) {           /* already the radio: nothing to redo */
            kick();
            return;
        }
        /* The node cannot be stopped once running, so a fresh probe only happens while it is not. */
        if (!local_detect()) {
            ESP_LOGW(TAG, "local detect: no SX1262, staying on %s", radio_if_is_serial(was) ? "serial" : "Bluetooth");
            if (radio_if_is_serial(was)) s_radio_if = was; /* keep the serial radio for this session */
            kick();
            return;
        } else {
            s_reconnect = false;
            s_retry_us = 0;
            s_need_scan = false;
            if (s_up && s_link.conn) ble_gap_terminate(s_link.conn, BLE_ERR_REM_USER_CONN_TERM);
            ble_gap_disc_cancel();
            ble_gap_conn_cancel();
            serial_link_close();
            s_local_active = true;
            s_online = false;
            serial_bringup();
            kick();
            return;
        }
    }
    if (s_local_active) {
        /* Leaving the local node: it keeps receiving in the background (no TX), the UI just stops
         * listening to it. A restart frees the SPI bus completely. */
        s_local_active = false;
        s_online = false;
    }
    if (was == iface) {
        /* Same choice tapped again: (re)connect a serial radio that is not answering. */
        if (radio_if_is_serial(iface) && (!serial_link_is_open() || !s_online)) {
            serial_link_close();
            serial_bringup();
        }
        return;
    }
    s_radio_if = iface;
    if (radio_if_is_serial(iface) && radio_if_is_serial(was)) {
        /* Port A <-> M5-Bus: new UART pins, fresh session on the other radio. */
        serial_link_close();
        s_online = false;
        serial_bringup();
    } else if (radio_if_is_serial(iface)) {
        s_reconnect = false;
        s_retry_us = 0;
        s_need_scan = false;
        if (s_up && s_link.conn) ble_gap_terminate(s_link.conn, BLE_ERR_REM_USER_CONN_TERM);
        ble_gap_disc_cancel();
        ble_gap_conn_cancel();
        serial_bringup();
    } else {
        serial_link_close();
        s_up = false;
        s_ready = false;
        s_online = false;
        clear_session();
        saved_device_t dev;
        if (settings_get_active(&dev)) {
            memcpy(s_target.addr, dev.addr, 6);
            s_target.addr_type = dev.addr_type;
            s_target.pin = (uint32_t)atoi(dev.pin);
            snprintf(s_target.name, sizeof(s_target.name), "%s", dev.name);
            s_target.have = true;
            s_target.pin_failed = false;
            s_mode = MODE_CONNECT;
            show_connecting();
            start_scan();
        } else {
            s_target.have = false;
            s_mode = MODE_SCAN;
            app_state_clear_scan();
            app_state_set_conn(CONN_SCANNING, "SCANNING");
            start_scan();
        }
    }
    kick();
#endif
}

int ble_transport_radio_if(void)
{
#ifdef UI_HAS_MBUS
    if (s_local_active) return RADIO_IF_LOCAL;
    if (radio_if_now() == RADIO_IF_LOCAL) return RADIO_IF_BLE; /* detect found nothing: Bluetooth fallback */
    return radio_if_now();
#else
    return RADIO_IF_BLE;
#endif
}

void ble_transport_start_early(void)
{
    if (!s_cmds) s_cmds = xQueueCreate(Q_MAX, sizeof(q_item_t));
    nq_init();
    if (!s_pump)
        xTaskCreate(pump_task, "mc_pump", 6144, nullptr, 5, &s_pump);
#ifdef UI_HAS_MBUS
    s_radio_if = settings_get_radio_if();
    if (s_radio_if == RADIO_IF_LOCAL && !s_local_active) {
        if (local_detect()) {
            ESP_LOGI(TAG, "radio interface local detect: SX1262 found, starting the native MeshCore node");
            s_local_active = true;
            serial_bringup();
        } else {
            ESP_LOGI(TAG, "radio interface local detect: no SX1262, falling back to the Bluetooth companion");
        }
    }
    if (radio_if_is_serial(s_radio_if) && !serial_link_is_open()) {
        ESP_LOGI(TAG, "radio interface %s: starting it before Bluetooth", s_radio_if == RADIO_IF_SERIAL_MBUS ? "serial (M5-Bus)" : "serial (Port A)");
        serial_bringup();
    }
#endif
}

void ble_transport_start(void)
{
#ifdef UI_HAS_MBUS
    s_radio_if = settings_get_radio_if();
    ESP_LOGI(TAG, "radio interface %s", s_local_active ? "local SX1262 (native MeshCore)" :
                                        s_radio_if == RADIO_IF_SERIAL ? "serial (Port A)" :
                                        s_radio_if == RADIO_IF_SERIAL_MBUS ? "serial (M5-Bus)" : "bluetooth");
#endif
    if (!s_cmds) s_cmds = xQueueCreate(Q_MAX, sizeof(q_item_t));
    nq_init();
    if (!s_pump)
        xTaskCreate(pump_task, "mc_pump", 6144, nullptr, 5, &s_pump);

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_KEYBOARD_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_att_set_preferred_mtu(MC_ATT_MTU);
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
}

void ble_transport_scan(void)
{
    if (!ble_allowed()) {
        ESP_LOGI(TAG, "scan ignored (serial interface)");
        return;
    }
    ESP_LOGI(TAG, "scan button");
    reset_retry();
    s_mode = MODE_SCAN;
    s_connect_after_scan = false;
    s_reconnect = false;
    s_connecting = false;
    s_target.have = false;
    app_state_clear_scan();
    app_state_set_conn(CONN_SCANNING, "SCANNING");
    if (s_up) ble_gap_terminate(s_link.conn, BLE_ERR_REM_USER_CONN_TERM);
    else ble_gap_conn_cancel();
    ble_gap_disc_cancel();
    start_scan();
}

void ble_transport_connect(const uint8_t addr[6], uint8_t addr_type, uint32_t pin, const char* name)
{
    memcpy(s_target.addr, addr, 6);
    s_target.addr_type = addr_type;
    s_target.pin = pin;
    s_target.pin_failed = false;
    s_target.have = true;
    copy_fit(s_target.name, sizeof(s_target.name), name ? name : "");
    reset_retry();
    s_mode = MODE_CONNECT;
    s_connect_after_scan = false;
    char mac[24];
    fmt_addr(addr, mac, sizeof(mac));
    ESP_LOGI(TAG, "pair request %s type %u pin %s name '%s'", mac, addr_type, pin ? "set" : "none", s_target.name);
    show_connecting();
    if (s_up) {
        ble_gap_terminate(s_link.conn, BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    arm_connect();
}

void ble_transport_submit_pin(uint32_t pin)
{
    s_target.pin = pin;
    s_target.pin_failed = false;
    if (s_up) {
        struct ble_sm_io io = {};
        io.action = BLE_SM_IOACT_INPUT;
        io.passkey = pin;
        int rc = ble_sm_inject_io(s_link.conn, &io);
        ESP_LOGI(TAG, "pin inject rc=%d", rc);
        s_passkey_sent = true;
        s_await_pin = false;
        s_sec_us = esp_timer_get_time();
        s_sec_tries = 0;
        show_connecting();
        return;
    }
    /* The link is already gone (bad PIN disconnect). OK has to connect again. */
    if (!s_target.have) return;
    reset_retry();
    s_mode = MODE_CONNECT;
    s_connect_after_scan = false;
    ESP_LOGI(TAG, "pin retry (%s)", pin ? "set" : "none");
    show_connecting();
    arm_connect();
}

/* Restart / shut down from the UI: close the BLE link cleanly so the radio
 * sees a normal disconnect, and stop reconnecting. Nothing is sent. */
void ble_transport_power_down(void)
{
    ESP_LOGI(TAG, "power: closing the radio link before restart/shutdown");
    s_reconnect = false;
    s_connect_after_scan = false;
    s_connecting = false;
    s_target.have = false; /* RAM only: the saved radio stays paired for the next boot */
    ble_gap_disc_cancel();
    if (s_up) ble_gap_terminate(s_link.conn, BLE_ERR_REM_USER_CONN_TERM);
    else ble_gap_conn_cancel();
}

void ble_transport_forget(const uint8_t addr[6])
{
    saved_device_t saved = {};
    bool have_saved = settings_get_active(&saved);
    bool zero = true;
    if (addr) {
        for (int i = 0; i < 6; ++i) if (addr[i]) zero = false;
    }
    const uint8_t* use = nullptr;
    uint8_t use_type = 0;
    if (!zero) {
        use = addr;
        if (s_target.have && memcmp(addr, s_target.addr, 6) == 0) use_type = s_target.addr_type;
        else if (have_saved && memcmp(addr, saved.addr, 6) == 0) use_type = saved.addr_type;
    } else if (have_saved) {
        use = saved.addr;
        use_type = saved.addr_type;
    } else if (s_target.have) {
        use = s_target.addr;
        use_type = s_target.addr_type;
    }
    settings_forget(use);
    if (s_have_peer) ble_gap_unpair(&s_peer);
    else if (use) {
        ble_addr_t peer = {};
        peer.type = use_type;
        memcpy(peer.val, use, 6);
        ble_gap_unpair(&peer);
    }
    s_have_peer = false;
    s_target.have = false;
    s_mode = MODE_SCAN;
    if (s_up) ble_gap_terminate(s_link.conn, BLE_ERR_REM_USER_CONN_TERM);
    else ble_transport_scan();
}

void ble_transport_send_channel(uint8_t channel, const char* text)
{
    if (!text || !text[0] || !s_online) return;
    q_item_t it = {};
    it.cmd = Q_SEND_CHAN;
    it.arg = channel;
    it.ts = (uint32_t)time(nullptr);
    copy_fit(it.text, sizeof(it.text), text);
    mc_msg_t m = {};
    m.kind = MC_MSG_CHAN_OUT;
    m.chan = channel;
    m.ts = it.ts;
    m.status = MC_ST_SENDING;
    snprintf(m.who, sizeof(m.who), "me");
    snprintf(m.text, sizeof(m.text), "%s", it.text);
    it.id = app_state_add_msg(&m);
    if (it.id) {
        heard_t e = {};
        e.id = it.id; e.dm = false; e.chan = channel; e.ts = it.ts;
        if (channel < 64 && (s_chan_key_have & (1ULL << channel))) { memcpy(e.key, s_chan_key[channel], 16); e.have_key = true; }
        heard_start(&e);
    }
    q_push(&it);
}

static void heard_start_dm(uint32_t id, const uint8_t pubkey[32], uint32_t ts, const char* text)
{
    if (!id) return;
    heard_t e = {};
    e.id = id; e.dm = true; e.ts = ts; e.dest = pubkey[0];
    self_info_t self;
    app_state_get_self(&self);
    e.src = self.pubkey[0];
    e.enc_len = (uint16_t)((5 + strlen(text) + 15) / 16 * 16);
    contact_t c;
    e.path_len = -1;
    if (app_state_get_contact(pubkey, &c) && c.path_len > 0) {
        e.path_len = c.path_len; e.path_hs = c.hash_sz ? c.hash_sz : 1;
        memcpy(e.path, c.path, sizeof(e.path));
    }
    heard_start(&e);
}

void ble_transport_send_dm(const uint8_t pubkey[32], const char* text)
{
    if (!pubkey || !text || !text[0] || !s_online) return;
    q_item_t it = {};
    it.cmd = Q_SEND_DM;
    memcpy(it.prefix, pubkey, 6);
    memcpy(it.key, pubkey, 32);
    it.ts = (uint32_t)time(nullptr);
    copy_fit(it.text, sizeof(it.text), text);
    mc_msg_t m = {};
    m.kind = MC_MSG_DM_OUT;
    memcpy(m.prefix, pubkey, 6);
    m.ts = it.ts;
    m.status = MC_ST_SENDING;
    snprintf(m.who, sizeof(m.who), "me");
    snprintf(m.text, sizeof(m.text), "%s", it.text);
    it.id = app_state_add_msg(&m);
    heard_start_dm(it.id, pubkey, it.ts, it.text);
    q_push(&it);
}

void ble_transport_retry_dm(uint32_t id, const uint8_t pubkey[32])
{
    if (!s_online || !pubkey) return;
    mc_msg_t m;
    if (!app_state_get_msg(id, &m)) return;
    q_item_t it = {};
    it.cmd = Q_SEND_DM;
    memcpy(it.prefix, pubkey, 6);
    memcpy(it.key, pubkey, 32);
    it.ts = m.ts;
    it.id = id;
    it.attempt = 0;
    copy_fit(it.text, sizeof(it.text), m.text);
    app_state_update_msg(id, MC_ST_SENDING, 0, 0);
    heard_start_dm(id, pubkey, it.ts, it.text);
    q_push(&it);
}

static void key_cmd(uint8_t q, const uint8_t key[32])
{
    if (!s_online || !key) return;
    q_item_t it = {};
    it.cmd = q;
    memcpy(it.key, key, 32);
    q_push(&it);
}

void ble_transport_reset_path(const uint8_t key[32]) { key_cmd(Q_RESET_PATH, key); s_need_contacts = true; }
void ble_transport_remove_contact(const uint8_t key[32]) { key_cmd(Q_REMOVE, key); }
void ble_transport_share_contact(const uint8_t key[32]) { key_cmd(Q_SHARE, key); }
void ble_transport_set_gps(bool on) { q_simple(Q_SET_GPS, on ? 1 : 0); }
uint8_t ble_transport_channel_slots(void) { return s_chan_limit; }

int ble_transport_set_channel(int idx, const char* name, const uint8_t secret[16], uint8_t kind, uint8_t* out_idx)
{
    if (out_idx) *out_idx = 0;
    if (!s_online || !s_ready) return 3;
    if (!s_chan_done || s_chan_walk) return 5;
    if (!name || !secret) return 4;
    bool del = name[0] == 0;
    if (strlen(name) > 31) return 6;
    uint8_t limit = s_chan_limit >= 1 ? s_chan_limit : 8;
    if (limit > MC_MAX_CHANNELS) limit = MC_MAX_CHANNELS;
    if (idx < 0) {
        static app_snapshot_t* snapp = nullptr;
        if (!snapp) snapp = (app_snapshot_t*)heap_caps_calloc(1, sizeof(app_snapshot_t), MALLOC_CAP_SPIRAM);
        if (!snapp) return 3;
        app_state_snapshot(snapp);
        for (uint8_t i = 0; i < limit; ++i)
            if (!snapp->channels[i].present) { idx = i; break; }
        if (idx < 0) return 2;
    }
    if (idx >= limit) return 2;
    if (!s_cmds || uxQueueSpacesAvailable(s_cmds) == 0) return 5;
    q_item_t it = {};
    it.cmd = Q_SET_CHANNEL;
    it.arg = (uint8_t)idx;
    it.raw_secret = true;
    memcpy(it.secret, secret, 16);
    copy_fit(it.text, sizeof(it.text), name);
    if (!del) {
        app_state_set_channel((uint8_t)idx, name, kind);
        app_state_set_channel_secret((uint8_t)idx, secret);
    } else {
        app_state_set_channel((uint8_t)idx, "", 0);
    }
    q_push(&it);
    if (out_idx) *out_idx = (uint8_t)idx;
    ESP_LOGI(TAG, "%s channel %d '%s'", del ? "delete" : "set", idx, name);
    return 0;
}

void ble_transport_load_channels(void)
{
    if (!s_online || !s_ready || s_chan_walk || s_chan_done) return;
    if (s_wait != WAIT_NONE) return;
    if (s_cmds && uxQueueMessagesWaiting(s_cmds) > 0) return;
    start_channel_walk();
}

void ble_transport_rescan_channels(void)
{
    if (!s_online || !s_chan_done || s_chan_walk) return;
    uint8_t limit = s_chan_limit >= 1 ? s_chan_limit : 8;
    for (uint8_t i = 0; i < limit && i < 64; ++i) { s_chan_redo |= 1ULL << i; s_chan_redo_tries[i] = 0; }
    s_chan_redo_us = 0;
    ESP_LOGI(TAG, "rescan %u channel slots", limit);
    kick();
}

int ble_transport_channels_pending(void)
{
    if (!s_online) return 0;
    if (s_chan_walk) return s_chan_limit > s_chan_idx ? s_chan_limit - s_chan_idx : 1;
    return __builtin_popcountll(s_chan_redo);
}

bool ble_transport_channels_ready(void)
{
    return s_online && s_ready && s_chan_done && !s_chan_walk;
}

/* Hashtag key: first 16 bytes of SHA256(name), name including the '#'. */
static int normalize_hashtag(const char* in, char* out, size_t cap)
{
    if (!in || !out || cap < 3) return 4;
    while (*in == ' ' || *in == '\t') in++;
    size_t n = strlen(in);
    while (n && (in[n - 1] == ' ' || in[n - 1] == '\t')) n--;
    if (n == 0 || (n == 1 && in[0] == '#')) return 4;
    if (in[0] == '#') {
        if (n > 31) return 6;
        memcpy(out, in, n);
        out[n] = 0;
        return 0;
    }
    if (n + 1 > 31) return 6;
    out[0] = '#';
    memcpy(out + 1, in, n);
    out[n + 1] = 0;
    return 0;
}

int ble_transport_add_channel(const char* raw, uint8_t* out_idx)
{
    if (out_idx) *out_idx = 0;
    if (!s_online || !s_ready) return 3;
    if (!s_chan_done || s_chan_walk) return 5;
    char name[MC_NAME_LEN];
    int bad = normalize_hashtag(raw, name, sizeof(name));
    if (bad) return bad;

    static app_snapshot_t* snapp = nullptr; /* too big for the caller's stack */
    if (!snapp) snapp = (app_snapshot_t*)heap_caps_calloc(1, sizeof(app_snapshot_t), MALLOC_CAP_SPIRAM);
    if (!snapp) return 3;
    app_snapshot_t& snap = *snapp;
    app_state_snapshot(&snap);
    uint8_t limit = s_chan_limit >= 1 ? s_chan_limit : 8;
    if (limit > MC_MAX_CHANNELS) limit = MC_MAX_CHANNELS;
    for (uint8_t i = 1; i < limit; ++i) {
        if (!snap.channels[i].present) continue;
        if (strcmp(snap.channels[i].name, name) == 0) {
            if (out_idx) *out_idx = i;
            return 1;
        }
    }
    int slot = -1;
    for (uint8_t i = 1; i < limit; ++i) {
        if (!snap.channels[i].present) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) return 2;
    if (!s_cmds || uxQueueSpacesAvailable(s_cmds) == 0) return 5;

    app_state_set_channel((uint8_t)slot, name, MC_CHAN_HASHTAG);
    q_item_t it = {};
    it.cmd = Q_SET_CHANNEL;
    it.arg = (uint8_t)slot;
    copy_fit(it.text, sizeof(it.text), name);
    q_push(&it);
    if (out_idx) *out_idx = (uint8_t)slot;
    ESP_LOGI(TAG, "add channel %u '%s'", slot, name);
    return 0;
}

void ble_transport_advert(void)
{
    if (!s_online) return;
    q_simple(Q_ADVERT, 0);
}

/* ---------- own radio ---------- */
void ble_transport_advert_mode(bool flood)
{
    if (!s_online) return;
    q_simple(Q_ADVERT_MODE, flood ? 1 : 0);
}

void ble_transport_set_position(int32_t lat_e6, int32_t lon_e6)
{
    if (!s_online) return;
    q_item_t it = {};
    it.cmd = Q_SET_LATLON;
    it.a = lat_e6;
    it.b = lon_e6;
    q_push(&it);
}

void ble_transport_set_name(const char* name)
{
    if (!s_online || !name || !name[0]) return;
    q_item_t it = {};
    it.cmd = Q_SET_NAME;
    copy_fit(it.text, 32, name);
    q_push(&it);
}

void ble_transport_set_radio(uint32_t freq_khz, uint32_t bw_hz, uint8_t sf, uint8_t cr)
{
    if (!s_online) return;
    q_item_t it = {};
    it.cmd = Q_SET_RADIO;
    it.a = (int32_t)freq_khz;
    it.b = (int32_t)bw_hz;
    it.c = sf;
    it.d = cr;
    q_push(&it);
}

void ble_transport_set_tx_power(int8_t dbm)
{
    if (!s_online) return;
    q_item_t it = {};
    it.cmd = Q_SET_TX;
    it.a = dbm;
    q_push(&it);
}


bool ble_transport_add_contact(const contact_t* c)
{
    if (!s_online || !c) return false;
    q_item_t it = {};
    it.cmd = Q_SET_PATH;
    memcpy(it.key, c->pubkey, 32);
    it.c = c->type ? c->type : MC_ADV_CHAT;
    it.e = c->flags;
    if (c->path_len < 0) it.d = 0xFF;
    else {
        uint8_t hs = c->hash_sz ? c->hash_sz : 1;
        it.d = (uint8_t)(((hs - 1) << 6) | (c->path_len & 63));
    }
    int pb = 0;
    if (c->path_len > 0) {
        uint8_t hs = c->hash_sz ? c->hash_sz : 1;
        pb = c->path_len * (int)hs;
        if (pb > (int)sizeof(it.data)) pb = (int)sizeof(it.data);
        if (pb > 0) memcpy(it.data, c->path, (size_t)pb);
    }
    it.dlen = (uint8_t)(pb > 0 ? pb : 0);
    copy_fit(it.text, 32, c->name[0] ? c->name : "node");
    it.u = c->last_advert;
    it.a = c->lat_e6;
    it.b = c->lon_e6;
    q_push(&it);
    return true;
}

void ble_transport_set_contact_path(const uint8_t key[32], uint8_t raw_path_len, const uint8_t* path, int path_bytes)
{
    if (!s_online || !key) return;
    contact_t c;
    if (!app_state_get_contact(key, &c)) return;
    q_item_t it = {};
    it.cmd = Q_SET_PATH;
    memcpy(it.key, key, 32);
    it.c = c.type;
    it.e = c.flags;
    it.d = raw_path_len;
    if (path_bytes > (int)sizeof(it.data)) path_bytes = sizeof(it.data);
    if (path && path_bytes > 0) memcpy(it.data, path, (size_t)path_bytes);
    it.dlen = (uint8_t)(path_bytes > 0 ? path_bytes : 0);
    copy_fit(it.text, 32, c.name);
    it.u = c.last_advert;
    it.a = c.lat_e6;
    it.b = c.lon_e6;
    q_push(&it);
}

bool ble_transport_set_sharing(uint8_t tel_base, uint8_t tel_loc, uint8_t tel_env, uint8_t adv_loc)
{
    if (!s_online) return false;
    self_info_t self;
    app_state_get_self(&self);
    if (!self.other_have) return false;
    if (tel_base > 2 || tel_loc > 2 || tel_env > 2 || adv_loc > 1) return false;
    q_item_t it = {};
    it.cmd = Q_SET_OTHER;
    it.c = self.manual_add;
    it.d = (uint8_t)((tel_env << 4) | (tel_loc << 2) | tel_base);
    it.e = adv_loc;
    it.arg = self.multi_acks;
    q_push(&it);
    return true;
}

bool ble_transport_set_contact_flags(const uint8_t key[32], uint8_t mask, uint8_t val)
{
    if (!s_online || !key || !mask) return false;
    q_item_t it = {};
    it.cmd = Q_FLAGS_GET;
    memcpy(it.key, key, 32);
    it.c = mask;
    it.e = val;
    s_flag_pending++;
    q_push(&it);
    return true;
}

void ble_transport_flag_stats(uint32_t* ok, uint32_t* failed, int* pending, uint32_t* gen)
{
    if (ok) *ok = s_flag_ok;
    if (failed) *failed = s_flag_fail;
    if (pending) *pending = s_flag_pending;
    if (gen) *gen = s_flag_gen;
}

int ble_transport_op_result(uint32_t* gen)
{
    if (gen) *gen = s_op_gen;
    return s_op_ok;
}

/* ---------- remote requests ---------- */
uint32_t ble_transport_request(uint8_t kind, const uint8_t key[32], const void* arg, int arg_len)
{
    return ble_transport_request_tr(kind, key, arg, arg_len, 0);
}

uint32_t ble_transport_request_tr(uint8_t kind, const uint8_t key[32], const void* arg, int arg_len, uint8_t trace_flags)
{
    if (!s_online || !key || kind == RQ_NONE) return 0;
    q_item_t it = {};
    it.cmd = Q_REQ;
    it.arg = kind;
    memcpy(it.key, key, 32);
    memcpy(it.prefix, key, 6);
    if (kind == RQ_NEIGHBOURS && arg && arg_len >= 4) {
        memcpy(it.data, arg, 4);
        it.dlen = 4;
    } else if (kind == RQ_TRACE || kind == RQ_AVG || kind == RQ_REGIONS) {
        if (!arg || arg_len < 1) return 0;
        if (arg_len > (int)sizeof(it.data)) arg_len = sizeof(it.data);
        memcpy(it.data, arg, (size_t)arg_len);
        it.dlen = (uint8_t)arg_len;
        it.c = (kind == RQ_TRACE) ? trace_flags : 0;
    } else if (arg && arg_len > 0) {
        int n = arg_len < (int)sizeof(it.text) - 1 ? arg_len : (int)sizeof(it.text) - 1;
        memcpy(it.text, arg, (size_t)n);
        it.text[n] = 0;
    }
    portENTER_CRITICAL(&s_req_mux);
    it.id = ++s_req_ids;
    memset(&s_req, 0, offsetof(mc_req_t, data));
    s_req.seq = it.id * 16u; /* always moves forward */
    s_req.id = it.id;
    s_req.kind = kind;
    s_req.state = RS_QUEUED;
    memcpy(s_req.key, key, 32);
    s_req.len = 0;
    if (kind == RQ_CLI) copy_fit(s_req.cmd, sizeof(s_req.cmd), it.text);
    else s_req.cmd[0] = 0;
    portEXIT_CRITICAL(&s_req_mux);
    s_req_start_us = esp_timer_get_time();
    q_push(&it);
    ESP_LOGI(TAG, "request %u queued", kind); /* never log a password */
    return it.id;
}

void ble_transport_req_get(mc_req_t* out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_req_mux);
    *out = s_req;
    portEXIT_CRITICAL(&s_req_mux);
}

void ble_transport_req_cancel(void)
{
    portENTER_CRITICAL(&s_req_mux);
    if (s_req.state == RS_QUEUED || s_req.state == RS_WAITING) { s_req.state = RS_IDLE; s_req.seq++; }
    portEXIT_CRITICAL(&s_req_mux);
}

int ble_transport_cli_lines(const uint8_t prefix6[6], cli_line_t* out, int max)
{
    int n = 0;
    portENTER_CRITICAL(&s_req_mux);
    for (int i = 0; i < s_cli_n && n < max; ++i)
        if (!prefix6 || memcmp(s_cli[i].prefix, prefix6, 6) == 0) out[n++] = s_cli[i];
    portEXIT_CRITICAL(&s_req_mux);
    return n;
}

uint32_t ble_transport_cli_gen(void) { return s_cli_gen; }

void ble_transport_refresh_gps(void)
{
    if (s_online && s_gps == 2) { q_simple(Q_TELEM, 0); kick(); }
}

/* ---------- group datagrams (Find My beacons) ---------- */
bool ble_transport_send_channel_data(uint8_t channel, uint16_t data_type, const uint8_t* data, int n)
{
    if (!s_online || channel == 0 || data_type == 0 || !data || n <= 0 || n > 64) return false;
    if (!s_cmds || uxQueueSpacesAvailable(s_cmds) == 0) return false;
    q_item_t it = {};
    it.cmd = Q_SEND_CHAN_DATA;
    it.arg = channel;
    it.a = data_type;
    memcpy(it.data, data, (size_t)n);
    it.dlen = (uint8_t)n;
    q_push(&it);
    return true;
}

bool ble_transport_last_snr(int8_t* snr4)
{
    uint32_t p = s_last_snr_pack;
    if ((p & 0x100u) == 0) return false;
    if (snr4) *snr4 = (int8_t)p;
    return true;
}

bool ble_transport_next_rx_log(rx_log_t* out)
{
    bool got = false;
    portENTER_CRITICAL(&s_req_mux);
    if (s_rxl_tail != s_rxl_head) {
        if (out) *out = s_rxl_ring[s_rxl_tail];
        s_rxl_tail = (s_rxl_tail + 1) % RXL_RING;
        got = true;
    }
    portEXIT_CRITICAL(&s_req_mux);
    return got;
}

bool ble_transport_next_channel_data(chan_data_t* out)
{
    bool got = false;
    portENTER_CRITICAL(&s_req_mux);
    if (s_cd_tail != s_cd_head) {
        if (out) *out = s_cd_ring[s_cd_tail];
        s_cd_tail = (s_cd_tail + 1) % CD_RING;
        got = true;
    }
    portEXIT_CRITICAL(&s_req_mux);
    return got;
}

void ble_transport_channel_data_stats(uint32_t* ok, uint32_t* failed)
{
    if (ok) *ok = s_cd_ok;
    if (failed) *failed = s_cd_fail;
}

int8_t ble_transport_gps_state(void) { return s_gps; }
