// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/* GPX 1.1 track writer (plain stdio, no ESP-IDF: also builds on a PC for the unit test). */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    int32_t  lat_e6, lon_e6;
    int32_t  ele_cm;   /* used when has_ele */
    bool     has_ele;
    uint32_t ts;       /* unix time (UTC), 0 = unknown: no <time> */
} gpx_pt_t;

typedef struct {
    const char*     name;
    uint32_t        color;  /* 0xRRGGBB, written as a gpx_style line colour */
    const gpx_pt_t* pts;
    int             n;
} gpx_trk_t;

#ifdef __cplusplus
extern "C" {
#endif
/* Writes a whole GPX document. Tracks with no points are left out. Returns 0, or -1 on a write error. */
int  gpx_write(FILE* f, const char* title, uint32_t now, const gpx_trk_t* trk, int n_trk);
/* File name part from user text: letters, digits, '-', '_', '.' kept; spaces and others become '-';
 * no leading dots/dashes, at most n-1 (and 48) chars. Returns the length (0 = nothing usable). */
int  gpx_sanitize(const char* in, char* out, size_t n);
#ifdef __cplusplus
}
#endif
