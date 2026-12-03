// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once

/* M5Stack Module GPS v2.1 on the Tab5 M5-Bus Port C pins.
 * GNSS_TX -> M5-Bus pin 15 = G7 (our RX), GNSS_RX -> pin 16 = G6 (our TX).
 * Tab5 only (UI_HAS_MBUS). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void m5_gps_start(void);

typedef struct {
    bool    present;     /* valid NMEA seen */
    bool    fix;
    int     baud;
    int     sats;
    int     dim;         /* 0 unknown, 2 = 2D, 3 = 3D */
    int     quality;     /* GGA quality */
    float   hdop;
    int32_t lat_e6, lon_e6, alt_cm;
    char    talkers[16]; /* e.g. "GN,GP" */
} m5_gps_info_t;

bool m5_gps_get(m5_gps_info_t* out);
/* "M5 v2.1 115200, 9 sats, fix 3D" or "not detected" */
void m5_gps_status_line(char* buf, size_t n);

/* Preferred source (NVS, default Auto). Active is Auto resolved to Local or Companion. */
enum { M5_GPS_SRC_AUTO = 0, M5_GPS_SRC_LOCAL = 1, M5_GPS_SRC_COMPANION = 2 };
int  m5_gps_source(void);
void m5_gps_set_source(int src);
int  m5_gps_active_source(void); /* LOCAL or COMPANION */
const char* m5_gps_source_name(int src);

#ifdef __cplusplus
}
#endif
