// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Native MeshCore node on the Tab5 (ESP32-P4) driving a Seeed Wio-SX1262 on the M5-Bus.
 * Upstream MeshCore companion_radio (MyMesh) runs in-process; the existing UI talks to it with the
 * same companion frames it uses over BLE/serial, through an in-memory loopback.
 *
 * Wio-SX1262 wiring (M5-Bus): SCK G5, MISO G19, MOSI G18, NSS G47, RST G48, BUSY G4, DIO1 G3,
 * RF_SW G45 (driven as RX-enable), DIO2 = RF switch, TCXO on DIO3 (1.8 V), 3V3 + GND.
 *
 * TX: transmit is blocked in the radio driver until native_node_set_tx_enabled(true) is called from
 * an explicit user action (the UI asks "Antenna is on - enable TX"). The choice is saved in NVS and
 * kept across restarts (loaded in native_node_start); it is never set automatically.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NATIVE_PIN_SCK   5
#define NATIVE_PIN_MISO  19
#define NATIVE_PIN_MOSI  18
#define NATIVE_PIN_NSS   47
#define NATIVE_PIN_RST   48
#define NATIVE_PIN_BUSY  4
#define NATIVE_PIN_DIO1  3
#define NATIVE_PIN_RXEN  45

#define NATIVE_TX_MIN_DBM  (-9)
#define NATIVE_TX_MAX_DBM  22   /* SX1262 / Wio-SX1262 PA limit */

typedef struct {
    uint8_t  valid;          /* 1 once the wizard saved it */
    float    freq_mhz;       /* 150..960 */
    float    bw_khz;         /* 7.8 .. 500 */
    uint8_t  sf;             /* 5..12 */
    uint8_t  cr;             /* 5..8 (4/5..4/8) */
    int8_t   tx_dbm;         /* -9..22 */
    uint8_t  sync_word;      /* 0x12 = MeshCore private */
    uint16_t preamble;       /* 0 = MeshCore auto (32 for SF<=8, else 16) */
    float    tcxo_v;         /* 0 = XTAL, 1.6..3.3; Wio-SX1262 = 1.8 */
    uint8_t  dio2_rf_sw;     /* 1 = DIO2 drives the RF switch */
    int8_t   rxen_gpio;      /* -1 = none, Wio on Tab5 = 45 */
    uint8_t  crc;            /* 1 = CRC on (MeshCore default) */
    uint8_t  iq_inv;         /* 0 = normal IQ (MeshCore default) */
    uint8_t  rx_boost;       /* 1 = SX126x boosted RX gain */
    uint8_t  path_hash_size; /* 1..3 bytes */
    char     name[32];
} native_radio_cfg_t;

typedef struct {
    bool     found;
    uint8_t  status;         /* GetStatus byte */
    uint16_t errors;         /* GetDeviceErrors */
    uint8_t  sync_msb, sync_lsb; /* LoRa sync word regs 0x0740/0x0741 after reset */
    bool     busy_ok;        /* BUSY went high on reset and low again */
    uint32_t busy_ms;        /* time BUSY took to drop after reset */
    char     version[20];    /* "SX1261 V2D 2D02" style string from 0x0320 */
    char     detail[64];
} native_probe_t;

typedef struct {
    bool     running;
    bool     radio_ok;
    bool     tx_enabled;
    uint32_t rx_packets;
    uint32_t rx_errors;
    uint32_t tx_blocked;
    uint32_t tx_sent;
    int16_t  last_rssi;
    int8_t   last_snr_x4;
    int16_t  noise_floor;
    char     info[64];
} native_stats_t;

typedef void (*native_frame_cb_t)(const uint8_t* data, int len);

/* Defaults = MeshCore EU/UK (Narrow) 869.618 / BW62.5 / SF8 / CR8, Wio-SX1262 hardware settings. */
void native_cfg_defaults(native_radio_cfg_t* c);
bool native_cfg_load(native_radio_cfg_t* c);      /* false (and defaults) when never saved */
bool native_cfg_save(const native_radio_cfg_t* c);
/* Clamp/validate; returns NULL when OK, else a short reason for the first bad field. */
const char* native_cfg_validate(native_radio_cfg_t* c);

/* Raw SX126x detect on the Wio pins: reset (G48), wait BUSY (G4), read status/errors/registers.
 * Never transmits. Safe to call while the node is not running. */
bool native_radio_probe(native_probe_t* out);
const native_probe_t* native_last_probe(void);

/* Start the in-process MeshCore node (radio RX only until TX is enabled). cb gets companion
 * response/push frames (same payload as BLE NUS / serial without the '>' header). */
bool native_node_start(native_frame_cb_t cb);
bool native_node_running(void);
/* App -> node companion command frame. Returns 0 when queued. */
int  native_node_write_frame(const uint8_t* data, int len);

void native_node_set_tx_enabled(bool on);  /* user action only */
bool native_node_tx_enabled(void);
/* Has the "antenna is on - enable TX" prompt already been shown once? */
bool native_node_tx_asked(void);
void native_node_set_tx_asked(void);
void native_node_get_stats(native_stats_t* s);

/* Short MeshCore version string used for the build, e.g. "v1.18.0 (15 Oct 2026)". */
const char* native_node_version(void);

#ifdef __cplusplus
}
#endif
