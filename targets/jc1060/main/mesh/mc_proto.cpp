// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "mc_proto.h"

#include <string.h>

static uint32_t rd_u32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_u32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void copy_z(char* dst, int cap, const uint8_t* src, int n)
{
    int i = 0;
    if (cap < 1) return;
    for (; i < n && i + 1 < cap && src[i]; ++i) dst[i] = (char)src[i];
    dst[i] = 0;
}

static void parse_text_msg(const uint8_t* frame, int len, mc_frame_t* out, bool v3, bool channel)
{
    int i = 1;
    if (v3) {
        if (len < 4) return;
        out->snr4 = (int8_t)frame[1];
        out->have_snr = true;
        i += 3; /* snr + 2 reserved */
    }
    if (channel) {
        if (i >= len) return;
        out->channel = frame[i++];
    } else {
        if (i + 6 > len) return;
        memcpy(out->prefix, frame + i, 6);
        i += 6;
    }
    if (i + 6 > len) return;
    out->raw_path_len = frame[i];
    out->path_len = (int8_t)frame[i++];
    out->txt_type = frame[i++];
    out->timestamp = rd_u32(frame + i);
    i += 4;
    if (out->txt_type == 2 && i + 4 <= len) { memcpy(out->author, frame + i, 4); i += 4; } /* room post author */
    if (i < len) copy_z(out->text, (int)sizeof(out->text), frame + i, len - i);
}

bool mc_parse(const uint8_t* frame, int len, mc_frame_t* out)
{
    if (!frame || len < 1 || !out) return false;
    memset(out, 0, sizeof(*out));
    out->code = frame[0];
    out->path_len = -1;
    out->raw_len = (uint16_t)(len > (int)sizeof(out->raw) ? (int)sizeof(out->raw) : len);
    memcpy(out->raw, frame, out->raw_len);

    switch (frame[0]) {
    case MC_ERR:
        if (len >= 2) out->err = frame[1];
        break;
    case MC_CONTACTS_START:
        if (len >= 5) out->count = rd_u32(frame + 1);
        break;
    case MC_CONTACT:
    case MC_PUSH_NEW_ADVERT:
        /* code + 32 key + type + flags + path_len + 64 path + 32 name + times */
        if (len < 1 + 32 + 2 + 1 + 64 + 32) break;
        memcpy(out->pubkey, frame + 1, 32);
        memcpy(out->prefix, frame + 1, 6);
        out->adv_type = frame[33];
        out->flags = frame[34];
        /* Path byte: 0xFF = no path (flood). Otherwise the low 6 bits are the
         * hop count and the top 2 bits the per-hop hash size minus one. */
        out->raw_path_len = frame[35];
        if (frame[35] == 0xFF) out->path_len = -1;
        else {
            out->path_len = (int8_t)(frame[35] & 63);
            out->hash_sz = (uint8_t)((frame[35] >> 6) + 1);
            int pb = out->path_len * (int)out->hash_sz;
            /* The contact frame carries 64 path bytes. A header that claims more is cut to what is there. */
            if (pb > (int)sizeof(out->path)) {
                out->path_len = (int8_t)((int)sizeof(out->path) / out->hash_sz);
                pb = out->path_len * (int)out->hash_sz;
            }
            if (pb > 0) memcpy(out->path, frame + 36, (size_t)pb);
        }
        copy_z(out->name, (int)sizeof(out->name), frame + 100, 32);
        if (len >= 136) out->timestamp = rd_u32(frame + 132);
        if (len >= 144) { out->lat_e6 = (int32_t)rd_u32(frame + 136); out->lon_e6 = (int32_t)rd_u32(frame + 140); }
        break;
    case MC_SELF_INFO:
        if (len < 58) break;
        out->adv_type = frame[1];
        out->tx = frame[2];
        out->max_tx = frame[3];
        memcpy(out->pubkey, frame + 4, 32);
        out->lat_e6 = (int32_t)rd_u32(frame + 36);
        out->lon_e6 = (int32_t)rd_u32(frame + 40);
        out->freq_mhz = (float)rd_u32(frame + 48) / 1000.f;
        out->bw_khz = (float)rd_u32(frame + 52) / 1000.f;
        out->sf = frame[56];
        out->cr = frame[57];
        out->multi_acks = frame[44];
        out->adv_loc = frame[45];
        out->tel_modes = frame[46];
        out->manual_add = frame[47];
        out->have_other = true;
        if (len > 58) copy_z(out->name, (int)sizeof(out->name), frame + 58, len - 58);
        break;
    case MC_SENT:
        if (len >= 2) out->flood = frame[1] != 0;
        if (len >= 6) out->ack = rd_u32(frame + 2);
        if (len >= 10) out->est_timeout = rd_u32(frame + 6);
        break;
    case MC_PUSH_CONFIRMED:
        if (len >= 5) out->ack = rd_u32(frame + 1);
        if (len >= 9) out->rtt_ms = rd_u32(frame + 5);
        break;
    case MC_PUSH_ADVERT:
    case MC_PUSH_PATH:
        if (len >= 33) memcpy(out->pubkey, frame + 1, 32);
        break;
    case MC_CONTACT_MSG:
        parse_text_msg(frame, len, out, false, false);
        break;
    case MC_CONTACT_MSG_V3:
        parse_text_msg(frame, len, out, true, false);
        break;
    case MC_CHANNEL_MSG:
        parse_text_msg(frame, len, out, false, true);
        break;
    case MC_CHANNEL_MSG_V3:
        parse_text_msg(frame, len, out, true, true);
        break;
    case MC_CURR_TIME:
        if (len >= 5) out->timestamp = rd_u32(frame + 1);
        break;
    case MC_BATTERY:
        if (len >= 3) out->batt_mv = (uint16_t)(frame[1] | (frame[2] << 8));
        break;
    case MC_DEVICE_INFO:
        if (len < 2) break;
        out->fw_proto = frame[1];
        /* Byte 3 is max channel slots once the protocol version is 3.
         * A short notify still carries it; the name strings need the rest. */
        if (out->fw_proto >= 3 && len >= 3)
            out->max_contacts = (uint16_t)frame[2] * 2;
        if (out->fw_proto >= 3 && len >= 4)
            out->max_channels = frame[3];
        if (out->fw_proto >= 3 && len >= 80) {
            copy_z(out->ver, 12, frame + 8, 12);
            copy_z(out->model, (int)sizeof(out->model), frame + 20, 40);
            /* bytes 60-79 are the firmware version string; prefer it */
            if (frame[60]) copy_z(out->ver, (int)sizeof(out->ver), frame + 60, 20);
        }
        break;
    case MC_PUSH_CONTACT_DELETED:
        if (len >= 33) memcpy(out->pubkey, frame + 1, 32);
        break;
    case MC_PUSH_CONTACTS_FULL:
        break;
    case MC_CHANNEL_INFO:
        /* index, 32-byte name, 16-byte secret. A full frame is 50 bytes. */
        if (len < 2) break;
        out->channel = frame[1];
        if (len > 2) {
            int n = len - 2;
            if (n > 32) n = 32;
            copy_z(out->name, (int)sizeof(out->name), frame + 2, n);
        }
        if (len >= 2 + 32 + 16) {
            memcpy(out->secret, frame + 34, 16);
            out->have_secret = true;
        }
        break;
    case MC_PUSH_TELEMETRY: { /* code, reserved, prefix6, LPP bytes */
        int n = len - 8;
        if (n < 0) n = 0;
        if (n > (int)sizeof(out->text)) n = (int)sizeof(out->text);
        memcpy(out->text, frame + 8, n);
        out->count = (uint32_t)n;
        break;
    }
    case MC_CUSTOM_VARS: {
        int n = len - 1;
        if (n < 0) n = 0;
        if (n > (int)sizeof(out->text) - 1) n = (int)sizeof(out->text) - 1;
        memcpy(out->text, frame + 1, n);
        out->text[n] = 0;
        break;
    }
    default:
        break;
    }
    return true;
}

static int put(uint8_t* out, int cap, const uint8_t* src, int n)
{
    if (n < 0 || n > cap) return 0;
    if (n) memcpy(out, src, (size_t)n);
    return n;
}

int mc_build_app_start(uint8_t* out, int cap)
{
    /* Firmware requires len >= 8. Bytes 1..7 are reserved. Name is optional. */
    static const uint8_t frame[] = { MC_CMD_APP_START, 0, 0, 0, 0, 0, 0, 0, 'T', 'a', 'b', '5' };
    return put(out, cap, frame, (int)sizeof(frame));
}

int mc_build_device_query(uint8_t* out, int cap)
{
    /* Second byte is the companion protocol version the app speaks. */
    uint8_t frame[2] = { MC_CMD_DEVICE_QUERY, 3 };
    return put(out, cap, frame, 2);
}

int mc_build_cmd1(uint8_t* out, int cap, uint8_t code)
{
    if (cap < 1) return 0;
    out[0] = code;
    return 1;
}

int mc_build_set_var(uint8_t* out, int cap, const char* nv)
{
    int n = (int)strlen(nv);
    if (cap < n + 1) return 0;
    out[0] = MC_CMD_SET_VAR;
    memcpy(out + 1, nv, n);
    return n + 1;
}

int mc_build_set_time(uint8_t* out, int cap, uint32_t unix_s)
{
    if (cap < 5) return 0;
    out[0] = MC_CMD_SET_TIME;
    wr_u32(out + 1, unix_s);
    return 5;
}

int mc_build_get_contacts(uint8_t* out, int cap)
{
    if (cap < 1) return 0;
    out[0] = MC_CMD_GET_CONTACTS;
    return 1;
}

int mc_build_get_channel(uint8_t* out, int cap, uint8_t idx)
{
    if (cap < 2) return 0;
    out[0] = MC_CMD_GET_CHANNEL;
    out[1] = idx;
    return 2;
}

int mc_build_set_channel(uint8_t* out, int cap, uint8_t idx, const char* name, const uint8_t secret[16])
{
    /* 0x20, index, 32-byte name, 16-byte secret. A 32-byte secret is rejected. */
    if (!out || cap < 50 || !secret) return 0;
    memset(out, 0, 50);
    out[0] = MC_CMD_SET_CHANNEL;
    out[1] = idx;
    if (!name) name = "";
    size_t n = strlen(name);
    if (n > 31) n = 31;
    if (n) memcpy(out + 2, name, n);
    memcpy(out + 34, secret, 16);
    return 50;
}

int mc_build_sync(uint8_t* out, int cap)
{
    if (cap < 1) return 0;
    out[0] = MC_CMD_SYNC_NEXT;
    return 1;
}

int mc_build_battery(uint8_t* out, int cap)
{
    if (cap < 1) return 0;
    out[0] = MC_CMD_GET_BATT;
    return 1;
}

int mc_build_advert(uint8_t* out, int cap)
{
    /* Optional second byte 1 would flood. Zero-hop keeps the first advert local. */
    if (cap < 1) return 0;
    out[0] = MC_CMD_SELF_ADVERT;
    return 1;
}

int mc_build_send_channel(uint8_t* out, int cap, uint8_t idx, uint32_t ts, const char* text)
{
    if (!text) text = "";
    int tlen = (int)strlen(text);
    if (tlen > MC_MAX_TEXT) tlen = MC_MAX_TEXT;
    if (cap < 7 + tlen) return 0;
    out[0] = MC_CMD_SEND_CHANNEL;
    out[1] = 0; /* TXT_TYPE_PLAIN */
    out[2] = idx;
    wr_u32(out + 3, ts);
    memcpy(out + 7, text, (size_t)tlen);
    return 7 + tlen;
}

int mc_build_send_dm(uint8_t* out, int cap, const uint8_t prefix[6], uint32_t ts, uint8_t attempt, const char* text)
{
    if (!prefix || !text) return 0;
    int tlen = (int)strlen(text);
    if (tlen > MC_MAX_TEXT) tlen = MC_MAX_TEXT;
    if (cap < 14 + tlen) return 0;
    out[0] = MC_CMD_SEND_TXT;
    out[1] = 0; /* TXT_TYPE_PLAIN */
    out[2] = attempt;
    wr_u32(out + 3, ts);
    memcpy(out + 7, prefix, 6);
    memcpy(out + 13, text, (size_t)tlen);
    return 13 + tlen;
}

int mc_build_get_time(uint8_t* out, int cap)
{
    if (cap < 1) return 0;
    out[0] = MC_CMD_GET_TIME;
    return 1;
}

int mc_build_key_cmd(uint8_t* out, int cap, uint8_t cmd, const uint8_t key[32])
{
    if (!key || cap < 33) return 0;
    out[0] = cmd;
    memcpy(out + 1, key, 32);
    return 33;
}

int mc_build_advert_mode(uint8_t* out, int cap, bool flood)
{
    if (cap < 2) return 0;
    out[0] = MC_CMD_SELF_ADVERT;
    out[1] = flood ? 1 : 0;
    return 2;
}

int mc_build_set_latlon(uint8_t* out, int cap, int32_t lat_e6, int32_t lon_e6)
{
    if (cap < 9) return 0;
    out[0] = MC_CMD_SET_LATLON;
    wr_u32(out + 1, (uint32_t)lat_e6);
    wr_u32(out + 5, (uint32_t)lon_e6);
    return 9;
}

int mc_build_set_name(uint8_t* out, int cap, const char* name)
{
    int n = name ? (int)strlen(name) : 0;
    if (n > 31) n = 31;
    if (n < 1 || cap < n + 1) return 0;
    out[0] = MC_CMD_SET_ADVERT_NAME;
    memcpy(out + 1, name, (size_t)n);
    return n + 1;
}

int mc_build_set_radio(uint8_t* out, int cap, uint32_t freq_khz, uint32_t bw_hz, uint8_t sf, uint8_t cr)
{
    if (cap < 11) return 0;
    out[0] = MC_CMD_SET_RADIO_PARAMS;
    wr_u32(out + 1, freq_khz);
    wr_u32(out + 5, bw_hz);
    out[9] = sf;
    out[10] = cr;
    return 11;
}

int mc_build_set_tx(uint8_t* out, int cap, int8_t dbm)
{
    if (cap < 2) return 0;
    out[0] = MC_CMD_SET_TX_POWER;
    out[1] = (uint8_t)dbm;
    return 2;
}

int mc_build_login(uint8_t* out, int cap, const uint8_t key[32], const char* password)
{
    int n = password ? (int)strlen(password) : 0;
    if (n > 15) n = 15; /* firmware password field is 16 bytes */
    if (!key || cap < 33 + n + 1) return 0;
    out[0] = MC_CMD_SEND_LOGIN;
    memcpy(out + 1, key, 32);
    if (n) memcpy(out + 33, password, (size_t)n);
    out[33 + n] = 0;
    return 33 + n + 1;
}

int mc_build_telemetry_req(uint8_t* out, int cap, const uint8_t key[32])
{
    if (!key || cap < 36) return 0;
    out[0] = MC_CMD_TELEMETRY_REQ;
    out[1] = out[2] = out[3] = 0; /* reserved */
    memcpy(out + 4, key, 32);
    return 36;
}

int mc_build_binary_req(uint8_t* out, int cap, const uint8_t key[32], const uint8_t* data, int n)
{
    if (!key || n < 1 || cap < 33 + n) return 0;
    out[0] = MC_CMD_SEND_BINARY_REQ;
    memcpy(out + 1, key, 32);
    memcpy(out + 33, data, (size_t)n);
    return 33 + n;
}

int mc_build_path_discovery(uint8_t* out, int cap, const uint8_t key[32])
{
    if (!key || cap < 34) return 0;
    out[0] = MC_CMD_PATH_DISCOVERY;
    out[1] = 0; /* reserved, must be 0 */
    memcpy(out + 2, key, 32);
    return 34;
}

int mc_build_trace(uint8_t* out, int cap, uint32_t tag, uint8_t flags, const uint8_t* path, int n)
{
    if (!path || n < 1 || cap < 10 + n) return 0;
    out[0] = MC_CMD_SEND_TRACE;
    wr_u32(out + 1, tag);
    wr_u32(out + 5, 0); /* auth */
    out[9] = flags;
    memcpy(out + 10, path, (size_t)n);
    return 10 + n;
}

int mc_build_send_cli(uint8_t* out, int cap, const uint8_t prefix[6], uint32_t ts, const char* text)
{
    if (!prefix || !text) return 0;
    int tlen = (int)strlen(text);
    if (tlen > MC_MAX_TEXT) tlen = MC_MAX_TEXT;
    if (cap < 13 + tlen) return 0;
    out[0] = MC_CMD_SEND_TXT;
    out[1] = MC_TXT_CLI;
    out[2] = 0; /* attempt */
    wr_u32(out + 3, ts);
    memcpy(out + 7, prefix, 6);
    memcpy(out + 13, text, (size_t)tlen);
    return 13 + tlen;
}

int mc_build_update_contact(uint8_t* out, int cap, const uint8_t key[32], uint8_t type, uint8_t flags,
                            uint8_t path_len, const uint8_t* path, int path_bytes, const char* name,
                            uint32_t last_advert, int32_t lat_e6, int32_t lon_e6)
{
    const int n = 1 + 32 + 3 + 64 + 32 + 4 + 8;
    if (!key || cap < n) return 0;
    memset(out, 0, (size_t)n);
    out[0] = MC_CMD_ADD_UPDATE_CONTACT;
    memcpy(out + 1, key, 32);
    out[33] = type;
    out[34] = flags;
    out[35] = path_len;
    if (path && path_bytes > 0) memcpy(out + 36, path, (size_t)(path_bytes > 64 ? 64 : path_bytes));
    if (name) { size_t l = strlen(name); if (l > 31) l = 31; memcpy(out + 100, name, l); }
    wr_u32(out + 132, last_advert);
    wr_u32(out + 136, (uint32_t)lat_e6);
    wr_u32(out + 140, (uint32_t)lon_e6);
    return n;
}

int mc_build_set_other(uint8_t* out, int cap, uint8_t manual_add, uint8_t tel_modes, uint8_t adv_loc, uint8_t multi_acks)
{
    if (!out || cap < 5) return 0;
    out[0] = MC_CMD_SET_OTHER_PARAMS;
    out[1] = manual_add;
    out[2] = (uint8_t)(tel_modes & 0x3F);
    out[3] = adv_loc;
    out[4] = multi_acks;
    return 5;
}

int mc_build_send_channel_data(uint8_t* out, int cap, uint8_t idx, uint16_t data_type, const uint8_t* data, int n)
{
    if (!out || n < 0 || n > 165 || cap < 5 + n || data_type == 0) return 0;
    out[0] = MC_CMD_SEND_CHANNEL_DATA;
    out[1] = idx;
    out[2] = 0xFF; /* flood */
    out[3] = (uint8_t)(data_type & 0xFF);
    out[4] = (uint8_t)(data_type >> 8);
    if (n > 0) memcpy(out + 5, data, (size_t)n);
    return 5 + n;
}
