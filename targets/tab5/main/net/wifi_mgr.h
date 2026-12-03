// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once
/*
 * Wi-Fi (station) through the ESP32-C6 coprocessor (esp_hosted + esp_wifi_remote).
 * Every driver call runs on one "wifi" task, so a slow or unanswered RPC never
 * blocks the UI. Nothing starts until the user scans/connects, or a saved
 * network has "reconnect at boot" on. The password is stored in NVS (namespace
 * "wifi") and is never logged.
 */
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { WS_OFF = 0, WS_STARTING, WS_IDLE, WS_SCANNING, WS_CONNECTING, WS_CONNECTED, WS_ERROR };

typedef struct {
    char    ssid[33];
    int8_t  rssi;
    uint8_t secure; /* 0 open, 1 password */
} wifi_ap_t;

typedef struct {
    int     state;
    char    ssid[33];       /* network being used / last tried */
    char    saved_ssid[33]; /* "" = nothing saved */
    char    ip[16];
    int     rssi;
    bool    autoconn;       /* reconnect to the saved network at boot */
    bool    time_synced;
    char    err[64];
} wifi_status_t;

/* Call once after BLE has started. Waits a few seconds, then reconnects to
 * the saved network if "reconnect at boot" is on. */
void wifi_mgr_boot(void);
void wifi_mgr_scan(void);
/* -1 while a scan runs or none was asked for, else the number copied. */
int  wifi_mgr_scan_results(wifi_ap_t* out, int max);
bool wifi_mgr_scan_busy(void);
/* pass may be "" for an open network. save: keep ssid+password in NVS. */
void wifi_mgr_connect(const char* ssid, const char* pass, bool save);
void wifi_mgr_connect_saved(void);
void wifi_mgr_disconnect(void);
void wifi_mgr_forget(void);
void wifi_mgr_set_auto(bool on);
void wifi_mgr_status(wifi_status_t* out);
bool wifi_mgr_up(void);
/* Bumps on every state / RSSI / scan change (for UI redraws). */
uint32_t wifi_mgr_gen(void);
/* Called on the wifi task after SNTP set the clock (Tab5: write the RTC). */
void wifi_mgr_set_time_cb(void (*cb)(time_t now));
/* Debug: start the driver and scan once, log only the count and best RSSI. */
void wifi_mgr_probe(void);

#ifdef __cplusplus
}
#endif
