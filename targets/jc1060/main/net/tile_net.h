// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once
/*
 * Map tiles over Wi-Fi onto the SD card. One folder per map source:
 *   OpenStreetMap (default): /sdcard/tiles/{z}/{x}/{y}.png|.jpg   (the original folder, unchanged)
 *   other sources:           /sdcard/tiles/<source id>/{z}/{x}/{y}.png|.jpg   e.g. tiles/topo/12/2046/1362.png
 *   custom URL:              /sdcard/tiles/custom_<8 hex of the URL>/...
 * Tiles already on the card are used first (also offline); downloads fill gaps.
 *  - on demand: the map's decoder asks for a tile it does not have (setting, default on),
 *    only for tiles in view, never ahead of the view;
 *  - cache: a tile is kept >= 7 days (longer if Cache-Control max-age / Expires say so, max 30);
 *    after that it is re-fetched when looked at, and the old copy stays if that fails;
 *  - "Update maps": the visible area + margin for a zoom range, missing tiles only. NOT available for
 *    OpenStreetMap's public tile servers (tile usage policy) or other volunteer servers; only for a
 *    custom tile server URL. Started by the user only - there is no schedule.
 * One request at a time, at most 2 per second, identifying User-Agent, zoom <= 16
 * for area downloads. A 403/429, or an HTTP 200 "access blocked" image, stops
 * downloads for 10 minutes. A save is kept only after it is synced and the
 * file on the card is the size that was written.
 */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TILE_NET_DEFAULT_URL "https://tile.openstreetmap.org/{z}/{x}/{y}.png"
#define TILE_NET_ZMAX_AREA 16
#define TILE_NET_MAX_JOB 6000

typedef struct {
    int    zmin, zmax;
    double north, west, south, east;
    bool   refresh_old;
    /* optional overview: zooms <= ov_zmax (0 = none) cover this wider box too (the union with the view box),
     * so zooming out away from the view still has a map (e.g. z5-8 for ~450 km around) */
    int    ov_zmax;
    double ov_north, ov_west, ov_south, ov_east;
} tile_job_t;

typedef struct {
    bool     running;
    bool     waiting_wifi;
    bool     finished;
    bool     cancelled;
    uint32_t total, checked, fetched, present, failed;
    uint32_t bytes;
    uint32_t ondemand_fetched;
    char     err[72];
} tile_prog_t;

void tile_net_init(void);
/* On-demand request from the decoder worker (any task). */
void tile_net_want(int z, int32_t x, int32_t y);
/* Decoder read this tile from the card: re-fetch it (view only, 1 at a time) once it is older than its keep time. */
void tile_net_check_stale(int z, int32_t x, int32_t y);
/* Tiles written since the last call (LVGL thread). */
bool tile_net_next_arrival(int* z, int32_t* x, int32_t* y);
/* Bumps when Wi-Fi comes up or arrivals overflowed: retry every missing tile. */
uint32_t tile_net_retry_gen(void);

uint32_t tile_net_count(const tile_job_t* j);
bool tile_net_start(const tile_job_t* j);
void tile_net_cancel(void);
void tile_net_progress(tile_prog_t* out);
uint32_t tile_net_gen(void);

bool tile_net_ondemand(void);
void tile_net_set_ondemand(bool on);
void tile_net_get_url(char* out, int cap);   /* the template in use (from the current source) */
bool tile_net_set_url(const char* url);       /* custom template, and switches to "Custom URL"; "" = back to OpenStreetMap */
const char* tile_net_host(char* out, int cap);

/* Map sources (one shared choice, NVS "tiles"/"pid"; Map, Find My and the idle map all follow it). */
typedef struct {
    const char* id;      /* folder under /sdcard/tiles ("" = the original OSM folder) and NVS value */
    const char* name;    /* shown in menus */
    const char* url;     /* template; nullptr for the custom source */
    const char* attrib;  /* attribution line shown on the maps */
    uint8_t     zmax;    /* highest zoom the server has; deeper views use scaled tiles */
    uint16_t    gap_ms;  /* minimum time between two requests to it */
    bool        area_ok; /* its policy allows "Update maps" area downloads */
    const char* note;    /* format / terms, for the menu */
} tile_prov_t;
#define TILE_PROV_CUSTOM (tile_net_prov_count() - 1)
int  tile_net_prov_count(void);
const tile_prov_t* tile_net_prov_info(int i);
int  tile_net_prov(void);
bool tile_net_set_prov(int i);                 /* false: custom chosen with no URL saved yet */
uint32_t tile_net_prov_gen(void);              /* bumps on every source / custom URL change */
void tile_net_root(char* out, int cap);        /* tile folder of the current source */
void tile_net_attrib(char* out, int cap);      /* attribution of the current source */
bool tile_net_area_ok(void);
bool tile_net_prov_is_osm(void);            /* OpenStreetMap, or a custom URL on the public OSM tile servers */
bool tile_net_ondemand_forced(void);         /* setting off, but this source only loads while panning */
void tile_net_get_custom_url(char* out, int cap);

/* 256x256 PNG -> RGB565 (LVGL byte order), out must hold 256*256*2. Any task. */
bool tile_net_png_to_565(const uint8_t* in, uint32_t n, uint8_t* out);
/* OSM answers a blocked download with HTTP 200 and this fixed PNG. Not a map. */
bool tile_net_is_osm_block(const uint8_t* d, uint32_t n);
/* Boot self-test of the PNG path on an embedded tile (logs the result). */
void tile_net_png_selftest(void);

/* No SD card: downloaded tiles (viewed tiles only, same rate limit) are kept in a PSRAM cache for this session
 * instead of on the card, so the maps still fill in over Wi-Fi. Copies the encoded tile into dst (cap bytes);
 * returns its size, 0 if it is not cached. *png: PNG (else JPEG). Any task. */
uint32_t tile_net_mem_copy(int z, int32_t x, int32_t y, uint8_t* dst, uint32_t cap, bool* png);
/* 1 once Wi-Fi is connected or a tile is held in the PSRAM cache: the maps can show online tiles without an SD card. */
bool tile_net_online_ready(void);

#ifdef __cplusplus
}
#endif
