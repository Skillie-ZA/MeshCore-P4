// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
/*
 * Tab5-Meshcore — UI-visible state.
 *
 * The BLE task writes it. The LVGL task copies a snapshot and draws. Neither
 * side touches the other's objects.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CONN_BOOT = 0,
    CONN_NO_DEVICE,
    CONN_SCANNING,
    CONN_CONNECTING,
    CONN_ENTER_PIN,
    CONN_PAIRING,
    CONN_SYNCING,
    CONN_ONLINE,
    CONN_DISCONNECTED,
    CONN_ERROR,
};

#define MC_NAME_LEN      32
#define MC_TEXT_LEN      176
#define MC_MAX_SCAN      16
#define MC_MAX_CONTACTS  350
#define MC_MAX_CHANNELS  40
#define MC_MAX_MSGS      150

#define MC_MSG_CHANNEL 0
#define MC_MSG_DM_IN   1
#define MC_MSG_DM_OUT  2
#define MC_MSG_CHAN_OUT 3

typedef struct {
    uint8_t addr[6];
    uint8_t addr_type;
    char    name[MC_NAME_LEN];
    char    pin[8];
} saved_device_t;

typedef struct {
    uint8_t addr[6];
    uint8_t addr_type;
    int8_t  rssi;
    char    name[MC_NAME_LEN];
} scan_item_t;

typedef struct {
    uint8_t pubkey[32];
    char    name[MC_NAME_LEN];
    uint8_t type;       /* 1 chat, 2 repeater, 3 room, 4 sensor */
    int8_t  path_len;   /* -1 = no path yet */
    uint32_t last_advert; /* radio's last-heard time, 0 = unknown */
    uint8_t  path[64];    /* outbound path (the radio stores 64 bytes) */
    int32_t  lat_e6;      /* advertised position, 0/0 = none */
    int32_t  lon_e6;
    uint8_t  flags;       /* radio's contact flags (kept for path updates) */
    uint8_t  hash_sz;     /* bytes per hop in path[] (1 on most meshes) */
} contact_t;

/* A slot is a channel only when the firmware stored a name. A blank name
 * (and an all-zero secret) is an unused slot. Kind comes from the secret. */
enum {
    MC_CHAN_PRIVATE = 1,
    MC_CHAN_PUBLIC  = 2,
    MC_CHAN_HASHTAG = 3,
    MC_CHAN_OPEN    = 4,
};

typedef struct {
    uint8_t idx;
    uint8_t kind;
    char    name[MC_NAME_LEN];
    bool    present;
    bool    have_secret;
    uint8_t secret[16];
} channel_t;

typedef struct {
    uint8_t  kind;
    uint8_t  chan;
    uint8_t  prefix[6];
    char     who[MC_NAME_LEN];
    char     text[MC_TEXT_LEN];
    uint32_t ts;
    uint32_t id;      /* local id, unique across reboots */
    uint8_t  status;  /* MC_ST_* for our own messages */
    uint8_t  attempt; /* 0-based send attempt */
    uint32_t rtt_ms;  /* round trip when delivered */
} mc_msg_t;

enum { MC_ST_NONE = 0, MC_ST_SENDING, MC_ST_SENT, MC_ST_DELIVERED, MC_ST_FAILED, MC_ST_RETRYING };
/* Storage-only records: a deleted message (same id) and a cleared chat. */
#define MC_ST_DELETED 0xFE
#define MC_ST_CLEARED 0xFD

/* Received messages keep hops and SNR in rtt_ms (unused for them):
 * bit 31 set = known, bits 8..15 hop count (0xFF = came by a direct route),
 * bits 0..7 SNR x4 (signed), bit 16 = SNR present. Old records read 0 = unknown. */
#define MC_IN_META(hops, snr4, have_snr) (0x80000000u | ((uint32_t)((hops) & 0xFF) << 8) | ((have_snr) ? 0x10000u : 0u) | (uint8_t)(snr4))
#define MC_IN_KNOWN(v)   (((v) & 0x80000000u) != 0)
#define MC_IN_HOPS(v)    ((int)(((v) >> 8) & 0xFF))
#define MC_IN_HAS_SNR(v) (((v) & 0x10000u) != 0)
#define MC_IN_SNR4(v)    ((int8_t)((v) & 0xFF))

typedef struct {
    char     name[40];
    char     model[40];
    char     ver[24];
    uint8_t  pubkey[32];
    bool     have_key;
    float    freq_mhz;
    float    bw_khz;
    uint8_t  sf;
    uint8_t  cr;
    uint8_t  tx;
    uint8_t  max_tx;
    uint16_t batt_mv;
    uint8_t  max_channels;
    uint16_t max_contacts; /* DEVICE_INFO byte 2 * 2; 0 = unknown */
    int32_t  lat_e6;
    int32_t  lon_e6;
    int8_t   gps;      /* -1 unknown, 0 radio has no GPS, 1 GPS present but off, 2 GPS on */
    uint8_t  time_src; /* 0 not set, 1 radio clock, 2 GPS via radio */
    uint32_t time_sync;   /* board clock when last set from the radio */
    bool     tel_have;    /* self telemetry received */
    bool     tel_gps;     /* telemetry carried a GPS position */
    int32_t  tel_lat_e6, tel_lon_e6, tel_alt_cm;
    uint32_t tel_up_s;    /* board up-time (s) when self telemetry last arrived */
    /* Sharing settings read from SELF_INFO (CMD_SET_OTHER_PARAMS writes them). */
    bool     other_have;
    uint8_t  tel_base, tel_loc, tel_env; /* TELEM_MODE_*: 0 deny, 1 allow flagged contacts, 2 allow all */
    uint8_t  adv_loc;     /* 0 = adverts carry no position, 1 = share */
    uint8_t  manual_add, multi_acks;
} self_info_t;

/* Contact flags (firmware ContactInfo): bit0 favourite, bit1 telemetry base, bit2 location, bit3 environment. */
#define MC_CF_FAV   0x01
#define MC_CF_TBASE 0x02
#define MC_CF_TLOC  0x04
#define MC_CF_TENV  0x08
#define MC_CF_PERMS (MC_CF_TBASE | MC_CF_TLOC | MC_CF_TENV)

typedef struct {
    int          stage;
    char         detail[48];
    self_info_t  self;
    uint16_t     n_scan;
    scan_item_t  scan[MC_MAX_SCAN];
    uint16_t     n_contacts;
    contact_t    contacts[MC_MAX_CONTACTS];
    channel_t    channels[MC_MAX_CHANNELS];
    uint16_t     n_msgs;
    mc_msg_t     msgs[MC_MAX_MSGS];
    uint32_t     gen;
} app_snapshot_t;

void app_state_init(void);
void app_state_set_conn(int stage, const char* detail);
void app_state_clear_scan(void);
void app_state_add_scan(const scan_item_t* item);
void app_state_clear_contacts(void);
void app_state_upsert_contact(const contact_t* c);
void app_state_clear_channels(void);
void app_state_set_channel(uint8_t idx, const char* name, uint8_t kind);
void app_state_set_self(const self_info_t* self);
void app_state_get_self(self_info_t* out);
void app_state_set_battery(uint16_t mv);
void app_state_set_gps(int8_t gps);
void app_state_set_telem(bool gps, int32_t lat_e6, int32_t lon_e6, int32_t alt_cm);
#ifdef UI_HAS_MBUS
/* Local M5-Bus GPS: preferred over radio telemetry when it has a fix.
 * Does not bump gen (label and map pin update separately). */
void app_state_set_local_gps(bool fix, int32_t lat_e6, int32_t lon_e6, int32_t alt_cm);
#endif
void app_state_set_time_src(uint8_t src);
uint32_t app_state_add_msg(const mc_msg_t* msg); /* returns the message id */
/* Channel texts as they arrive from the radio (not history loaded from flash):
 * slot index, sender name, and the start of the body. Small ring, oldest dropped.
 * The body is capped: Find My only needs a Cairn TEAM location (#TEL: / #T:). */
#define MC_POST_TEXT 96
bool app_state_next_chan_post(uint8_t* chan, char* who, int n);
/* text may be null. tn is the size of text, including the trailing nul. */
bool app_state_next_chan_post_ex(uint8_t* chan, char* who, int n, bool* join, char* text, int tn);
void app_state_update_msg(uint32_t id, uint8_t status, uint8_t attempt, uint32_t rtt_ms);
bool app_state_get_msg(uint32_t id, mc_msg_t* out);
void app_state_prepend_msgs(const mc_msg_t* msgs, int n); /* history from storage */
/* Delete one message on this board only (a tombstone is written to storage). */
bool app_state_delete_msg(uint32_t id);
/* Delete every message of a channel (chan=true) or of a DM thread (prefix). */
int  app_state_clear_chat(bool chan, uint8_t ch, const uint8_t prefix6[6]);
void app_state_end_contacts(void);
/* "Heard" events for the map Activity view. Ignored unless enabled. */
void app_state_set_activity(bool on);
void app_state_heard(const uint8_t prefix6[6], const char* name);
bool app_state_next_heard(uint8_t prefix6[6], char* name, uint32_t name_len);
void app_state_remove_contact(const uint8_t pubkey[32]);
void app_state_set_channel_secret(uint8_t idx, const uint8_t secret[16]);
/* Called (from the caller's thread) after a message is added or its status changes. */
void app_state_set_msg_hook(void (*hook)(const mc_msg_t* m));
bool app_state_contact_name(const uint8_t prefix[6], char* out, uint32_t out_len);
/* Same, matching only the first n bytes of the key (room posts carry 4). */
bool app_state_contact_name_n(const uint8_t* prefix, int n, char* out, uint32_t out_len);
bool app_state_get_contact(const uint8_t key[32], contact_t* out);
void app_state_snapshot(app_snapshot_t* out);

/* Adverts the radio heard but did not add (manual-add, hop limit, or contacts full).
 * PUSH_NEW_ADVERT carries the full contact frame, including the 32-byte public key.
 * Kept in RAM only; not wiped by a contacts sync. */
void app_state_put_discovered(const contact_t* c);
bool app_state_get_discovered(const uint8_t key[32], contact_t* out);
/* Match a short prefix (1..32) and/or a name against the discovered list.
 * Returns true when exactly one entry matches. *ambiguous is set when several match. */
bool app_state_find_discovered(const uint8_t* prefix, int prefix_n, const char* name,
                               contact_t* out, bool* ambiguous);
void app_state_drop_discovered(const uint8_t key[32]);

#ifdef __cplusplus
}
#endif
