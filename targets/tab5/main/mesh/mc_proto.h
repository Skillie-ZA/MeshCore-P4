// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Meshcore companion frames. Pure encode/decode of the byte layout in
 * examples/companion_radio/MyMesh.cpp (firmware v1.12+). No BLE, no LVGL.
 *
 * One BLE notification is one frame. Multi-byte integers are little-endian.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    MC_CMD_APP_START       = 1,
    MC_CMD_SEND_TXT        = 2,
    MC_CMD_SEND_CHANNEL    = 3,
    MC_CMD_GET_CONTACTS    = 4,
    MC_CMD_GET_TIME        = 5,
    MC_CMD_SET_TIME        = 6,
    MC_CMD_GET_VARS        = 40, /* custom vars, e.g. "gps:1" */
    MC_CMD_SET_VAR         = 41,
    MC_CMD_TELEMETRY_REQ   = 39, /* 4-byte frame = self telemetry */
    MC_CMD_SELF_ADVERT     = 7,
    MC_CMD_SYNC_NEXT       = 10,
    MC_CMD_RESET_PATH      = 13,
    MC_CMD_REMOVE_CONTACT  = 15,
    MC_CMD_SHARE_CONTACT   = 16,
    MC_CMD_GET_BATT        = 20,
    MC_CMD_DEVICE_QUERY    = 22,
    MC_CMD_GET_CHANNEL     = 31,
    MC_CMD_SET_CHANNEL     = 32,
    MC_CMD_SET_ADVERT_NAME = 8,
    MC_CMD_ADD_UPDATE_CONTACT = 9,
    MC_CMD_SET_RADIO_PARAMS = 11,
    MC_CMD_SET_TX_POWER    = 12,
    MC_CMD_SET_LATLON      = 14,
    MC_CMD_SEND_LOGIN      = 26,
    MC_CMD_SEND_STATUS_REQ = 27,
    MC_CMD_LOGOUT          = 29,
    MC_CMD_SEND_TRACE      = 36,
    MC_CMD_SEND_BINARY_REQ = 50,
    MC_CMD_PATH_DISCOVERY  = 52,
    MC_CMD_SEND_CHANNEL_DATA = 62, /* group datagram (firmware v1.15+ layout) */
    MC_CMD_GET_CONTACT_BY_KEY = 30, /* reply: one RESP_CODE_CONTACT frame */
    MC_CMD_SET_OTHER_PARAMS = 38,   /* manual_add, telemetry modes, advert location policy, multi_acks */
};

/* Text types inside a direct message (TxtDataHelpers.h). */
enum {
    MC_TXT_PLAIN  = 0,
    MC_TXT_CLI    = 1, /* repeater/room command or its reply */
    MC_TXT_SIGNED = 2, /* room server post: 4-byte author prefix first */
};

/* Binary request types (simple_repeater / room / sensor). */
enum {
    MC_REQ_STATUS     = 0x01,
    MC_REQ_TELEMETRY  = 0x03,
    MC_REQ_NEIGHBOURS = 0x06,
};

enum {
    MC_OK                  = 0,
    MC_ERR                 = 1,
    MC_CONTACTS_START      = 2,
    MC_CONTACT             = 3,
    MC_CONTACTS_END        = 4,
    MC_SELF_INFO           = 5,
    MC_SENT                = 6,
    MC_CONTACT_MSG         = 7,
    MC_CHANNEL_MSG         = 8,
    MC_CURR_TIME           = 9,
    MC_NO_MORE             = 10,
    MC_BATTERY             = 12,
    MC_CUSTOM_VARS         = 21,
    MC_DEVICE_INFO         = 13,
    MC_CONTACT_MSG_V3      = 16,
    MC_CHANNEL_MSG_V3      = 17,
    MC_CHANNEL_INFO        = 18,
    MC_CHANNEL_DATA        = 27, /* RESP_CODE_CHANNEL_DATA_RECV: a group datagram */
    MC_PUSH_ADVERT         = 0x80,
    MC_PUSH_PATH           = 0x81,
    MC_PUSH_CONFIRMED      = 0x82,
    MC_PUSH_MSG_WAITING    = 0x83,
    MC_PUSH_NEW_ADVERT     = 0x8A,
    MC_PUSH_TELEMETRY      = 0x8B,
    MC_PUSH_LOGIN_OK       = 0x85,
    MC_PUSH_LOGIN_FAIL     = 0x86,
    MC_PUSH_STATUS         = 0x87,
    MC_PUSH_TRACE          = 0x89,
    MC_PUSH_BINARY         = 0x8C,
    MC_PUSH_PATH_FOUND     = 0x8D,
    MC_PUSH_CONTACT_DELETED = 0x8F,
    MC_PUSH_CONTACTS_FULL  = 0x90,
    MC_PUSH_LOG_RX         = 0x88, /* every packet the radio heard: snr x4, rssi, raw packet */
};

enum {
    MC_ADV_CHAT     = 1,
    MC_ADV_REPEATER = 2,
    MC_ADV_ROOM     = 3,
    MC_ADV_SENSOR   = 4,
};

typedef struct {
    uint8_t  code;
    uint8_t  err;
    uint32_t count;
    uint8_t  pubkey[32];
    uint8_t  prefix[6];
    uint8_t  adv_type;
    uint8_t  flags;
    int8_t   path_len;
    int32_t  lat_e6;
    int32_t  lon_e6;
    char     name[40];
    char     model[40];
    char     ver[24];
    char     text[176];
    uint8_t  path[64];
    uint32_t est_timeout;
    uint32_t rtt_ms;
    uint8_t  channel;
    uint8_t  secret[16];
    bool     have_secret;
    uint8_t  txt_type;
    uint8_t  tx;
    uint8_t  max_tx;
    uint8_t  sf;
    uint8_t  cr;
    uint8_t  max_channels;
    uint16_t max_contacts; /* DEVICE_INFO byte 2 * 2 */
    uint8_t  fw_proto;
    uint16_t batt_mv;
    uint32_t timestamp;
    uint32_t ack;
    float    freq_mhz;
    float    bw_khz;
    bool     flood;
    int8_t   snr4;        /* message SNR x4 (v3 frames), 0 = unknown */
    bool     have_snr;
    uint8_t  author[4];   /* room post author prefix (txt_type 2) */
    uint8_t  raw_path_len;/* path byte as sent: 0xFF = direct route / no path */
    uint8_t  hash_sz;     /* bytes per hop in path[] (contact frames) */
    uint16_t raw_len;     /* the whole frame, for variable pushes */
    uint8_t  raw[184];
    /* SELF_INFO bytes 44..47 (companion v5+): multi_acks, advert_loc_policy,
     * telemetry modes (env<<4 | loc<<2 | base, each 0 deny / 1 flagged / 2 all), manual_add_contacts */
    bool     have_other;
    uint8_t  multi_acks, adv_loc, tel_modes, manual_add;
} mc_frame_t;

/* Returns false when the buffer is empty. Unknown codes still return true
 * with only `code` set, so the caller can ignore them. */
bool mc_parse(const uint8_t* frame, int len, mc_frame_t* out);

int mc_build_app_start(uint8_t* out, int cap);
int mc_build_device_query(uint8_t* out, int cap);
int mc_build_cmd1(uint8_t* out, int cap, uint8_t code);
int mc_build_set_var(uint8_t* out, int cap, const char* name_value);
int mc_build_set_time(uint8_t* out, int cap, uint32_t unix_s);
int mc_build_get_contacts(uint8_t* out, int cap);
int mc_build_get_channel(uint8_t* out, int cap, uint8_t idx);
int mc_build_set_channel(uint8_t* out, int cap, uint8_t idx, const char* name, const uint8_t secret[16]);
int mc_build_sync(uint8_t* out, int cap);
int mc_build_battery(uint8_t* out, int cap);
int mc_build_advert(uint8_t* out, int cap);
int mc_build_send_channel(uint8_t* out, int cap, uint8_t idx, uint32_t ts, const char* text);
int mc_build_send_dm(uint8_t* out, int cap, const uint8_t prefix[6], uint32_t ts, uint8_t attempt, const char* text);
int mc_build_get_time(uint8_t* out, int cap);
/* CMD_SET_OTHER_PARAMS (38): manual_add, tel_modes, adv_loc, multi_acks - every byte must be the
 * radio's current value except the one being changed (read-modify-write, like meshcore_py). */
int mc_build_set_other(uint8_t* out, int cap, uint8_t manual_add, uint8_t tel_modes, uint8_t adv_loc, uint8_t multi_acks);
/* cmd + 32-byte public key: reset path, remove contact, share contact. */
int mc_build_key_cmd(uint8_t* out, int cap, uint8_t cmd, const uint8_t key[32]);

int mc_build_advert_mode(uint8_t* out, int cap, bool flood);
int mc_build_set_latlon(uint8_t* out, int cap, int32_t lat_e6, int32_t lon_e6);
int mc_build_set_name(uint8_t* out, int cap, const char* name);
int mc_build_set_radio(uint8_t* out, int cap, uint32_t freq_khz, uint32_t bw_hz, uint8_t sf, uint8_t cr);
int mc_build_set_tx(uint8_t* out, int cap, int8_t dbm);
/* key + password (may be empty) */
int mc_build_login(uint8_t* out, int cap, const uint8_t key[32], const char* password);
int mc_build_telemetry_req(uint8_t* out, int cap, const uint8_t key[32]);
int mc_build_binary_req(uint8_t* out, int cap, const uint8_t key[32], const uint8_t* data, int n);
int mc_build_path_discovery(uint8_t* out, int cap, const uint8_t key[32]);
/* CMD_SEND_CHANNEL_DATA, flooded: 0x3E, channel, path_len 0xFF, data_type (LE), payload. */
int mc_build_send_channel_data(uint8_t* out, int cap, uint8_t idx, uint16_t data_type, const uint8_t* data, int n);
int mc_build_trace(uint8_t* out, int cap, uint32_t tag, uint8_t flags, const uint8_t* path, int n);
/* Remote CLI text (txt_type 1) to a repeater/room. */
int mc_build_send_cli(uint8_t* out, int cap, const uint8_t prefix[6], uint32_t ts, const char* text);
/* CMD_ADD_UPDATE_CONTACT with a new out path (same layout as a contact frame). */
int mc_build_update_contact(uint8_t* out, int cap, const uint8_t key[32], uint8_t type, uint8_t flags,
                            uint8_t path_len, const uint8_t* path, int path_bytes, const char* name,
                            uint32_t last_advert, int32_t lat_e6, int32_t lon_e6);

#define MC_MAX_TEXT 160 /* firmware MAX_TEXT_LEN */

#ifdef __cplusplus
}
#endif
