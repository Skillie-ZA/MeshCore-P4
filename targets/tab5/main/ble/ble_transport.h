// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
/*
 * Meshcore companion over BLE (Nordic UART).
 *
 * The P4 has no radio. NimBLE runs here and the controller is the onboard C6,
 * with HCI tunnelled over SDIO (esp-hosted). Tab5-Meshtastic learned two
 * facts about that tunnel. FromNum notifications do not arrive when NimBLE is
 * built central-only, so that client polls the readable FromRadio value. A
 * read whose completion never comes back is abandoned after 1.5 s and issued
 * again.
 *
 * This radio answers with TX notifications, one frame each. Those arrive when
 * the peripheral and broadcaster roles are compiled in (sdkconfig.defaults).
 * Commands are queued and written with response, one at a time.
 *
 * The companion answers with frames that need an ATT payload above the
 * default 20 bytes. This client asks for MTU 185, which is what working
 * companions negotiate against the radio's frame cap. Encryption finishes
 * before that exchange: the hosted controller drops one of two procedures
 * started together. Commands start only after notifications are on and the
 * MTU is at least 64: app start, device query, set time, contacts, every
 * channel slot, then sync. Push 0x83 pulls the next queued frame. Replies
 * time out at about 5 s. An idle radio may drop the link; the next scan
 * waits on an exponential backoff. A failure while pairing stops after a
 * couple of tries instead of reconnecting with the same PIN.
 *
 * The lost-callback half of the Meshtastic lesson still applies. The pump
 * abandons a CCCD write that is still outstanding after 1.5 s, and drops the
 * link if discovery never finishes.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "app_state.h"

#ifdef __cplusplus
extern "C" {
#endif

void ble_transport_start(void);
/* Before the C6/NimBLE start: queues + pump, and (Tab5) the serial companion when radio_if is serial,
 * so a serial radio does not wait for (or depend on) the Bluetooth coprocessor. */
void ble_transport_start_early(void);

/* Radio connection: Bluetooth (default) or Serial on Tab5 Port A (G54 TX / G53 RX).
 * On JC1060 these are no-ops / always BLE. */
void ble_transport_set_radio_if(int iface);
int  ble_transport_radio_if(void);


/* Active scan. Meshcore companions advertise a name starting with "MeshCore". */
void ble_transport_scan(void);

/* pin is the companion's BLE passkey (often 123456, or the code on its screen). */
void ble_transport_connect(const uint8_t addr[6], uint8_t addr_type, uint32_t pin, const char* name);

void ble_transport_submit_pin(uint32_t pin);
void ble_transport_forget(const uint8_t addr[6]);
void ble_transport_power_down(void); /* restart/shutdown: disconnect cleanly, stop reconnecting */

void ble_transport_send_channel(uint8_t channel, const char* text);
void ble_transport_send_dm(const uint8_t pubkey[32], const char* text);
/* Tap-to-retry a failed DM: resends with the same timestamp, attempt 0. */
void ble_transport_retry_dm(uint32_t msg_id, const uint8_t pubkey[32]);
void ble_transport_reset_path(const uint8_t pubkey[32]);
void ble_transport_remove_contact(const uint8_t pubkey[32]);
void ble_transport_share_contact(const uint8_t pubkey[32]); /* zero-hop advert of that contact */
/* Add or update a contact on the radio (CMD_ADD_UPDATE_CONTACT). Needs the full 32-byte public key.
 * Used for adverts the radio heard but did not auto-add. Returns false if offline. */
bool ble_transport_add_contact(const contact_t* c);
void ble_transport_set_gps(bool on); /* user request only: custom var gps:1/0 */
uint8_t ble_transport_channel_slots(void);
/* Write a channel slot with a raw 16-byte secret. idx < 0 picks the first free
 * slot. An empty name deletes the slot. Same return codes as add_channel. */
int ble_transport_set_channel(int idx, const char* name, const uint8_t secret[16], uint8_t kind, uint8_t* out_idx);
void ble_transport_advert(void);

/* Ask the radio for every channel slot and publish the named ones. */
void ble_transport_load_channels(void);

/* True once the slot walk has finished and the named channels are published. */
bool ble_transport_channels_ready(void);
/* Re-read every slot one by one while the link is idle, without clearing
 * the list first (Find My "Rescan"). Slots that timed out in the walk are
 * re-read the same way automatically. */
void ble_transport_rescan_channels(void);
/* Slots still to be read (walk or re-reads), 0 when everything is in. */
int ble_transport_channels_pending(void);

/* Create a hashtag channel. A missing '#' is added, and the secret is the
 * first 16 bytes of SHA256 of that name. The first free slot from index 1
 * is used. Index 0 stays the built-in Public channel.
 * Returns 0 when the write is queued (*out_idx is the slot), 1 when that
 * name is already on the radio, 2 when every slot is taken, 3 when the
 * radio is offline, 4 when the name is empty, 5 while slots are still
 * loading, 6 when the name does not fit in 31 bytes. */
int ble_transport_add_channel(const char* name, uint8_t* out_idx);

/* ---------- own radio ---------- */
void ble_transport_advert_mode(bool flood); /* zero-hop or flood self advert */
void ble_transport_set_position(int32_t lat_e6, int32_t lon_e6);
/* Ask our own radio for a fresh GPS reading (local BLE only, no mesh traffic). */
void ble_transport_refresh_gps(void);
void ble_transport_set_name(const char* name);
void ble_transport_set_radio(uint32_t freq_khz, uint32_t bw_hz, uint8_t sf, uint8_t cr);
void ble_transport_set_tx_power(int8_t dbm);
/* Write a contact back to the radio with a new out path (path discovery result). */
/* Last own-radio command: 1 = radio said OK, 0 = refused. gen bumps each result. */
int ble_transport_op_result(uint32_t* gen);
void ble_transport_set_contact_path(const uint8_t key[32], uint8_t raw_path_len, const uint8_t* path, int path_bytes);

/* ---------- sharing permissions (own radio only, nothing goes over the mesh) ----------
 * Radio-wide modes: CMD_SET_OTHER_PARAMS with the other bytes taken from the last SELF_INFO.
 * Each mode 0 deny, 1 allow flagged contacts, 2 allow all; adv_loc 0 none / 1 share.
 * Returns false when offline or the current values were never read. */
bool ble_transport_set_sharing(uint8_t tel_base, uint8_t tel_loc, uint8_t tel_env, uint8_t adv_loc);
/* Contact flags: new = (radio's current flags & ~mask) | (val & mask). The contact is read fresh
 * (CMD_GET_CONTACT_BY_KEY) and written back with CMD_ADD_UPDATE_CONTACT keeping every other byte
 * (type, path, name, advert time, lat/lon). Queued; one at a time. */
bool ble_transport_set_contact_flags(const uint8_t key[32], uint8_t mask, uint8_t val);
/* Results of flag writes since boot (ok / failed) and how many are still queued. gen bumps on each result. */
void ble_transport_flag_stats(uint32_t* ok, uint32_t* failed, int* pending, uint32_t* gen);

/* ---------- remote requests (one at a time, like the phone app) ----------
 * The radio keeps one pending request; a new one replaces the old. The reply
 * push is matched by key prefix or tag, and the raw frame is kept here for
 * the UI to decode. */
enum {
    RQ_NONE = 0,
    RQ_LOGIN,       /* arg = password */
    RQ_STATUS,
    RQ_TELEMETRY,
    RQ_NEIGHBOURS,  /* arg (optional, 4 bytes): count, offset lo, offset hi, key prefix bytes */
    RQ_TRACE,       /* arg = trace path bytes, arg_len hops */
    RQ_DISCOVER,    /* find a path (flood) */
    RQ_CLI,         /* arg = command text */
    RQ_AVG,         /* sensor min/max/avg: arg = u32 start_secs_ago, u32 end_secs_ago (LE) */
    RQ_REGIONS,     /* anonymous regions request (no login, read only): arg = reply path byte + reply path; sent direct only */
};
enum { RS_IDLE = 0, RS_QUEUED, RS_WAITING, RS_DONE, RS_FAILED, RS_TIMEOUT };

typedef struct {
    uint32_t seq;        /* bumps on every new request and every state change */
    uint32_t id;         /* request number, from ble_transport_request() */
    uint8_t  kind;
    uint8_t  state;
    uint8_t  key[32];
    bool     flood;      /* radio sent it by flood (no known path) */
    uint32_t tag;
    uint32_t est_ms;     /* radio's own timeout estimate */
    uint32_t rtt_ms;     /* request to reply */
    uint8_t  err;
    uint16_t len;        /* raw reply frame (push), or CLI reply text */
    uint8_t  data[184];
    char     cmd[MC_TEXT_LEN]; /* CLI command (for the console log) */
} mc_req_t;

/* Returns the request number, or 0 when the radio is offline.
 * trace_flags is stored on a trace (0 = 1-byte hop hashes, 1 = 2 bytes, 2 = 4 bytes).
 * ble_transport_request passes 0, which is what the contact page trace uses. */
uint32_t ble_transport_request(uint8_t kind, const uint8_t key[32], const void* arg, int arg_len);
uint32_t ble_transport_request_tr(uint8_t kind, const uint8_t key[32], const void* arg, int arg_len, uint8_t trace_flags);
void ble_transport_req_get(mc_req_t* out);
void ble_transport_req_cancel(void);

/* Console log of CLI replies from repeaters/rooms (RAM only, newest last). */
typedef struct { uint8_t prefix[6]; bool out; uint32_t ts; char text[MC_TEXT_LEN]; } cli_line_t;
int ble_transport_cli_lines(const uint8_t prefix6[6], cli_line_t* out, int max);
uint32_t ble_transport_cli_gen(void);

/* ---------- group datagrams (Find My fast-GPS beacons) ----------
 * Sent flooded with CMD_SEND_CHANNEL_DATA (firmware v1.15+). Channel 0
 * (Public) is always refused. Received ones (RESP 27) are queued for the UI. */
typedef struct {
    uint8_t  chan;
    uint8_t  path_len; /* as reported: 0xFF = came by a direct route, else flood path byte */
    int8_t   snr4;
    uint16_t dtype;
    uint8_t  len;
    uint8_t  data[64];
} chan_data_t;
bool ble_transport_send_channel_data(uint8_t channel, uint16_t data_type, const uint8_t* data, int n);
/* Raw packets the radio heard (PUSH_LOG_RX_DATA 0x88): SNR x4 of the last hop, RSSI, start of the packet. */
typedef struct {
    int8_t  snr4;
    int8_t  rssi;
    uint8_t len;
    uint8_t data[100];
} rx_log_t;
bool ble_transport_next_rx_log(rx_log_t* out);
/* SNR x4 of the newest packet heard on the air. False until one arrives. */
bool ble_transport_last_snr(int8_t* snr4);
/* Route of a received text message (hop hashes from the RX log), by local message id.
 * Kept in PSRAM for at least 20 minutes (and longer while there is room). */
#define MC_ROUTE_MAX 64          /* 63 one-byte hops (MeshCore's path_len max) */
#define MC_ROUTE_FROM_LOG     0  /* matched from the radio's RX log */
#define MC_ROUTE_FROM_TRACER  1  /* reconstructed from the packet tracer */
#define MC_ROUTE_FROM_CONTACT 2  /* the contact's known outbound path, reversed */
typedef struct {
    uint32_t id;
    uint32_t t_ms;   /* board uptime when stored; 0 = unused */
    uint8_t  n;      /* path bytes (0 = heard directly / direct route) */
    uint8_t  hs;     /* bytes per hop */
    uint8_t  hops;   /* hop count from the packet; 0xFF = direct */
    uint8_t  source; /* MC_ROUTE_FROM_* */
    int8_t   snr4;
    uint8_t  path[MC_ROUTE_MAX];
} mc_route_t;
bool ble_transport_msg_route(uint32_t id, mc_route_t* out);
/* Look up a stored route, or match it again from the 20-minute packet-path cache. */
bool ble_transport_msg_route_fill(uint32_t id, bool dm, uint8_t src_hash,
                                  bool have_meta, uint8_t meta_hops,
                                  int8_t snr4, bool have_snr, mc_route_t* out);
void ble_transport_msg_route_put(uint32_t id, const mc_route_t* r);
/* Our own channel posts / DMs: repeaters heard relaying them (RX log), by local message id. RAM only. */
#define MC_HEARD_MAX 8
typedef struct { uint8_t hash[4]; uint8_t hs; int8_t snr4; } mc_heard_rep_t; /* hs 0: unknown hop, hash[0] = hops left */
typedef struct {
    uint8_t n, more;          /* repeaters listed, plus any beyond MC_HEARD_MAX */
    bool    tracking;         /* sent since this start */
    bool    expired;          /* 30 s listening window over */
    bool    unconfirmed;      /* the radio never answered the send (shown as "Sent?") */
    mc_heard_rep_t rep[MC_HEARD_MAX];
} mc_heard_t;
bool ble_transport_msg_heard(uint32_t id, mc_heard_t* out);
uint32_t ble_transport_heard_gen(void); /* changes whenever any heard data changes */
bool ble_transport_next_channel_data(chan_data_t* out);
void ble_transport_channel_data_stats(uint32_t* ok, uint32_t* failed);
/* Radio GPS: -1 unknown, 0 not fitted, 1 fitted but off, 2 on. */
int8_t ble_transport_gps_state(void);

#ifdef __cplusplus
}
#endif
