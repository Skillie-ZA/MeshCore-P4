// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Offline map tab. SD card on SDMMC slot 0 (CLK43 CMD44 D0-3 39-42, power
 * from on-chip LDO 4); slot 1 belongs to the C6 (esp-hosted). Tiles are
 * decoded by the P4's hardware JPEG engine on a worker task; the LVGL thread
 * owns the tile cache and the image grid. A decoded RGB565 copy is kept beside
 * the JPEG so the next visit of the same view skips the decoder.
 */
#include "map_view.h"
#include "route_cache.h"
#include "ui_shell.h"
#include "contact_pos.h"
#include "route_resolve.h"
#include "pkt_tracer.h"
#include <limits.h>
#include "lcd_tools.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "driver/jpeg_decode.h"
#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdmmc_cmd.h"

#include "mc_proto.h"
#include "theme.h"
#include "tile_net.h"

static const char* TAG = "map";

#define TILE      256
#define TILE_BYTES (TILE * TILE * 2)
#define ZMIN      5
#define ZMAX      17 /* deeper zooms fall back to scaled-up lower tiles */
#define ZMAX_BIG  18 /* large labels: z18 view shows the z17 tiles at 2x */
#define CACHE_N   96 /* current tour view plus the next one, 48 tiles each */
#define DEFER_N   160 /* room to drop a full cache of approx tiles without keeping the stale one */
/* 6x6 covers 1280 px (5 tiles + 1 scrolled in) on either axis, so landscape and portrait both fill; tiles off the view stay hidden */
#define GRID_C    6
#define GRID_R    6
#define MAX_MARK  MC_MAX_CONTACTS
#include "sdkconfig.h"
/* Default view centre when there is no fix: CONFIG_MCP4_DEFAULT_LAT_E6 / LON_E6 (menuconfig). */
#define HOME_LAT  (CONFIG_MCP4_DEFAULT_LAT_E6 / 1e6)
#define HOME_LON  (CONFIG_MCP4_DEFAULT_LON_E6 / 1e6)

typedef struct { int8_t z; int8_t big; int32_t x, y; uint8_t pv; } tkey_t; /* big: tile made from z-1 at 2x, bold; pv: map source generation */
typedef struct { tkey_t k; uint8_t* buf; uint32_t used; bool valid; bool missing; bool approx; } centry_t;
typedef struct { tkey_t k; uint8_t* buf; bool missing; bool approx; uint32_t ms; } result_t;

static volatile bool s_sd_ok;
static volatile uint8_t s_pv = 1; /* low byte of tile_net_prov_gen(): cache entries of another source never match */
static volatile bool s_sd_mounted;
static volatile bool s_sd_tried;
static volatile bool s_sd_retry;
/* Tiles can be drawn: from the SD card, or (no card) downloaded over Wi-Fi into the PSRAM tile cache. */
static bool tiles_drawable(void) { return s_sd_ok || tile_net_online_ready(); }
static lv_obj_t* s_nomap;
static volatile int  s_cur_z = 12;
static volatile int  s_pref_z = -1; /* second zoom the worker may decode; -1 off */
/* Large labels: every tile on screen is the matching quarter of the next
 * zoom out, scaled 2x and emboldened, so street names baked into the
 * raster tiles show twice the size and heavier. Same map scale per zoom. */
static volatile bool s_big = true;
static QueueHandle_t s_req_q;
static QueueHandle_t s_res_q;

static lv_obj_t* s_box;
static lv_obj_t* s_tiles;
static lv_obj_t* s_img[GRID_C * GRID_R];
static lv_image_dsc_t s_dsc[GRID_C * GRID_R];
static lv_obj_t* s_msg;
static lv_obj_t* s_marks[MAX_MARK + 1];
static int       s_mark_idx[MAX_MARK + 1];
static int       s_n_marks;
static lv_obj_t* s_pop;
static lv_obj_t* s_pop_title;
static lv_obj_t* s_pop_meta;
static lv_obj_t* s_pop_btn;
static lv_obj_t* s_zoom_lbl;
static int       s_pop_contact = -1;
static void (*s_open_chat)(int);
static void (*s_more_cb)(int);
static lv_obj_t* s_pop_more;
/* Pick-a-spot mode (set my position from the map) */
static lv_obj_t* s_pick_bar;
static lv_obj_t* s_cross;
static void (*s_pick_cb)(bool ok, double lat, double lon);

static centry_t s_cache[CACHE_N];
static tkey_t   s_pending[32];
static int      s_n_pending;
static uint32_t s_stamp;
static int      s_z = 12;
static double   s_cx, s_cy; /* world px at s_z, centre of view */
static int      s_w = M_SCREEN_W, s_h = M_SCREEN_H;
static bool     s_visible;
static bool     s_centered;
static app_snapshot_t* s_snap; /* PSRAM copy for markers */
static uint32_t s_snap_gen = 0xffffffffu;
static uint32_t s_decoded, s_decode_ms;

/* Message route overlay state: must be declared before place_markers(). */
static resolved_route_t s_route;
static bool             s_route_on;
static bool             s_route_fit;
static void           (*s_route_list_cb)(void);
static lv_obj_t        *s_route_bar;

/* Packet tracer overlay: declared early for place_markers() / layout() / drag_cb(). */
static bool             s_tracer_on;
static bool             s_tracer_graph;
static bool             s_tracer_fit;
static int              s_tracer_sel = -1;
static uint8_t          s_tracer_hop_lim; /* 0 = all, 1..6 = max hops from you (Map, Flow, banner) */
static bool             s_hide_uncertain; /* RAM-only: hide interpolated unknown hops (default: shown) */
static bool             s_follow_me;
static bool             s_follow_lead;
static bool             s_nav_has;
static uint8_t          s_nav_key[32];
static lv_obj_t        *s_lead_btn;
static lv_obj_t        *s_me_btn; /* locate / follow-me, declared early for follow_style() */

/* Screensaver: declared early so place_markers() / draw callbacks can hide other overlays. */
static bool             s_saver_on;
static bool             s_touch_lock;
static int              s_saver_ci = -2; /* -2 hide all pins, -1 me only, >=0 me + that contact */
static bool             s_sv_route_on, s_sv_route_fit, s_sv_centered;
static resolved_route_t s_sv_route;
static void           (*s_sv_list_cb)(void);
static double           s_sv_cx, s_sv_cy;
static int              s_sv_z;
static int              s_saver_z_fit;   /* last whole-route fit zoom, before user offset */
static int              s_saver_z_off;   /* user zoom offset for the current message only */
static bool             s_saver_orig_on; /* user tapped centre-on-originator */
static bool             s_saver_has_orig;
static bool             s_saver_orig_fallback; /* first positioned hop, because the sender has no pos */
static int              s_saver_sender_ci = -1;
static double           s_saver_olat, s_saver_olon;


/* ---------- projection ---------- */
static double lon2x(double lon, int z) { return (lon + 180.0) / 360.0 * TILE * (double)(1 << z); }
static double lat2y(double lat, int z)
{
    double r = lat * M_PI / 180.0;
    return (1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0 * TILE * (double)(1 << z);
}

/* ---------- SD + decoder worker ---------- */
static bool mount_sd(void)
{
    static bool mounted;
    if (mounted) { /* card is mounted but had no /tiles: just look again */
        struct stat st;
        return stat("/sdcard/tiles", &st) == 0;
    }
    sd_pwr_ctrl_ldo_config_t ldo = { .ldo_chan_id = 4 };
    static sd_pwr_ctrl_handle_t pwr = nullptr; /* acquired once, reused on retries */
    if (!pwr && sd_pwr_ctrl_new_on_chip_ldo(&ldo, &pwr) != ESP_OK) ESP_LOGW(TAG, "LDO4 for SD not acquired");
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    host.pwr_ctrl_handle = pwr;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = GPIO_NUM_43;
    slot.cmd = GPIO_NUM_44;
    slot.d0 = GPIO_NUM_39;
    slot.d1 = GPIO_NUM_40;
    slot.d2 = GPIO_NUM_41;
    slot.d3 = GPIO_NUM_42;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    esp_vfs_fat_sdmmc_mount_config_t mc = {};
    mc.format_if_mount_failed = false;
    mc.max_files = 8; /* decoder + tile downloads */
    mc.allocation_unit_size = 0;
    sdmmc_card_t* card = nullptr;
    ESP_LOGI(TAG, "sdcard mounting (SDMMC slot 0, 4-bit, GPIO 43/44/39-42)");
    esp_err_t e = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &mc, &card);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "sdcard mount failed at high speed: %s, retry 20MHz", esp_err_to_name(e));
        host.max_freq_khz = SDMMC_FREQ_DEFAULT;
        e = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &mc, &card);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "sdcard mount failed: %s", esp_err_to_name(e));
        return false;
    }
    s_sd_mounted = true;
    mounted = true;
    ESP_LOGI(TAG, "sdcard mounted: %s, %llu MB", card->cid.name,
             (unsigned long long)card->csd.capacity * card->csd.sector_size / (1024 * 1024));
    struct stat st;
    if (stat("/sdcard/tiles", &st) != 0) {
        ESP_LOGW(TAG, "sdcard mounted but has no /tiles folder");
        return false;
    }
    return true;
}

/* {root}/decoded/{big}/{z}/{x}/{y}.565 is the pixels last shown for that cell.
 * Scaled ancestor tiles are not stored. A newer exact jpg or png replaces it. */
static bool decoded_path(char* out, size_t n, const char* root, int big, int z, long x, long y)
{
    int k = snprintf(out, n, "%s/decoded/%d/%d/%ld/%ld.565", root, big, z, x, y);
    return k > 0 && (size_t)k < n;
}

static bool source_newer(const char* root, int z, long x, long y, time_t cached_m)
{
    char p[160];
    struct stat st;
    const char* exts[] = { "jpg", "png" };
    for (int i = 0; i < 2; ++i) {
        int k = snprintf(p, sizeof(p), "%s/%d/%ld/%ld.%s", root, z, x, y, exts[i]);
        if (k <= 0 || (size_t)k >= sizeof(p)) continue;
        if (stat(p, &st) == 0 && st.st_mtime > cached_m) return true;
    }
    return false;
}

static bool decoded_load(const char* root, int big, int z, long x, long y, uint8_t* dst)
{
    char p[160];
    if (!decoded_path(p, sizeof(p), root, big, z, x, y)) return false;
    struct stat st;
    if (stat(p, &st) != 0 || st.st_size != (off_t)TILE_BYTES) return false;
    int sh = big ? 1 : 0;
    if (source_newer(root, z - sh, x >> sh, y >> sh, st.st_mtime)) return false;
    FILE* f = fopen(p, "rb");
    if (!f) return false;
    size_t n = fread(dst, 1, TILE_BYTES, f);
    int extra = fgetc(f);
    fclose(f);
    if (n != TILE_BYTES || extra != EOF) return false;
    static bool logged;
    if (!logged) { logged = true; ESP_LOGI(TAG, "decoded tile cache hit"); }
    return true;
}

static void decoded_store(const char* root, int big, int z, long x, long y, const uint8_t* src)
{
    char p[160];
    int k = snprintf(p, sizeof(p), "%s/decoded", root);
    if (k <= 0 || (size_t)k >= sizeof(p)) return;
    mkdir(p, 0775);
    k = snprintf(p, sizeof(p), "%s/decoded/%d", root, big);
    if (k <= 0 || (size_t)k >= sizeof(p)) return;
    mkdir(p, 0775);
    k = snprintf(p, sizeof(p), "%s/decoded/%d/%d", root, big, z);
    if (k <= 0 || (size_t)k >= sizeof(p)) return;
    mkdir(p, 0775);
    k = snprintf(p, sizeof(p), "%s/decoded/%d/%d/%ld", root, big, z, x);
    if (k <= 0 || (size_t)k >= sizeof(p)) return;
    mkdir(p, 0775);
    if (!decoded_path(p, sizeof(p), root, big, z, x, y)) return;
    FILE* f = fopen(p, "wb");
    if (!f) return;
    size_t n = fwrite(src, 1, TILE_BYTES, f);
    if (fclose(f) != 0 || n != TILE_BYTES) unlink(p);
}

static void worker(void*)
{
    ESP_LOGI(TAG, "map tile worker started, mounting sdcard in 4 s");
    vTaskDelay(pdMS_TO_TICKS(4000)); /* let esp-hosted bring up the SDMMC host first */
    s_sd_ok = mount_sd();
    ESP_LOGI(TAG, "sdcard %s (tiles %s)", s_sd_mounted ? "mounted" : "not mounted",
             s_sd_ok ? "ready" : "missing or failed");
    s_sd_tried = true;
    /* No card: carry on anyway. Tiles downloaded over Wi-Fi are kept in the PSRAM cache (tile_net) and decoded
     * from there; the card is retried each time the Map tab opens (s_sd_retry). */

    jpeg_decoder_handle_t dec = nullptr;
    jpeg_decode_engine_cfg_t ec = {};
    ec.intr_priority = 0;
    ec.timeout_ms = 500;
    if (jpeg_new_decoder_engine(&ec, &dec) != ESP_OK) {
        ESP_LOGE(TAG, "jpeg engine failed");
        s_sd_ok = false;
        vTaskDelete(nullptr);
        return;
    }
    jpeg_decode_memory_alloc_cfg_t in_cfg = { .buffer_direction = JPEG_DEC_ALLOC_INPUT_BUFFER };
    jpeg_decode_memory_alloc_cfg_t out_cfg = { .buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER };
    size_t in_cap = 0, out_cap = 0;
    uint8_t* in = (uint8_t*)jpeg_alloc_decoder_mem(160 * 1024, &in_cfg, &in_cap);
    uint8_t* out = (uint8_t*)jpeg_alloc_decoder_mem(TILE_BYTES, &out_cfg, &out_cap);
    jpeg_decode_cfg_t dc = {};
    dc.output_format = JPEG_DECODE_OUT_FORMAT_RGB565;
    dc.rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR;
    dc.conv_std = JPEG_YUV_RGB_CONV_STD_BT601;
    char path[96], root[48];
    /* No start-up warming of tiles around home: tiles are only ever fetched for what is in view (OSM tile policy). */
    for (;;) {
        tkey_t k;
        if (!s_sd_ok && s_sd_retry) {
            s_sd_retry = false;
            ESP_LOGI(TAG, "retrying map card");
            s_sd_ok = mount_sd();
        }
        if (xQueueReceive(s_req_q, &k, s_sd_ok ? portMAX_DELAY : pdMS_TO_TICKS(500)) != pdTRUE) continue;
        result_t r = {};
        r.k = k;
        bool zoom_ok = k.z == s_cur_z || (s_pref_z >= 0 && k.z == s_pref_z);
        if (!zoom_ok || k.big != (int8_t)s_big || k.pv != s_pv) { r.missing = false; r.buf = nullptr; r.ms = 0xffffffffu; xQueueSend(s_res_q, &r, portMAX_DELAY); continue; }
        int64_t t0 = esp_timer_get_time();
        tile_net_root(root, sizeof(root)); /* folder of the current map source */
        { int nb0 = k.big ? 1 : 0; tile_net_check_stale(k.z - nb0, k.x >> nb0, k.y >> nb0); } /* past its keep time: re-fetch (view only) */
        if (out && out_cap >= TILE_BYTES && decoded_load(root, k.big, k.z, (long)k.x, (long)k.y, out)) {
            uint8_t* buf = (uint8_t*)heap_caps_malloc(TILE_BYTES, MALLOC_CAP_SPIRAM);
            if (buf) {
                memcpy(buf, out, TILE_BYTES);
                r.buf = buf;
                r.approx = false;
                r.missing = false;
                r.ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
                xQueueSend(s_res_q, &r, portMAX_DELAY);
                continue;
            }
        }
        int d;
        bool ok = false;
        for (d = k.big ? 1 : 0; d <= 5 && k.z - d >= ZMIN; ++d) {
            static const char* exts[] = { "jpg", "png" };
            bool decoded = false;
            for (int ei = 0; ei < 2 && !decoded; ++ei) {
                snprintf(path, sizeof(path), "%s/%d/%ld/%ld.%s", root, k.z - d, (long)(k.x >> d), (long)(k.y >> d), exts[ei]);
                FILE* f = fopen(path, "rb");
                if (!f) continue;
                if (fseek(f, 0, SEEK_END) != 0) { fclose(f); continue; }
                long sz = ftell(f);
                if (sz < 8 || sz > (long)in_cap || fseek(f, 0, SEEK_SET) != 0) { fclose(f); continue; }
                size_t n = fread(in, 1, (size_t)sz, f);
                fclose(f);
                if (n != (size_t)sz) continue;
                if (ei == 1) {
                    if (tile_net_is_osm_block(in, (uint32_t)n)) {
                        ESP_LOGW(TAG, "removing blocked tile %s", path);
                        unlink(path);
                        continue;
                    }
                    if (!tile_net_png_to_565(in, (uint32_t)n, out)) { ESP_LOGW(TAG, "bad tile %s (%u bytes)", path, (unsigned)n); continue; }
                    decoded = true;
                    break;
                }
                if (in[0] != 0xFF || in[1] != 0xD8) {
                    ESP_LOGW(TAG, "bad tile %s (%u bytes)", path, (unsigned)n);
                    continue;
                }
                uint32_t outsz = 0;
                SemaphoreHandle_t lk = lcd_dma2d_lock();
                bool got = !lk;
                if (lk) {
                    /* Try-lock: a flush in flight keeps the last good frame
                     * on screen. portMAX_DELAY here used to stall vsync. */
                    for (int t = 0; t < 10 && !got; ++t)
                        got = xSemaphoreTake(lk, pdMS_TO_TICKS(20)) == pdTRUE;
                    if (!got) {
                        r.missing = false;
                        r.buf = nullptr;
                        r.ms = 0xffffffffu; /* skipped: layout will ask again */
                        xQueueSend(s_res_q, &r, 0);
                        goto next_tile;
                    }
                }
                esp_err_t je = jpeg_decoder_process(dec, &dc, in, (uint32_t)n, out, out_cap, &outsz);
                if (lk) xSemaphoreGive(lk);
                if (je != ESP_OK || outsz < TILE_BYTES) {
                    ESP_LOGW(TAG, "decode %s failed: %s", path, je == ESP_OK ? "short" : esp_err_to_name(je));
                    continue;
                }
                decoded = true;
            }
            if (!decoded && out && out_cap >= TILE_BYTES) {
                /* No SD card (or not on it): the tile downloaded over Wi-Fi may be in the PSRAM cache. */
                bool mpng = false;
                uint32_t mn = tile_net_mem_copy(k.z - d, k.x >> d, k.y >> d, in, (uint32_t)in_cap, &mpng);
                if (mn >= 8 && mpng) {
                    if (!tile_net_is_osm_block(in, mn) && tile_net_png_to_565(in, mn, out)) decoded = true;
                } else if (mn >= 8 && in[0] == 0xFF && in[1] == 0xD8) {
                    uint32_t outsz = 0;
                    SemaphoreHandle_t lk = lcd_dma2d_lock();
                    bool got = !lk;
                    if (lk) {
                        for (int t = 0; t < 10 && !got; ++t)
                            got = xSemaphoreTake(lk, pdMS_TO_TICKS(20)) == pdTRUE;
                    }
                    if (lk && !got) {
                        r.missing = false;
                        r.buf = nullptr;
                        r.ms = 0xffffffffu; /* skipped: layout will ask again */
                        xQueueSend(s_res_q, &r, 0);
                        goto next_tile;
                    }
                    esp_err_t je = jpeg_decoder_process(dec, &dc, in, mn, out, out_cap, &outsz);
                    if (lk) xSemaphoreGive(lk);
                    if (je == ESP_OK && outsz >= TILE_BYTES) decoded = true;
                }
            }
            if (decoded) { ok = true; break; }
        }
        { /* not on the card or in PSRAM at its own zoom: ask Wi-Fi for it (no-op when off) */
            int nb = (k.big ? 1 : 0);
            if (!ok || d > nb) tile_net_want(k.z - nb, k.x >> nb, k.y >> nb);
            r.approx = ok && d > nb;
        }
        if (ok) {
            uint8_t* buf = (uint8_t*)heap_caps_malloc(TILE_BYTES, MALLOC_CAP_SPIRAM);
            if (buf) {
                static bool first = true;
                if (first) { first = false; uint32_t sr=0,sb=0; for (int q=0;q<TILE*TILE;++q){uint16_t v=((uint16_t*)out)[q]; sr+=v>>11; sb+=v&31;} ESP_LOGI(TAG, "tile avg hi5=%lu lo5=%lu (land: hi>lo means RGB order ok)", (unsigned long)(sr/(TILE*TILE)), (unsigned long)(sb/(TILE*TILE))); uint16_t px = ((uint16_t*)out)[128 * TILE + 128]; ESP_LOGI(TAG, "first tile %s px565=0x%04x r=%d g=%d b=%d", path, px, px >> 11, (px >> 5) & 63, px & 31); }
                if (d == 0) memcpy(buf, out, TILE_BYTES);
                else {
                    /* Crop the matching part of the ancestor and scale it up. */
                    int part = TILE >> d;
                    int ox = (int)(k.x & ((1 << d) - 1)) * part;
                    int oy = (int)(k.y & ((1 << d) - 1)) * part;
                    uint16_t* src = (uint16_t*)out;
                    uint16_t* dst = (uint16_t*)buf;
                    if (k.big) {
                        /* Each output pixel takes the darker (per channel) of its source
                         * pixel and the next one right/down, so dark text strokes grow
                         * by one pixel: bold labels on the 2x tile. */
                        for (int y = 0; y < TILE; ++y) {
                            int sy0 = oy + (y >> d), sy1 = oy + (((y + 1) >> d) < part ? ((y + 1) >> d) : part - 1);
                            const uint16_t* r0 = src + sy0 * TILE + ox;
                            const uint16_t* r1 = src + sy1 * TILE + ox;
                            for (int x = 0; x < TILE; ++x) {
                                int a = x >> d, b = ((x + 1) >> d) < part ? ((x + 1) >> d) : part - 1;
                                uint16_t p[4] = { r0[a], r0[b], r1[a], r1[b] };
                                uint16_t rr = 31, gg = 63, bb = 31;
                                for (int q = 0; q < 4; ++q) {
                                    uint16_t v = p[q];
                                    if ((v >> 11) < rr) rr = v >> 11;
                                    if (((v >> 5) & 63) < gg) gg = (v >> 5) & 63;
                                    if ((v & 31) < bb) bb = v & 31;
                                }
                                dst[y * TILE + x] = (uint16_t)((rr << 11) | (gg << 5) | bb);
                            }
                        }
                    } else {
                        for (int y = 0; y < TILE; ++y) {
                            const uint16_t* row = src + (oy + (y >> d)) * TILE + ox;
                            for (int x = 0; x < TILE; ++x) dst[y * TILE + x] = row[x >> d];
                        }
                    }
                }
                r.buf = buf;
            }
        } else r.missing = true;
        if (r.buf && !r.approx) decoded_store(root, k.big, k.z, (long)k.x, (long)k.y, r.buf);
        r.ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
        xQueueSend(s_res_q, &r, portMAX_DELAY);
    next_tile:
        ;
    }
}

/* ---------- cache (LVGL thread only) ---------- */
static bool keq(const tkey_t* a, const tkey_t* b) { return a->z == b->z && a->big == b->big && a->x == b->x && a->y == b->y && a->pv == b->pv; }

static bool drop_entry(centry_t* e);

static bool tile_sharp(const centry_t* e)
{
    return e->buf && !e->missing && !e->approx;
}

static centry_t* cache_find(const tkey_t* k)
{
    centry_t* soft = nullptr;
    for (int i = 0; i < CACHE_N; ++i) {
        if (!s_cache[i].valid || !keq(&s_cache[i].k, k)) continue;
        if (tile_sharp(&s_cache[i])) return &s_cache[i];
        if (!soft) soft = &s_cache[i];
    }
    return soft;
}

static bool pending(const tkey_t* k)
{
    for (int i = 0; i < s_n_pending; ++i)
        if (keq(&s_pending[i], k)) return true;
    return false;
}

static void unpend(const tkey_t* k)
{
    for (int i = 0; i < s_n_pending; ++i)
        if (keq(&s_pending[i], k)) { s_pending[i] = s_pending[--s_n_pending]; return; }
}

static void cache_put(const result_t* r)
{
    bool incoming_sharp = r->buf && !r->missing && !r->approx;
    int reuse = -1;
    for (int i = 0; i < CACHE_N; ++i) {
        if (!s_cache[i].valid || !keq(&s_cache[i].k, &r->k)) continue;
        if (tile_sharp(&s_cache[i]) && !incoming_sharp) {
            if (r->buf) heap_caps_free(r->buf);
            return; /* a later scaled ancestor must not cover the sharp tile */
        }
        if (reuse < 0) reuse = i;
        else drop_entry(&s_cache[i]);
    }
    int slot = reuse;
    if (slot >= 0) {
        if (!drop_entry(&s_cache[slot])) { if (r->buf) heap_caps_free(r->buf); return; }
    } else {
        uint32_t oldest = 0xffffffffu;
        for (int i = 0; i < CACHE_N; ++i) {
            if (!s_cache[i].valid) { slot = i; break; }
            if (s_cache[i].used + 1 < s_stamp && s_cache[i].used < oldest) { oldest = s_cache[i].used; slot = i; }
        }
    }
    if (slot < 0) { if (r->buf) heap_caps_free(r->buf); return; }
    if (s_cache[slot].valid && s_cache[slot].buf) heap_caps_free(s_cache[slot].buf);
    s_cache[slot].k = r->k;
    s_cache[slot].buf = r->buf;
    s_cache[slot].missing = r->missing || !r->buf;
    s_cache[slot].approx = r->approx && r->buf;
    s_cache[slot].valid = true;
    s_cache[slot].used = s_stamp;
}


/* ---------- tiles arriving over Wi-Fi (LVGL thread) ---------- */
/* Replaced tile buffers may still be referenced by an image until the next
 * layout pass, so they are freed a few seconds later. */
typedef struct { uint8_t* p; int64_t t; } defer_t;
static defer_t s_defer[DEFER_N];
static int     s_n_defer;
static bool drop_entry(centry_t* e)
{
    if (e->buf) {
        if (s_n_defer >= DEFER_N) return false;
        s_defer[s_n_defer].p = e->buf;
        s_defer[s_n_defer].t = esp_timer_get_time();
        s_n_defer++;
    }
    e->buf = nullptr;
    e->valid = false;
    return true;
}
static void (*s_tile_listener)(void);
static void layout(void);

/* ---------- attribution labels (Map, Find My, Activity, idle/live): follow the map source ---------- */
#define ATTR_N 6
static lv_obj_t* s_attr[ATTR_N];

/* Dark text on a light pill, independent of the theme, so the credit stays readable on any tile. */
static void attr_style(lv_obj_t* l)
{
    lv_obj_set_style_text_font(l, FONT_SMALL, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(0x1A1A1A), 0);
    lv_obj_set_style_bg_color(l, lv_color_hex(0xF4F1EA), 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_90, 0);
    lv_obj_set_style_radius(l, 6, 0);
    lv_obj_set_style_pad_hor(l, 8, 0);
    lv_obj_set_style_pad_ver(l, 3, 0);
    lv_obj_set_style_border_width(l, 0, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
    lv_obj_set_height(l, LV_SIZE_CONTENT);
    lv_obj_set_width(l, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(l, 420, 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_SCROLLABLE);
}

static void attr_set(lv_obj_t* l)
{
    char t[128];
    tile_net_attrib(t, sizeof(t));
    const char* cur = lv_label_get_text(l);
    if (cur && !strcmp(cur, t)) return; /* already showing this source: do not invalidate */
    lv_label_set_text(l, t);
}
static void attr_del_cb(lv_event_t* e)
{
    lv_obj_t* l = (lv_obj_t*)lv_event_get_target(e);
    for (int i = 0; i < ATTR_N; ++i) if (s_attr[i] == l) s_attr[i] = nullptr;
}
void map_attr_add(lv_obj_t* l)
{
    attr_style(l);
    attr_set(l);
    for (int i = 0; i < ATTR_N; ++i) if (!s_attr[i]) { s_attr[i] = l; lv_obj_add_event_cb(l, attr_del_cb, LV_EVENT_DELETE, nullptr); return; }
}
static void attr_refresh_all(void)
{
    for (int i = 0; i < ATTR_N; ++i) if (s_attr[i]) attr_set(s_attr[i]);
}
static void net_poll(void)
{
    bool changed = false;
    uint8_t pv = (uint8_t)tile_net_prov_gen();
    if (pv != s_pv) { /* map source changed (any view): forget the old source's tiles */
        s_pv = pv;
        for (int i = 0; i < CACHE_N; ++i)
            if (s_cache[i].valid && s_cache[i].k.pv != pv) drop_entry(&s_cache[i]);
        if (!s_sd_ok && s_sd_tried) s_sd_retry = true;
        attr_refresh_all();
        changed = true;
    }
    static uint32_t rg;
    uint32_t g = tile_net_retry_gen();
    if (g != rg) {
        rg = g;
        for (int i = 0; i < CACHE_N; ++i)
            if (s_cache[i].valid && (s_cache[i].missing || s_cache[i].approx) && drop_entry(&s_cache[i])) changed = true;
        /* (no fetch of tiles outside the view when Wi-Fi comes up: only what is on screen is requested) */
    }
    int z, cnt = 0;
    int32_t x, y;
    while (cnt < 16 && tile_net_next_arrival(&z, &x, &y)) {
        cnt++;
        for (int i = 0; i < CACHE_N; ++i) {
            centry_t* e = &s_cache[i];
            if (!e->valid || !(e->missing || e->approx)) continue;
            int dz = e->k.z - z;
            if (dz < e->k.big || dz > 5) continue;
            if ((e->k.x >> dz) == x && (e->k.y >> dz) == y && drop_entry(e)) changed = true;
        }
    }
    if (cnt && !s_sd_ok && s_sd_tried) s_sd_retry = true; /* first tiles on a card without /tiles */
    int64_t now = esp_timer_get_time();
    int k = 0;
    for (int i = 0; i < s_n_defer; ++i) {
        if (now - s_defer[i].t > 3000000) heap_caps_free(s_defer[i].p);
        else s_defer[k++] = s_defer[i];
    }
    s_n_defer = k;
    if (changed && tiles_drawable()) {
        if (s_visible) layout();
        if (s_tile_listener) s_tile_listener();
    }
}

/* ---------- layout ---------- */
static void clamp_center(void)
{
    double world = TILE * (double)(1 << s_z);
    if (s_cx < 0) s_cx = 0;
    if (s_cy < 0) s_cy = 0;
    if (s_cx > world) s_cx = world;
    if (s_cy > world) s_cy = world;
}

static void place_markers(void);

/* ---------- activity: heard marker grows to 2x for 2 s ---------- */
static bool s_act;
static lv_obj_t* s_act_btn;
static lv_obj_t* s_uncert_btn; /* hide-uncertain: no-entry + '?', left of locate when a route or tracer is up */
static lv_obj_t* s_zzz_btn; /* lazy discover: user-started neighbours crawl */
#define DOT 26

static void grow_done(lv_timer_t* t)
{
    lv_obj_t* dot = (lv_obj_t*)lv_timer_get_user_data(t);
    lv_obj_set_size(dot, DOT, DOT);
    lv_obj_align(dot, LV_ALIGN_TOP_MID, 0, DOT / 2);
    lv_obj_set_user_data(lv_obj_get_parent(dot), nullptr);
}

static void flash_mark(int mi)
{
    lv_obj_t* m = s_marks[mi];
    if (lv_obj_has_flag(m, LV_OBJ_FLAG_HIDDEN) || lv_obj_get_user_data(m)) return; /* hidden or already big */
    lv_obj_t* dot = lv_obj_get_child(m, -1); /* the dot is the marker's last child */
    if (!dot) return;
    lv_obj_set_size(dot, DOT * 2, DOT * 2); /* stays LV_RADIUS_CIRCLE: a true circle */
    lv_obj_align(dot, LV_ALIGN_TOP_MID, 0, 0); /* same centre (y = DOT) */
    lv_timer_t* t = lv_timer_create(grow_done, 2000, dot);
    lv_timer_set_repeat_count(t, 1);
    lv_obj_set_user_data(m, t);
}

static void mark_deleted_cb(lv_event_t* e)
{
    lv_obj_t* m = (lv_obj_t*)lv_event_get_target(e);
    lv_timer_t* t = (lv_timer_t*)lv_obj_get_user_data(m);
    if (t) lv_timer_delete(t);
}

static void activity_poll(void)
{
    if (s_saver_on) return;
    uint8_t pfx[6];
    char name[MC_NAME_LEN];
    static const uint8_t zero[6] = {};
    while (app_state_next_heard(pfx, name, sizeof(name))) {
        if (!s_visible || !s_snap) continue;
        for (int i = 0; i < s_n_marks; ++i) {
            int ci = s_mark_idx[i];
            if (ci < 0) continue;
            const contact_t* c = &s_snap->contacts[ci];
            bool hit = memcmp(pfx, zero, 6) ? memcmp(c->pubkey, pfx, 6) == 0 : (name[0] && strcmp(c->name, name) == 0);
            if (hit) { flash_mark(i); break; }
        }
    }
}

static void act_style(void)
{
    lv_obj_set_style_bg_color(s_act_btn, lv_color_hex(s_act ? C_BLUE : C_BG), 0);
    lv_obj_set_style_text_color(lv_obj_get_child(s_act_btn, 0), lv_color_hex(s_act ? 0xFFFFFF : C_INK), 0);
}

static void act_cb(lv_event_t*)
{
    s_act = !s_act;
    app_state_set_activity(s_act);
    act_style();
}

static void layout(void)
{
    if (s_tracer_on && s_tracer_graph) {
        for (int i = 0; i < GRID_C * GRID_R; ++i) lv_obj_add_flag(s_img[i], LV_OBJ_FLAG_HIDDEN);
        place_markers();
        if (s_tiles) lv_obj_invalidate(s_tiles);
        return;
    }
    if (!tiles_drawable()) { /* no tiles (no SD card, no Wi-Fi): plain background, markers still at their positions */
        for (int i = 0; i < GRID_C * GRID_R; ++i) lv_obj_add_flag(s_img[i], LV_OBJ_FLAG_HIDDEN);
        place_markers();
        return;
    }
    s_stamp++;
    s_cur_z = s_z;
    double left = s_cx - s_w / 2.0, top = s_cy - s_h / 2.0;
    int tx0 = (int)floor(left / TILE), ty0 = (int)floor(top / TILE);
    int n = 1 << s_z;
    for (int r = 0; r < GRID_R; ++r)
        for (int c = 0; c < GRID_C; ++c) {
            int i = r * GRID_C + c;
            tkey_t k = { (int8_t)s_z, (int8_t)s_big, tx0 + c, ty0 + r, s_pv };
            int px = (int)lround(k.x * (double)TILE - left), py = (int)lround(k.y * (double)TILE - top);
            lv_obj_t* img = s_img[i];
            bool in_view = px < s_w && py < s_h && px + TILE > 0 && py + TILE > 0;
            if (!in_view || k.x < 0 || k.y < 0 || k.x >= n || k.y >= n) { lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN); continue; }
            lv_obj_set_pos(img, px, py);
            centry_t* e = cache_find(&k);
            if (e) {
                e->used = s_stamp;
                if (!e->missing && e->buf) {
                    if (s_dsc[i].data != e->buf) {
                        /* lv_image_set_src always invalidates; only call it
                         * when the tile bits actually changed. */
                        s_dsc[i].data = e->buf;
                        lv_image_set_src(img, &s_dsc[i]);
                    }
                    lv_obj_remove_flag(img, LV_OBJ_FLAG_HIDDEN);
                    continue;
                }
            } else if (!pending(&k) && s_n_pending < 32) {
                if (xQueueSend(s_req_q, &k, 0) == pdTRUE) s_pending[s_n_pending++] = k;
            }
            lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
            s_dsc[i].data = nullptr;
        }
    place_markers();
}


static void poll_cb(lv_timer_t*)
{
    if (s_act) activity_poll();
    if (!s_box) return;
    net_poll();
    static int shown = -1; /* 1 = "No map" label showing */
    int want = (tiles_drawable() || (s_tracer_on && s_tracer_graph)) ? 0 : 1;
    if (want != shown) {
        shown = want;
        if (want) lv_obj_remove_flag(s_nomap, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_nomap, LV_OBJ_FLAG_HIDDEN);
        if (s_visible) layout();
        if (s_tile_listener) s_tile_listener();
    }
    if (!tiles_drawable()) return;
    bool got = false;
    result_t r;
    while (xQueueReceive(s_res_q, &r, 0) == pdTRUE) {
        unpend(&r.k);
        if (r.ms == 0xffffffffu) continue; /* skipped: zoom changed */
        cache_put(&r);
        if (r.buf) { s_decoded++; s_decode_ms += r.ms; if ((s_decoded % 20) == 1) ESP_LOGI(TAG, "tile z%d %ld/%ld %lums (avg %lums over %lu)", r.k.z, (long)r.k.x, (long)r.k.y, (unsigned long)r.ms, (unsigned long)(s_decode_ms / s_decoded), (unsigned long)s_decoded); }
        got = true;
    }
    if (s_visible && (got || s_stamp == 0)) layout();
    if (got && s_tile_listener) s_tile_listener();
}

/* ---------- interaction ---------- */
static void set_zoom(int z, double fx, double fy)
{
    if (z < (s_big ? ZMIN + 1 : ZMIN)) z = s_big ? ZMIN + 1 : ZMIN;
    if (z > (s_big ? ZMAX_BIG : ZMAX)) z = s_big ? ZMAX_BIG : ZMAX;
    if (z == s_z) return;
    /* keep the point under (fx,fy) fixed */
    double wx = s_cx - s_w / 2.0 + fx, wy = s_cy - s_h / 2.0 + fy;
    double f = ldexp(1.0, z - s_z);
    wx *= f; wy *= f;
    s_cx = wx - fx + s_w / 2.0;
    s_cy = wy - fy + s_h / 2.0;
    s_z = z;
    clamp_center();
    char b[16];
    snprintf(b, sizeof(b), "z%d", s_z);
    if (s_zoom_lbl) lv_label_set_text(s_zoom_lbl, b);
    layout();
}

static void zin_cb(lv_event_t*) { set_zoom(s_z + 1, s_w / 2.0, s_h / 2.0); }
static void zout_cb(lv_event_t*) { set_zoom(s_z - 1, s_w / 2.0, s_h / 2.0); }

#ifdef UI_STRESS
void map_stress_step(void)
{ /* random zoom 5..17 and pan within ~20 km of the default map centre */
    int z = 5 + (int)(esp_random() % 13);
    double lat = HOME_LAT + ((int)(esp_random() % 2000) - 1000) / 5000.0;
    double lon = HOME_LON + ((int)(esp_random() % 2000) - 1000) / 5000.0;
    set_zoom(z, s_w / 2.0, s_h / 2.0);
    s_cx = lon2x(lon, s_z); s_cy = lat2y(lat, s_z); clamp_center(); layout();
}
#endif
static void center_on(double lat, double lon)
{
    s_cx = lon2x(lon, s_z);
    s_cy = lat2y(lat, s_z);
    clamp_center();
    layout();
}

static void follow_style(void)
{
    if (s_me_btn) {
        lv_obj_set_style_bg_color(s_me_btn, lv_color_hex(s_follow_me ? C_BLUE : C_BG), 0);
        lv_obj_t* l = lv_obj_get_child(s_me_btn, 0);
        if (l) lv_obj_set_style_text_color(l, lv_color_hex(s_follow_me ? 0xFFFFFF : C_INK), 0);
    }
    if (s_lead_btn) {
        if (!s_saver_on && s_nav_has && !s_tracer_on) lv_obj_remove_flag(s_lead_btn, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_lead_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(s_lead_btn);
    }
}

static int nav_ci(void)
{
    if (!s_nav_has || !s_snap) return -1;
    for (int i = 0; i < s_snap->n_contacts; ++i)
        if (memcmp(s_snap->contacts[i].pubkey, s_nav_key, 32) == 0) return i;
    return -1;
}

static void fit_pair(int32_t la1, int32_t lo1, int32_t la2, int32_t lo2)
{
    double minla = (la1 < la2 ? la1 : la2) / 1e6, maxla = (la1 > la2 ? la1 : la2) / 1e6;
    double minlo = (lo1 < lo2 ? lo1 : lo2) / 1e6, maxlo = (lo1 > lo2 ? lo1 : lo2) / 1e6;
    int zmin = s_big ? ZMIN + 1 : ZMIN;
    int zmax = s_big ? ZMAX_BIG : ZMAX;
    int vw = s_w > 0 ? s_w : M_SCREEN_W;
    int vh = s_h > 0 ? s_h : M_SCREEN_H;
    const int pad = 80;
    int best = zmin;
    for (int z = zmax; z >= zmin; --z) {
        double x0 = lon2x(minlo, z), x1 = lon2x(maxlo, z);
        double y0 = lat2y(maxla, z), y1 = lat2y(minla, z);
        if ((x1 - x0) + 2 * pad <= (double)vw && (y1 - y0) + 2 * pad <= (double)vh) { best = z; break; }
    }
    s_z = best;
    if (s_z < zmin) s_z = zmin;
    if (s_z > zmax) s_z = zmax;
    if (s_zoom_lbl) {
        char b[16];
        snprintf(b, sizeof(b), "z%d", s_z);
        lv_label_set_text(s_zoom_lbl, b);
    }
    s_cx = (lon2x(minlo, s_z) + lon2x(maxlo, s_z)) / 2.0;
    s_cy = (lat2y(maxla, s_z) + lat2y(minla, s_z)) / 2.0;
    clamp_center();
    s_centered = true;
    layout();
}

bool map_follow_me(void) { return s_follow_me; }
bool map_follow_leader(void) { return s_follow_lead; }

void map_set_nav_target(const uint8_t key[32])
{
    bool any = false;
    if (key) for (int i = 0; i < 32; ++i) if (key[i]) { any = true; break; }
    if (!any) {
        memset(s_nav_key, 0, 32);
        s_nav_has = false;
        s_follow_lead = false;
    } else {
        memcpy(s_nav_key, key, 32);
        s_nav_has = true;
    }
    follow_style();
}

bool map_nav_target(uint8_t key_out[32])
{
    if (!s_nav_has) return false;
    if (key_out) memcpy(key_out, s_nav_key, 32);
    return true;
}

static bool contact_ll(const app_snapshot_t* s, int ci, int32_t* la, int32_t* lo)
{
    if (!s || ci < 0 || ci >= s->n_contacts) return false;
    contact_pos_t p;
    if (!contact_best_pos(s, s->contacts[ci].pubkey, &p) || !p.has) return false;
    *la = p.lat_e6;
    *lo = p.lon_e6;
    return true;
}

void map_set_follow_me(bool on)
{
    if (s_pick_cb) return;
    s_follow_me = on;
    if (on) s_follow_lead = false;
    follow_style();
    if (on && s_snap && (s_snap->self.lat_e6 || s_snap->self.lon_e6))
        center_on(s_snap->self.lat_e6 / 1e6, s_snap->self.lon_e6 / 1e6);
    ESP_LOGI(TAG, "follow-me %s", on ? "on" : "off");
}

bool map_set_follow_leader(bool on)
{
    if (!on) {
        s_follow_lead = false;
        follow_style();
        ESP_LOGI(TAG, "follow-leader off");
        return true;
    }
    if (!s_nav_has || !s_snap) return false;
    int ci = nav_ci();
    int32_t tla, tlo;
    if (ci < 0 || !contact_ll(s_snap, ci, &tla, &tlo)) return false;
    if (!(s_snap->self.lat_e6 || s_snap->self.lon_e6)) return false;
    s_follow_lead = true;
    s_follow_me = false;
    follow_style();
    fit_pair(s_snap->self.lat_e6, s_snap->self.lon_e6, tla, tlo);
    ESP_LOGI(TAG, "follow-leader on");
    return true;
}

void map_follow_tick(const app_snapshot_t* snap)
{
    if (!snap || s_saver_on || s_tracer_on || s_pick_cb) return;
    if (!s_follow_me && !s_follow_lead) return;
    if (s_follow_me) {
        if (snap->self.lat_e6 || snap->self.lon_e6)
            center_on(snap->self.lat_e6 / 1e6, snap->self.lon_e6 / 1e6);
        return;
    }
    int ci = nav_ci();
    int32_t tla, tlo;
    if (ci < 0 || !contact_ll(snap, ci, &tla, &tlo) || !(snap->self.lat_e6 || snap->self.lon_e6)) return;
    fit_pair(snap->self.lat_e6, snap->self.lon_e6, tla, tlo);
}

void map_follow_draw(lv_event_t* e)
{
    if (lv_event_get_code(e) != LV_EVENT_DRAW_POST) return;
    lv_obj_t* obj = (lv_obj_t*)lv_event_get_target(e);
    lv_layer_t* layer = lv_event_get_layer(e);
    if (!obj || !layer) return;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    int cx = (a.x1 + a.x2) / 2;
    int cy = (a.y1 + a.y2) / 2;
    bool on = s_follow_lead;
    uint32_t col = on ? 0xFFFFFF : C_INK;
    uint32_t fill = on ? C_BLUE : C_BG;
    (void)fill;
    int r = 9;
    auto dot = [&](int x, int y, uint32_t c) {
        lv_draw_rect_dsc_t rd;
        lv_draw_rect_dsc_init(&rd);
        rd.bg_opa = LV_OPA_COVER;
        rd.bg_color = lv_color_hex(c);
        rd.radius = LV_RADIUS_CIRCLE;
        rd.border_width = on ? 0 : 2;
        rd.border_color = lv_color_hex(C_INK);
        rd.border_opa = LV_OPA_COVER;
        lv_area_t d = { (lv_coord_t)(x - r), (lv_coord_t)(y - r),
                        (lv_coord_t)(x + r), (lv_coord_t)(y + r) };
        lv_draw_rect(layer, &rd, &d);
    };
    /* Two dots, you and the leader, joined by a short bar. */
    lv_draw_line_dsc_t ld;
    lv_draw_line_dsc_init(&ld);
    ld.width = 3;
    ld.color = lv_color_hex(on ? 0xFFFFFF : C_MID);
    ld.round_start = 1;
    ld.round_end = 1;
    ld.p1.x = (lv_value_precise_t)(cx - 11);
    ld.p1.y = (lv_value_precise_t)(cy + 4);
    ld.p2.x = (lv_value_precise_t)(cx + 11);
    ld.p2.y = (lv_value_precise_t)(cy - 4);
    lv_draw_line(layer, &ld);
    dot(cx - 11, cy + 4, on ? 0xFFFFFF : col);
    dot(cx + 11, cy - 4, on ? 0x93C5FD : col);
}

static void me_cb(lv_event_t*)
{
    if (s_follow_me) {
        map_set_follow_me(false);
        return;
    }
    map_set_follow_me(true);
    if (!s_follow_me) {
        /* pick in progress, or no-op: still one-shot centre */
        if (s_snap && (s_snap->self.lat_e6 || s_snap->self.lon_e6))
            center_on(s_snap->self.lat_e6 / 1e6, s_snap->self.lon_e6 / 1e6);
        else center_on(HOME_LAT, HOME_LON);
    }
}

static void (*s_dl_cb)(void);
static void dl_cb(lv_event_t*) { if (s_dl_cb) s_dl_cb(); }
static void refresh_cb(lv_event_t*)
{
    map_tiles_retry_missing();
    s_snap_gen = 0xffffffffu;
    layout();
}

void map_set_touch_lock(bool on) { s_touch_lock = on; }
bool map_touch_locked(void) { return s_touch_lock; }

static void drag_cb(lv_event_t* e)
{
    if (s_touch_lock) return;
    if (s_tracer_on && s_tracer_graph) return;
    lv_indev_t* in = lv_indev_active();
    if (!in) return;
    lv_point_t v;
    lv_indev_get_vect(in, &v);
    if (!v.x && !v.y) return;
    s_cx -= v.x;
    s_cy -= v.y;
    clamp_center();
    if (s_follow_me || s_follow_lead) {
        s_follow_me = false;
        s_follow_lead = false;
        follow_style();
        ESP_LOGI(TAG, "follow off (pan)");
    }
    layout();
    (void)e;
}

static void hide_pop(void) { lv_obj_add_flag(s_pop, LV_OBJ_FLAG_HIDDEN); s_pop_contact = -1; }
static void pop_close_cb(lv_event_t*) { hide_pop(); }
static void pop_chat_cb(lv_event_t*)
{
    int c = s_pop_contact;
    hide_pop();
    if (c >= 0 && s_open_chat) s_open_chat(c);
}

static double x2lon(double x, int z) { return x / (TILE * (double)(1 << z)) * 360.0 - 180.0; }
static double y2lat(double y, int z)
{
    double n = M_PI - 2.0 * M_PI * y / (TILE * (double)(1 << z));
    return 180.0 / M_PI * atan(0.5 * (exp(n) - exp(-n)));
}

static void pop_more_cb(lv_event_t*)
{
    int c = s_pop_contact;
    bool self = !lv_obj_has_flag(s_pop, LV_OBJ_FLAG_HIDDEN) && lv_obj_has_flag(s_pop_btn, LV_OBJ_FLAG_HIDDEN);
    hide_pop();
    if (s_more_cb) s_more_cb(self ? -1 : c);
}

static void pick_end(bool ok)
{
    lv_obj_add_flag(s_pick_bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_cross, LV_OBJ_FLAG_HIDDEN);
    void (*cb)(bool, double, double) = s_pick_cb;
    s_pick_cb = nullptr;
    if (cb) cb(ok, y2lat(s_cy, s_z), x2lon(s_cx, s_z));
}
static void pick_ok_cb(lv_event_t*) { pick_end(true); }
static void pick_cancel_cb(lv_event_t*) { pick_end(false); }

void map_pick_begin(void (*done)(bool ok, double lat, double lon))
{
    s_pick_cb = done;
    hide_pop();
    lv_obj_remove_flag(s_pick_bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_cross, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_cross);
    lv_obj_move_foreground(s_pick_bar);
}

bool map_picking(void) { return s_pick_cb != nullptr; }

void map_get_center(double* lat, double* lon)
{
    if (lat) *lat = y2lat(s_cy, s_z);
    if (lon) *lon = x2lon(s_cx, s_z);
}

void map_set_more_cb(void (*more)(int contact_idx)) { s_more_cb = more; }

static void mark_cb(lv_event_t* e)
{
    if (s_pick_cb) return; /* picking a spot: pins are not buttons */
    int c = (int)(intptr_t)lv_event_get_user_data(e);
    if (!s_snap) return;
    char meta[192];
    if (c < 0) {
        lv_label_set_text(s_pop_title, s_snap->self.name[0] ? s_snap->self.name : "My radio");
        snprintf(meta, sizeof(meta), "This radio  -  %.5f, %.5f", s_snap->self.lat_e6 / 1e6, s_snap->self.lon_e6 / 1e6);
        lv_obj_add_flag(s_pop_btn, LV_OBJ_FLAG_HIDDEN);
    } else {
        if (c >= s_snap->n_contacts) return;
        const contact_t* ct = &s_snap->contacts[c];
        lv_label_set_text(s_pop_title, ct->name);
        char when[24] = "-";
        if (ct->last_advert > 1600000000u) {
            time_t t = ct->last_advert;
            struct tm tm;
            localtime_r(&t, &tm);
            strftime(when, sizeof(when), "%d %b %H:%M", &tm);
        }
        const char* kind = ct->type == MC_ADV_REPEATER ? "Repeater" : ct->type == MC_ADV_ROOM ? "Room" :
                           ct->type == MC_ADV_SENSOR ? "Sensor" : "Companion";
        char path[24];
        if (ct->path_len < 0) snprintf(path, sizeof(path), "Flood");
        else if (ct->path_len == 0) snprintf(path, sizeof(path), "Direct");
        else snprintf(path, sizeof(path), "%d hop%s", ct->path_len, ct->path_len == 1 ? "" : "s");
        contact_pos_t pp;
        int32_t pla = ct->lat_e6, plo = ct->lon_e6;
        const char* psrc = "advert";
        char age[40] = "";
        if (contact_best_pos(s_snap, ct->pubkey, &pp) && pp.has) {
            pla = pp.lat_e6; plo = pp.lon_e6;
            psrc = contact_pos_source(&pp);
            contact_pos_fmt_age(&pp, age, sizeof(age));
        }
        snprintf(meta, sizeof(meta), "%s  -  heard %s  -  %s\n%.5f, %.5f  (%s%s%s)  -  key %02x%02x%02x%02x%02x%02x",
                 kind, when, path, pla / 1e6, plo / 1e6, psrc,
                 age[0] ? ", " : "", age,
                 ct->pubkey[0], ct->pubkey[1], ct->pubkey[2], ct->pubkey[3], ct->pubkey[4], ct->pubkey[5]);
        lv_obj_remove_flag(s_pop_btn, LV_OBJ_FLAG_HIDDEN);
    }
    lv_label_set_text(s_pop_meta, meta);
    s_pop_contact = c;
    lv_obj_remove_flag(s_pop, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_pop);
}

static uint32_t type_col(uint8_t t)
{
    if (t == MC_ADV_REPEATER) return 0x2E9D57;
    if (t == MC_ADV_ROOM) return 0x8E44AD;
    if (t == MC_ADV_SENSOR) return 0xE67E22;
    return C_BLUE;
}

/* Pin: a dot with its name under it in a small rounded box. Names use a
 * fixed dark navy on a light pill so they stay readable on both light and
 * dark map tiles (theme ink is white in dark mode, and vanished on OSM). */
#define MARK_W 300
#define MAP_LBL_INK  0x1A2A44u  /* dark navy */
#define MAP_LBL_PILL 0xF4F1EAu  /* warm off-white */
static lv_obj_t* name_label(lv_obj_t* m, const char* name)
{
    lv_obj_t* l = lv_label_create(m);
    lv_label_set_text(l, name);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(l, MARK_W - 8, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(l, FONT_META, 0); /* 20 px */
    lv_obj_set_style_text_color(l, lv_color_hex(MAP_LBL_INK), 0);
    lv_obj_set_style_bg_color(l, lv_color_hex(MAP_LBL_PILL), 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_90, 0);
    lv_obj_set_style_radius(l, 6, 0);
    lv_obj_set_style_pad_hor(l, 5, 0);
    lv_obj_set_style_pad_ver(l, 1, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 41);
    return l;
}

static lv_obj_t* make_mark(const char* name, uint32_t col, int ud)
{
    lv_obj_t* m = lv_obj_create(s_tiles);
    lv_obj_remove_style_all(m);
    lv_obj_set_size(m, MARK_W, LV_SIZE_CONTENT); /* height follows the (wrapped) name */
    lv_obj_set_style_pad_bottom(m, 4, 0);         /* room below the box */
    lv_obj_remove_flag(m, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(m, LV_OBJ_FLAG_CLICKABLE);
    name_label(m, name);
    /* Dot last: always drawn above its name, and it is the last child. */
    lv_obj_t* dot = lv_obj_create(m);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 26, 26);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(col), 0);
    lv_obj_set_user_data(dot, (void*)(uintptr_t)col);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(dot, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(dot, 3, 0);
    lv_obj_align(dot, LV_ALIGN_TOP_MID, 0, 13);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(m, mark_cb, LV_EVENT_CLICKED, (void*)(intptr_t)ud);
    lv_obj_add_event_cb(m, mark_deleted_cb, LV_EVENT_DELETE, nullptr);
    return m;
}

static void rebuild_markers(void)
{
    for (int i = 0; i < s_n_marks; ++i) lv_obj_delete(s_marks[i]);
    s_n_marks = 0;
    int with_pos = 0;
    for (int i = 0; i < s_snap->n_contacts && s_n_marks < MAX_MARK; ++i) {
        const contact_t* c = &s_snap->contacts[i];
        contact_pos_t pp;
        if (!contact_best_pos(s_snap, c->pubkey, &pp) || !pp.has) continue;
        with_pos++;
        s_mark_idx[s_n_marks] = i;
        s_marks[s_n_marks++] = make_mark(c->name, type_col(c->type), i);
    }
    if (s_snap->self.lat_e6 || s_snap->self.lon_e6) {
        s_mark_idx[s_n_marks] = -1;
        s_marks[s_n_marks++] = make_mark("Me", C_RED, -1);
    }
    ESP_LOGI(TAG, "markers: %d of %u contacts have a position, self %s", with_pos, (unsigned)s_snap->n_contacts,
             (s_snap->self.lat_e6 || s_snap->self.lon_e6) ? "yes" : "no");
}

static void place_markers(void)
{
    if (!s_snap) return;
    if (s_tracer_on || s_saver_on) {
        for (int i = 0; i < s_n_marks; ++i) {
            if (s_saver_on && s_saver_ci != -2) {
                int ci = s_mark_idx[i];
                bool keep = (ci < 0) || (s_saver_ci >= 0 && ci == s_saver_ci);
                if (keep) {
                    int32_t la, lo;
                    if (ci < 0) { la = s_snap->self.lat_e6; lo = s_snap->self.lon_e6; }
                    else if (!contact_ll(s_snap, ci, &la, &lo)) { la = 0; lo = 0; }
                    if (la || lo) {
                        double left = s_cx - s_w / 2.0, top = s_cy - s_h / 2.0;
                        int px = (int)(lon2x(lo / 1e6, s_z) - left), py = (int)(lat2y(la / 1e6, s_z) - top);
                        if (px >= -MARK_W / 2 && py >= -140 && px <= s_w + MARK_W / 2 && py <= s_h + 30) {
                            lv_obj_remove_flag(s_marks[i], LV_OBJ_FLAG_HIDDEN);
                            lv_obj_set_pos(s_marks[i], px - MARK_W / 2, py - 26);
                            continue;
                        }
                    }
                }
            }
            lv_obj_add_flag(s_marks[i], LV_OBJ_FLAG_HIDDEN);
        }
        /* Do not invalidate the whole tile layer here. Live View / the
         * screensaver set s_saver_on, and layout() (tile arrivals, GPS
         * jitter) used to call this every time, which full-redraws the
         * map and shows the old "blue flash" (clear colour / large
         * invalidate). Route overlay is DRAW_POST on s_tiles; callers
         * that actually change the camera or route already invalidate. */
        return;
    }
    double left = s_cx - s_w / 2.0, top = s_cy - s_h / 2.0;
    for (int i = 0; i < s_n_marks; ++i) {
        int ci = s_mark_idx[i];
        int32_t la, lo;
        if (ci < 0) { la = s_snap->self.lat_e6; lo = s_snap->self.lon_e6; }
        else if (!contact_ll(s_snap, ci, &la, &lo)) { la = 0; lo = 0; }
        int px = (int)(lon2x(lo / 1e6, s_z) - left), py = (int)(lat2y(la / 1e6, s_z) - top);
        if (px < -MARK_W / 2 || py < -140 || px > s_w + MARK_W / 2 || py > s_h + 30) { lv_obj_add_flag(s_marks[i], LV_OBJ_FLAG_HIDDEN); continue; }
        lv_obj_remove_flag(s_marks[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(s_marks[i], px - MARK_W / 2, py - 26); /* markers are created after the tiles, so already on top */
    }
    /* Route overlay is DRAW_POST on s_tiles. A full invalidate here
     * on every place_markers() (tile load, pin move) was flashing the
     * map; lv_obj_set_pos already invalidates the moved pins, and a
     * child-tile invalidate still reruns DRAW_POST for that area. */
}


/* ---------- message route overlay (drawn on the tile layer, no extra objects) ---------- */
#define ROUTE_START  0x00FF00u  /* pure green: route origin / sender */
#define ROUTE_END    0xFF0000u  /* pure red: route destination / self */
#define ROUTE_RING_W 0xFFFFFFu  /* white ring on interpolated / unknown hops */
#define ROUTE_OUTLN  0x111111u  /* dark outline for start and finish */
#define ROUTE_HALO   0xFFFFFFu  /* light halo under hop-number labels */

/* Hop i of a route with `count` points: i = 0 is pure green, i = N is
 * pure red, N = count-1. Intermediate hops blend linearly in RGB. */
static uint32_t route_hop_color(int i, int count)
{
    if (count <= 1 || i <= 0) return ROUTE_START;
    int n = count - 1;
    if (i >= n) return ROUTE_END;
    uint32_t r = (uint32_t)(255 * i / n);
    uint32_t g = 255u - r;
    return (r << 16) | (g << 8);
}

static void route_bar_show(bool on)
{
    if (!s_route_bar) return;
    if (on) {
        lv_obj_remove_flag(s_route_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_route_bar);
    } else {
        lv_obj_add_flag(s_route_bar, LV_OBJ_FLAG_HIDDEN);
    }
}

/* A hop the resolver actually placed (contact / endpoint coordinates). */
static bool route_point_real_pos(const route_point_t* p)
{
    return p && p->has_pos && (p->lat_e6 || p->lon_e6);
}

/* Display position for hop i. Hops with no real position are interpolated
 * evenly between the nearest placed nodes on each side: a run of N unknowns
 * between two known nodes sits at k/(N+1) along that segment, k = 1..N,
 * in web-mercator so the dots lie on the drawn line. If only one side is
 * known, the hop stays unplaced (the previous behaviour). Interpolated
 * markers can be hidden with the footer toggle (default: shown). */
static bool route_point_place(int i, int32_t* la, int32_t* lo, bool* interpolated)
{
    if (interpolated) *interpolated = false;
    if (i < 0 || i >= s_route.count) return false;
    const route_point_t* p = &s_route.points[i];
    if (route_point_real_pos(p)) {
        if (la) *la = p->lat_e6;
        if (lo) *lo = p->lon_e6;
        return true;
    }
    int b = -1, a = -1;
    for (int j = i - 1; j >= 0; --j) {
        if (route_point_real_pos(&s_route.points[j])) { b = j; break; }
    }
    for (int j = i + 1; j < s_route.count; ++j) {
        if (route_point_real_pos(&s_route.points[j])) { a = j; break; }
    }
    if (b < 0 || a < 0) return false; /* only one side known: leave unplaced */
    if (s_hide_uncertain) return false;
    int n = a - b - 1;
    int k = i - b;
    if (n < 1 || k < 1 || k > n) return false;
    const int z = 16;
    double frac = (double)k / (double)(n + 1);
    double x0 = lon2x(s_route.points[b].lon_e6 / 1e6, z);
    double y0 = lat2y(s_route.points[b].lat_e6 / 1e6, z);
    double x1 = lon2x(s_route.points[a].lon_e6 / 1e6, z);
    double y1 = lat2y(s_route.points[a].lat_e6 / 1e6, z);
    double lo_d = x2lon(x0 + (x1 - x0) * frac, z);
    double la_d = y2lat(y0 + (y1 - y0) * frac, z);
    if (la) *la = (int32_t)lround(la_d * 1e6);
    if (lo) *lo = (int32_t)lround(lo_d * 1e6);
    if (interpolated) *interpolated = true;
    return true;
}

static void route_draw_cb(lv_event_t* e)
{
    if (!s_route_on || s_route.count < 1) return;
    if (lv_event_get_code(e) != LV_EVENT_DRAW_POST) return;
    lv_layer_t* layer = lv_event_get_layer(e);
    if (!layer) return;
    double left = s_cx - s_w / 2.0, top = s_cy - s_h / 2.0;

    int32_t pla, plo;
    int prev_i = -1;
    int32_t prev_la = 0, prev_lo = 0;
    for (int i = 0; i < s_route.count; ++i) {
        if (!route_point_place(i, &pla, &plo, nullptr)) continue;
        if (prev_i >= 0) {
            bool gap = i - prev_i > 1;
            lv_draw_line_dsc_t dsc;
            lv_draw_line_dsc_init(&dsc);
            dsc.width = 6;
            dsc.round_start = 1;
            dsc.round_end = 1;
            /* Segment colour follows the destination hop so the path
             * shifts green -> red along the route (i = 0..N). */
            dsc.color = lv_color_hex(route_hop_color(i, s_route.count));
            if (gap) {
                dsc.dash_width = 14;
                dsc.dash_gap = 12;
            }
            dsc.p1.x = (lv_value_precise_t)(lon2x(prev_lo / 1e6, s_z) - left);
            dsc.p1.y = (lv_value_precise_t)(lat2y(prev_la / 1e6, s_z) - top);
            dsc.p2.x = (lv_value_precise_t)(lon2x(plo / 1e6, s_z) - left);
            dsc.p2.y = (lv_value_precise_t)(lat2y(pla / 1e6, s_z) - top);
            lv_draw_line(layer, &dsc);
        }
        prev_i = i;
        prev_la = pla;
        prev_lo = plo;
    }

    for (int i = 0; i < s_route.count; ++i) {
        const route_point_t* p = &s_route.points[i];
        bool interp = false;
        int32_t la, lo;
        if (!route_point_place(i, &la, &lo, &interp)) continue;
        int x = (int)lround(lon2x(lo / 1e6, s_z) - left);
        int y = (int)lround(lat2y(la / 1e6, s_z) - top);
        if (x < -20 || y < -20 || x > s_w + 20 || y > s_h + 20) continue;
        bool is_start = (i == 0);
        bool is_end = (s_route.count > 1 && i == s_route.count - 1);
        uint32_t fill = route_hop_color(i, s_route.count);
        uint32_t ring;
        int r, bw;
        if (is_start || is_end) {
            ring = ROUTE_OUTLN; r = 16; bw = 3;
        } else if (interp || p->state == ROUTE_HOP_UNKNOWN
                   || p->state == ROUTE_HOP_AMBIGUOUS
                   || p->conf < 40) {
            /* Gradient fill with a white ring, not all-white. */
            ring = ROUTE_RING_W; r = 14; bw = 2;
        } else if (p->conf < 70) {
            /* Medium confidence: keep the green-to-red fill, lighter ring. */
            ring = 0xBBBBBBu; r = 14; bw = 2;
        } else {
            ring = ROUTE_OUTLN; r = 14; bw = 2;
        }
        lv_draw_rect_dsc_t rd;
        lv_draw_rect_dsc_init(&rd);
        rd.bg_opa = LV_OPA_COVER;
        rd.bg_color = lv_color_hex(ring);
        rd.radius = LV_RADIUS_CIRCLE;
        rd.border_width = 0;
        lv_area_t area = { (lv_coord_t)(x - r), (lv_coord_t)(y - r), (lv_coord_t)(x + r), (lv_coord_t)(y + r) };
        lv_draw_rect(layer, &rd, &area);
        rd.bg_color = lv_color_hex(fill);
        int r2 = r - bw;
        lv_area_t inner = { (lv_coord_t)(x - r2), (lv_coord_t)(y - r2), (lv_coord_t)(x + r2), (lv_coord_t)(y + r2) };
        lv_draw_rect(layer, &rd, &inner);
        if (is_start || is_end) continue;
        char n[16];
        snprintf(n, sizeof(n), "%d", i);
        lv_draw_label_dsc_t ld;
        lv_draw_label_dsc_init(&ld);
        ld.font = FONT_SMALL;
        ld.align = LV_TEXT_ALIGN_CENTER;
        ld.text = n;
        ld.text_local = 1; /* copy: n is on the stack and drawing is deferred */
        lv_area_t ta = { (lv_coord_t)(x - 16), (lv_coord_t)(y - 11), (lv_coord_t)(x + 16), (lv_coord_t)(y + 12) };
        /* Light halo then dark text so the number stays readable on both
         * green and red fills. */
        ld.color = lv_color_hex(ROUTE_HALO);
        static const int ox[4] = { -1, 1, 0, 0 };
        static const int oy[4] = { 0, 0, -1, 1 };
        for (int k = 0; k < 4; ++k) {
            lv_area_t ha = { (lv_coord_t)(ta.x1 + ox[k]), (lv_coord_t)(ta.y1 + oy[k]),
                             (lv_coord_t)(ta.x2 + ox[k]), (lv_coord_t)(ta.y2 + oy[k]) };
            lv_draw_label(layer, &ld, &ha);
        }
        ld.color = lv_color_hex(ROUTE_OUTLN);
        lv_draw_label(layer, &ld, &ta);
    }
}

static void fit_route(void)
{
    int nplace = 0;
    double minla = 90, maxla = -90, minlo = 180, maxlo = -180;
    for (int i = 0; i < s_route.count; ++i) {
        int32_t la_e6, lo_e6;
        if (!route_point_place(i, &la_e6, &lo_e6, nullptr)) continue;
        double la = la_e6 / 1e6, lo = lo_e6 / 1e6;
        if (la < minla) minla = la;
        if (la > maxla) maxla = la;
        if (lo < minlo) minlo = lo;
        if (lo > maxlo) maxlo = lo;
        nplace++;
    }
    if (!nplace) { s_route_fit = false; return; }
    int zmin = s_big ? ZMIN + 1 : ZMIN;
    int zmax = s_big ? ZMAX_BIG : ZMAX;
    int vw = s_w > 0 ? s_w : M_SCREEN_W;
    int vh = s_h > 0 ? s_h : M_SCREEN_H;
    const int pad = 120;
    if (nplace < 2) {
        s_z = 13;
        if (s_z < zmin) s_z = zmin;
        if (s_z > zmax) s_z = zmax;
    } else {
        int best = zmin;
        for (int z = zmax; z >= zmin; --z) {
            double x0 = lon2x(minlo, z), x1 = lon2x(maxlo, z);
            double y0 = lat2y(maxla, z), y1 = lat2y(minla, z);
            if ((x1 - x0) + 2 * pad <= vw && (y1 - y0) + 2 * pad <= vh) { best = z; break; }
        }
        s_z = best;
    }
    if (s_z < zmin) s_z = zmin;
    if (s_z > zmax) s_z = zmax;
    if (s_zoom_lbl) {
        char b[16];
        snprintf(b, sizeof(b), "z%d", s_z);
        lv_label_set_text(s_zoom_lbl, b);
    }
    s_cx = (lon2x(minlo, s_z) + lon2x(maxlo, s_z)) / 2.0;
    s_cy = (lat2y(maxla, s_z) + lat2y(minla, s_z)) / 2.0;
    clamp_center();
    s_centered = true;
    s_route_fit = false;
}

/* Put a lat/lon at the true screen centre. The message card floats on top. */
static void saver_place_latlon(double lat, double lon)
{
    s_cx = lon2x(lon, s_z);
    s_cy = lat2y(lat, s_z);
    clamp_center();
}

static void saver_capture_originator(int sender_ci)
{
    s_saver_has_orig = false;
    s_saver_orig_fallback = false;
    auto take = [&](int32_t la_e6, int32_t lo_e6) -> bool {
        if (!(la_e6 || lo_e6)) return false;
        s_saver_olat = la_e6 / 1e6;
        s_saver_olon = lo_e6 / 1e6;
        s_saver_has_orig = true;
        return true;
    };
    /* Prefer the message originator: route start, then the sender contact. */
    if (s_route_on && s_route.count > 0 && s_route.points[0].has_pos &&
        take(s_route.points[0].lat_e6, s_route.points[0].lon_e6))
        return;
    if (s_snap && sender_ci >= 0 && sender_ci < s_snap->n_contacts) {
        const contact_t* c = &s_snap->contacts[sender_ci];
        { int32_t la, lo; if (contact_ll(s_snap, sender_ci, &la, &lo) && take(la, lo)) return; }
    }
    /* Sender has no position: first positioned node on the route (a hop, or you). */
    if (s_route_on) {
        for (int i = 0; i < s_route.count; ++i) {
            if (s_route.points[i].has_pos &&
                take(s_route.points[i].lat_e6, s_route.points[i].lon_e6)) {
                s_saver_orig_fallback = true;
                return;
            }
        }
    }
}

/* Screensaver: tightest zoom that holds every positioned node of this
 * message (sender, hops, you) on the full map, with a small margin.
 * The message card floats on top and does not inset the fit. One point:
 * a close zoom. A zoom offset, if the user has changed zoom on this
 * message, is applied after the fit. Centre-on-originator is separate. */
static void fit_saver(int reserve_l, int reserve_t)
{
    int nplace = 0;
    double minla = 90, maxla = -90, minlo = 180, maxlo = -180;
    auto add = [&](int32_t la_e6, int32_t lo_e6) {
        if (!(la_e6 || lo_e6)) return;
        double la = la_e6 / 1e6, lo = lo_e6 / 1e6;
        if (la < minla) minla = la;
        if (la > maxla) maxla = la;
        if (lo < minlo) minlo = lo;
        if (lo > maxlo) maxlo = lo;
        nplace++;
    };
    if (s_route_on) {
        for (int i = 0; i < s_route.count; ++i) {
            int32_t la_e6, lo_e6;
            if (route_point_place(i, &la_e6, &lo_e6, nullptr))
                add(la_e6, lo_e6);
        }
    } else if (s_snap) {
        if (s_saver_ci >= 0 && s_saver_ci < s_snap->n_contacts) {
            const contact_t* c = &s_snap->contacts[s_saver_ci];
            { int32_t la, lo; if (contact_ll(s_snap, s_saver_ci, &la, &lo)) add(la, lo); }
        }
        add(s_snap->self.lat_e6, s_snap->self.lon_e6);
    }
    (void)reserve_l;
    (void)reserve_t;
    if (!nplace) { s_route_fit = false; s_saver_z_fit = s_z; return; }

    int zmin = s_big ? ZMIN + 1 : ZMIN;
    int zmax = s_big ? ZMAX_BIG : ZMAX;
    int vw = s_w > 0 ? s_w : M_SCREEN_W;
    int vh = s_h > 0 ? s_h : M_SCREEN_H;
    const int pad = 48;
    if (nplace < 2) {
        s_z = 15; /* close, street-level, when only one point is known */
        if (s_z < zmin) s_z = zmin;
        if (s_z > zmax) s_z = zmax;
    } else {
        int best = zmin;
        for (int z = zmax; z >= zmin; --z) {
            double x0 = lon2x(minlo, z), x1 = lon2x(maxlo, z);
            double y0 = lat2y(maxla, z), y1 = lat2y(minla, z);
            if ((x1 - x0) + 2 * pad <= (double)vw && (y1 - y0) + 2 * pad <= (double)vh) {
                best = z;
                break;
            }
        }
        s_z = best;
    }
    if (s_z < zmin) s_z = zmin;
    if (s_z > zmax) s_z = zmax;
    s_saver_z_fit = s_z;
    s_z = s_saver_z_fit + s_saver_z_off;
    if (s_z < zmin) s_z = zmin;
    if (s_z > zmax) s_z = zmax;
    s_saver_z_off = s_z - s_saver_z_fit;
    if (s_zoom_lbl) {
        char b[16];
        snprintf(b, sizeof(b), "z%d", s_z);
        lv_label_set_text(s_zoom_lbl, b);
    }
    s_cx = (lon2x(minlo, s_z) + lon2x(maxlo, s_z)) / 2.0;
    s_cy = (lat2y(maxla, s_z) + lat2y(minla, s_z)) / 2.0;
    clamp_center();
    s_centered = true;
    s_route_fit = false;
}

static void route_hide_cb(lv_event_t*)
{
    map_clear_route();
}

static void route_list_cb(lv_event_t*)
{
    if (s_route_list_cb) s_route_list_cb();
}

static void route_bar_build(lv_obj_t* parent)
{
    s_route_bar = lv_obj_create(parent);
    lv_obj_set_size(s_route_bar, LV_SIZE_CONTENT, 72);
    lv_obj_set_flex_flow(s_route_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_route_bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_route_bar, 10, 0);
    lv_obj_set_style_pad_hor(s_route_bar, 10, 0);
    lv_obj_set_style_pad_ver(s_route_bar, 8, 0);
    lv_obj_set_style_bg_color(s_route_bar, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_route_bar, LV_OPA_90, 0);
    lv_obj_set_style_radius(s_route_bar, 16, 0);
    lv_obj_set_style_border_width(s_route_bar, 0, 0);
    lv_obj_set_style_shadow_width(s_route_bar, 10, 0);
    lv_obj_set_style_shadow_opa(s_route_bar, LV_OPA_30, 0);
    lv_obj_align(s_route_bar, LV_ALIGN_TOP_LEFT, 16, 16);
    lv_obj_remove_flag(s_route_bar, LV_OBJ_FLAG_SCROLLABLE);
    struct { const char* t; lv_event_cb_t cb; bool primary; int w; } bs[] = {
        { LV_SYMBOL_LIST "  Hop list", route_list_cb, true, 220 },
        { "Hide route", route_hide_cb, false, 170 },
    };
    for (auto& d : bs) {
        lv_obj_t* bt = lv_button_create(s_route_bar);
        lv_obj_set_size(bt, d.w, 56);
        lv_obj_set_style_bg_color(bt, lv_color_hex(d.primary ? C_BLUE : C_SURF), 0);
        lv_obj_set_style_radius(bt, 28, 0);
        lv_obj_set_style_shadow_width(bt, 0, 0);
        lv_obj_t* bl = lv_label_create(bt);
        lv_label_set_text(bl, d.t);
        lv_obj_set_style_text_color(bl, lv_color_hex(d.primary ? 0xFFFFFF : C_INK), 0);
        lv_obj_set_style_text_font(bl, FONT_BODY, 0);
        lv_obj_center(bl);
        lv_obj_add_event_cb(bt, d.cb, LV_EVENT_CLICKED, nullptr);
    }
    lv_obj_add_flag(s_route_bar, LV_OBJ_FLAG_HIDDEN);
}

void map_set_route(const resolved_route_t* route)
{
    if (!route) { map_clear_route(); return; }
    s_route = *route;
    s_route_on = true;
    s_route_fit = true;
    route_bar_show(true);
    if (s_uncert_btn) {
        if (!s_saver_on) lv_obj_remove_flag(s_uncert_btn, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_uncert_btn, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_visible) {
        fit_route();
        layout();
    }
    if (s_tiles) lv_obj_invalidate(s_tiles);
}

void map_clear_route(void)
{
    if (!s_route_on && !s_route_fit) {
        route_bar_show(false);
        if (s_uncert_btn && !s_tracer_on) lv_obj_add_flag(s_uncert_btn, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    s_route_on = false;
    s_route_fit = false;
    memset(&s_route, 0, sizeof(s_route));
    route_bar_show(false);
    if (s_uncert_btn && !s_tracer_on) lv_obj_add_flag(s_uncert_btn, LV_OBJ_FLAG_HIDDEN);
    if (s_tiles) lv_obj_invalidate(s_tiles);
}

bool map_has_route(void) { return s_route_on; }

void map_set_route_list_cb(void (*cb)(void)) { s_route_list_cb = cb; }


/* ---------- live packet tracer (Map + Flow), drawn on the tile layer ---------- */
static pkt_tr_snap_t *s_tr;
static int16_t        s_tr_x[PKT_TR_MAX_NODES];
static int16_t        s_tr_y[PKT_TR_MAX_NODES];
static uint32_t       s_tr_seen;
static int64_t        s_tr_redraw_us;
static lv_obj_t      *s_tracer_bar;
static lv_obj_t      *s_tracer_info;
static lv_obj_t      *s_zin, *s_zout, *s_rf_btn, *s_dl_btn, *s_map_attr_lbl;
static lv_point_t     s_tr_press;

static void tracer_node_label(const pkt_tr_node_t* n, char* out, size_t len)
{
    if (n->kind == PKT_TR_ME) {
        snprintf(out, len, "%s", n->name[0] ? n->name : "You");
        return;
    }
    if (n->lookup == PKT_TR_KNOWN && n->name[0]) {
        snprintf(out, len, "%s", n->name);
        return;
    }
    if (n->lookup == PKT_TR_AMBIGUOUS && n->name[0]) {
        snprintf(out, len, "%s?", n->name);
        return;
    }
    size_t o = 0;
    for (int i = 0; i < n->id_bytes && o + 3 <= len; ++i)
        o += (size_t)snprintf(out + o, len - o, "%02x", n->id[i]);
    if (o == 0) snprintf(out, len, "?");
}

static void tracer_patch_me(const app_snapshot_t* snap)
{
    if (!s_tr || s_tr->me < 0 || !snap) return;
    pkt_tr_node_t* m = &s_tr->nodes[s_tr->me];
    const char* nm = snap->self.name[0] ? snap->self.name : "You";
    size_t nn = strlen(nm);
    if (nn >= sizeof(m->name)) nn = sizeof(m->name) - 1;
    memcpy(m->name, nm, nn);
    m->name[nn] = 0;
    int32_t la = snap->self.lat_e6, lo = snap->self.lon_e6;
    if (snap->self.tel_gps && (snap->self.tel_lat_e6 || snap->self.tel_lon_e6)) {
        la = snap->self.tel_lat_e6;
        lo = snap->self.tel_lon_e6;
    }
    if (la || lo) {
        m->has_pos = 1;
        m->lat_e6 = la;
        m->lon_e6 = lo;
    }
}

/* Contacts first, then the route cache (heard adverts). A unique named
 * cache hit names a node that is not on the radio's contact list yet. */
static void tracer_resolve_node(const app_snapshot_t* snap, int i, const pkt_tr_node_t* n)
{
    const contact_t* hits[ROUTE_MAX_CANDIDATES];
    bool relays = n->kind == PKT_TR_ROUTER;
    int found = route_lookup_hash(snap, n->id, n->id_bytes, relays, hits, ROUTE_MAX_CANDIDATES);
    if (found == 0 && !relays && n->id_bytes == 1) {
        const channel_t* ch[ROUTE_MAX_CANDIDATES];
        int cn = route_lookup_channel(snap, n->id[0], ch, ROUTE_MAX_CANDIDATES);
        if (cn >= 1) {
            pkt_tracer_resolve(i, ch[0]->name, cn, false, 0, 0);
            return;
        }
    }
    if (found == 1) {
        bool pos = hits[0]->lat_e6 || hits[0]->lon_e6;
        pkt_tracer_resolve(i, hits[0]->name, 1, pos, hits[0]->lat_e6, hits[0]->lon_e6);
        return;
    }
    if (found > 1) {
        pkt_tracer_resolve(i, hits[0]->name, found, false, 0, 0);
        return;
    }
    rc_cand_t rc[ROUTE_MAX_CANDIDATES];
    int rn = route_cache_lookup_hash(n->id, n->id_bytes, relays, rc, ROUTE_MAX_CANDIDATES);
    int named = 0, pick = -1;
    for (int k = 0; k < rn && k < ROUTE_MAX_CANDIDATES; ++k) {
        if (rc[k].name[0]) { if (pick < 0) pick = k; named++; }
    }
    if (named == 1) {
        const rc_cand_t* c = &rc[pick];
        pkt_tracer_resolve(i, c->name, 1, c->has_pos, c->lat_e6, c->lon_e6);
    } else if (named > 1) {
        pkt_tracer_resolve(i, rc[pick].name, named, false, 0, 0);
    } else {
        pkt_tracer_resolve(i, nullptr, 0, false, 0, 0);
    }
}

static void tracer_resolve(const app_snapshot_t* snap)
{
    if (!snap) return;
    /* Revisit every node when contacts or heard-advert cache change, so a
     * name that arrived after the first lookup replaces the hash in place. */
    static uint32_t s_tr_res_gen, s_tr_res_rc;
    uint32_t rcg = route_cache_gen();
    bool retry_all = snap->gen != s_tr_res_gen || rcg != s_tr_res_rc;
    s_tr_res_gen = snap->gen;
    s_tr_res_rc = rcg;
    if (retry_all) {
        pkt_tr_snap_t tmp;
        pkt_tracer_snapshot(&tmp);
        for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
            if (!tmp.nodes[i].used || tmp.nodes[i].kind == PKT_TR_ME) continue;
            tracer_resolve_node(snap, i, &tmp.nodes[i]);
        }
        return;
    }
    for (int k = 0; k < 4; ++k) {
        int i = pkt_tracer_next_pending();
        if (i < 0) break;
        pkt_tr_snap_t tmp;
        pkt_tracer_snapshot(&tmp);
        if (i >= PKT_TR_MAX_NODES || !tmp.nodes[i].used) break;
        tracer_resolve_node(snap, i, &tmp.nodes[i]);
    }
}

/* Hop cap: "you" always stays; everyone farther than the limit is omitted.
 * Unknown hop counts (0xFF) are hidden when a numeric cap is set. */
static bool tracer_node_uncertain(const pkt_tr_node_t* n)
{
    if (!n) return false;
    if (n->kind == PKT_TR_ME) return false;
    return n->lookup == PKT_TR_AMBIGUOUS
        || n->lookup == PKT_TR_UNKNOWN
        || n->lookup == PKT_TR_PENDING;
}

static bool tracer_shown(const pkt_tr_node_t* n)
{
    if (!n || !n->used) return false;
    if (s_hide_uncertain && tracer_node_uncertain(n)) return false;
    if (!s_tracer_hop_lim) return true;
    if (n->kind == PKT_TR_ME || n->hops_from_me == 0) return true;
    return n->hops_from_me <= s_tracer_hop_lim;
}

static void tracer_info_set(void)
{
    if (!s_tracer_info || !s_tr) return;
    char line[256];
    if (s_tr->me < 0) {
        snprintf(line, sizeof(line), "Waiting for packets...  Heard floods from the last 20 minutes are drawn here.");
    } else if (s_tracer_sel >= 0 && s_tracer_sel < PKT_TR_MAX_NODES && tracer_shown(&s_tr->nodes[s_tracer_sel])) {
        const pkt_tr_node_t* n = &s_tr->nodes[s_tracer_sel];
        char name[PKT_TR_NAME_LEN + 4];
        tracer_node_label(n, name, sizeof(name));
        const char* kind = n->kind == PKT_TR_ME ? "you" : n->kind == PKT_TR_ROUTER ? "repeater" : "sender";
        int k = snprintf(line, sizeof(line), "%s (%s): %d pkt / 20 min", name, kind, n->usage);
        if (n->kind != PKT_TR_ME && n->hops_from_me != 0xFF && k < (int)sizeof(line))
            k += snprintf(line + k, sizeof(line) - k, ", %u hop%s", (unsigned)n->hops_from_me,
                          n->hops_from_me == 1 ? "" : "s");
        uint32_t ago = (s_tr->now_ms >= n->last_ms) ? (s_tr->now_ms - n->last_ms) / 1000 : 0;
        if (k < (int)sizeof(line)) {
            if (ago < 60) k += snprintf(line + k, sizeof(line) - k, ", heard %u s ago", (unsigned)ago);
            else if (ago < 3600) k += snprintf(line + k, sizeof(line) - k, ", heard %u min ago", (unsigned)(ago / 60));
            else k += snprintf(line + k, sizeof(line) - k, ", heard %u h ago", (unsigned)(ago / 3600));
        }
        if (n->has_radio && k < (int)sizeof(line))
            snprintf(line + k, sizeof(line) - k, ", SNR %.1f dB, RSSI %d", n->last_snr4 / 4.0, (int)n->last_rssi);
    } else {
        int routers = 0, clients = 0, packets = 0;
        for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
            if (!tracer_shown(&s_tr->nodes[i])) continue;
            routers += s_tr->nodes[i].kind == PKT_TR_ROUTER;
            clients += s_tr->nodes[i].kind == PKT_TR_CLIENT;
        }
        if (!s_tracer_hop_lim) packets = s_tr->packets;
        else {
            int cap = s_tracer_hop_lim > 6 ? 6 : (int)s_tracer_hop_lim;
            for (int h = 1; h <= cap; ++h) packets += s_tr->packets_hops[h];
        }
        int k = snprintf(line, sizeof(line), "%d repeater%s, %d sender%s, %d packet%s / 20 min",
                         routers, routers == 1 ? "" : "s",
                         clients, clients == 1 ? "" : "s",
                         packets, packets == 1 ? "" : "s");
        if (s_tracer_hop_lim && k < (int)sizeof(line)) {
            int cap = s_tracer_hop_lim > 6 ? 6 : (int)s_tracer_hop_lim;
            k += snprintf(line + k, sizeof(line) - k, ", <=%d hops", cap);
        }
        if (k < (int)sizeof(line))
            snprintf(line + k, sizeof(line) - k, ".  Tap a node for details.");
    }
    lv_label_set_text(s_tracer_info, line);
}


/* Credit stays visible whenever tiles are shown (Map, Activity map, idle/live). Hidden only in the Activity graph. */
static void attr_raise(void)
{
    if (!s_map_attr_lbl) return;
    bool show = !(s_tracer_on && s_tracer_graph);
    if (show) {
        lv_obj_remove_flag(s_map_attr_lbl, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_map_attr_lbl);
    } else {
        lv_obj_add_flag(s_map_attr_lbl, LV_OBJ_FLAG_HIDDEN);
    }
}

static void tracer_fabs(bool map_chrome)
{
    auto vis = [](lv_obj_t* o, bool on) {
        if (!o) return;
        if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    };
    vis(s_zin, map_chrome);
    vis(s_zout, map_chrome);
    vis(s_zoom_lbl, map_chrome);
    vis(s_me_btn, map_chrome);
    vis(s_rf_btn, map_chrome);
    vis(s_zzz_btn, map_chrome);
    vis(s_act_btn, map_chrome);
    vis(s_dl_btn, map_chrome);
    attr_raise();
    /* Keep the hide-uncertain button on Map and Flow, and on a message route. */
    vis(s_uncert_btn, !s_saver_on && (s_tracer_on || s_route_on));
    follow_style();
    if (!map_chrome && s_nomap) lv_obj_add_flag(s_nomap, LV_OBJ_FLAG_HIDDEN);
}

static void tracer_bar_show(bool on)
{
    if (!s_tracer_bar) return;
    if (on) {
        lv_obj_remove_flag(s_tracer_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_tracer_bar);
        tracer_info_set();
    } else {
        lv_obj_add_flag(s_tracer_bar, LV_OBJ_FLAG_HIDDEN);
    }
}

static void tracer_layout_graph(void)
{
    constexpr int MAX_COLS = 6;
    bool present[256] = {};
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        if (tracer_shown(&s_tr->nodes[i]) && s_tr->nodes[i].hops_from_me) present[s_tr->nodes[i].hops_from_me] = true;
    }
    uint8_t col_of[256] = {};
    int cols = 0;
    for (int h = 1; h < 256; ++h) {
        if (!present[h]) continue;
        if (cols < MAX_COLS) cols++;
        col_of[h] = (uint8_t)cols; /* deeper than the last column: in the last one */
    }
    const int right = s_w - 36, left = 36;
    const float col_w = cols ? (float)(right - left) / cols : 0;
    int per[MAX_COLS + 1] = {}, seen[MAX_COLS + 1] = {};
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        if (tracer_shown(&s_tr->nodes[i])) per[col_of[s_tr->nodes[i].hops_from_me]]++;
    }
    const int top = 110, bottom = s_h - 56;
    bool placed[PKT_TR_MAX_NODES] = {};
    for (int pass = 0; pass < PKT_TR_MAX_NODES; ++pass) {
        int next = -1;
        for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
            if (!tracer_shown(&s_tr->nodes[i]) || placed[i]) continue;
            if (next < 0 || s_tr->nodes[i].order < s_tr->nodes[next].order) next = i;
        }
        if (next < 0) break;
        const int col = col_of[s_tr->nodes[next].hops_from_me];
        const int n = per[col], k = seen[col]++;
        s_tr_x[next] = (int16_t)(right - col * col_w);
        s_tr_y[next] = (int16_t)(n <= 1 ? (top + bottom) / 2 : top + (bottom - top) * k / (n - 1));
        placed[next] = true;
    }
}

static void tracer_layout_map(void)
{
    double left = s_cx - s_w / 2.0, top = s_cy - s_h / 2.0;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        const pkt_tr_node_t* n = &s_tr->nodes[i];
        if (!tracer_shown(n) || !n->has_pos) continue;
        s_tr_x[i] = (int16_t)lround(lon2x(n->lon_e6 / 1e6, s_z) - left);
        s_tr_y[i] = (int16_t)lround(lat2y(n->lat_e6 / 1e6, s_z) - top);
    }
    int unplaced = 0;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        if (!tracer_shown(&s_tr->nodes[i]) || s_tr_x[i] != INT16_MIN) continue;
        long sx = 0, sy = 0;
        int c = 0;
        for (int l = 0; l < PKT_TR_MAX_LINKS; ++l) {
            const pkt_tr_link_t* L = &s_tr->links[l];
            if (!L->used || (L->a != i && L->b != i)) continue;
            int o = L->a == i ? L->b : L->a;
            if (s_tr_x[o] == INT16_MIN) continue;
            sx += s_tr_x[o];
            sy += s_tr_y[o];
            c++;
        }
        if (c) {
            bool me = s_tr->nodes[i].kind == PKT_TR_ME;
            s_tr_x[i] = (int16_t)(sx / c + (me ? 0 : 12));
            s_tr_y[i] = (int16_t)(sy / c + (me ? 24 : -10));
        } else {
            s_tr_x[i] = (int16_t)(24 + (unplaced % 16) * 28);
            s_tr_y[i] = (int16_t)(s_h - 48);
            unplaced++;
        }
    }
}

static void fit_tracer(void)
{
    if (!s_tr) { s_tracer_fit = false; return; }
    int nplace = 0;
    double minla = 90, maxla = -90, minlo = 180, maxlo = -180;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        const pkt_tr_node_t* n = &s_tr->nodes[i];
        if (!tracer_shown(n) || !n->has_pos) continue;
        double la = n->lat_e6 / 1e6, lo = n->lon_e6 / 1e6;
        if (la < minla) minla = la;
        if (la > maxla) maxla = la;
        if (lo < minlo) minlo = lo;
        if (lo > maxlo) maxlo = lo;
        nplace++;
    }
    if (!nplace) return; /* keep s_tracer_fit so we fit when a position arrives */
    int zmin = s_big ? ZMIN + 1 : ZMIN;
    int zmax = s_big ? ZMAX_BIG : ZMAX;
    int vw = s_w > 0 ? s_w : M_SCREEN_W;
    int vh = s_h > 0 ? s_h : M_SCREEN_H;
    const int pad = 120;
    if (nplace < 2) {
        s_z = 13;
        if (s_z < zmin) s_z = zmin;
        if (s_z > zmax) s_z = zmax;
    } else {
        int best = zmin;
        for (int z = zmax; z >= zmin; --z) {
            double x0 = lon2x(minlo, z), x1 = lon2x(maxlo, z);
            double y0 = lat2y(maxla, z), y1 = lat2y(minla, z);
            if ((x1 - x0) + 2 * pad <= vw && (y1 - y0) + 2 * pad <= vh) { best = z; break; }
        }
        s_z = best;
    }
    if (s_z < zmin) s_z = zmin;
    if (s_z > zmax) s_z = zmax;
    if (s_zoom_lbl) {
        char b[16];
        snprintf(b, sizeof(b), "z%d", s_z);
        lv_label_set_text(s_zoom_lbl, b);
    }
    s_cx = (lon2x(minlo, s_z) + lon2x(maxlo, s_z)) / 2.0;
    s_cy = (lat2y(maxla, s_z) + lat2y(minla, s_z)) / 2.0;
    clamp_center();
    s_centered = true;
    s_tracer_fit = false;
}

static bool tracer_has_link(int a, int b)
{
    if (!s_tr) return false;
    for (int l = 0; l < PKT_TR_MAX_LINKS; ++l) {
        const pkt_tr_link_t* L = &s_tr->links[l];
        if (L->used && ((L->a == a && L->b == b) || (L->a == b && L->b == a)))
            return true;
    }
    return false;
}

/* When uncertain hops are hidden, join the two certain ends of a hidden
 * chain with a dashed segment so the path does not look broken. A hidden
 * node (or component) with more than two certain neighbours is left
 * un-bridged, so a busy repeater does not sprout a fan of dashes. */
static void tracer_draw_hidden_bridges(lv_layer_t* layer)
{
    if (!s_hide_uncertain || !s_tr || !layer) return;
    bool seen[PKT_TR_MAX_NODES];
    memset(seen, 0, sizeof(seen));
    int stack[PKT_TR_MAX_NODES];
    for (int start = 0; start < PKT_TR_MAX_NODES; ++start) {
        if (!s_tr->nodes[start].used || seen[start] || !tracer_node_uncertain(&s_tr->nodes[start]))
            continue;
        int sp = 0, ends[2], nend = 0;
        stack[sp++] = start;
        seen[start] = true;
        while (sp) {
            int h = stack[--sp];
            for (int l = 0; l < PKT_TR_MAX_LINKS; ++l) {
                const pkt_tr_link_t* L = &s_tr->links[l];
                if (!L->used) continue;
                int other = (L->a == h) ? L->b : (L->b == h) ? L->a : -1;
                if (other < 0 || other >= PKT_TR_MAX_NODES || !s_tr->nodes[other].used) continue;
                if (tracer_node_uncertain(&s_tr->nodes[other])) {
                    if (!seen[other]) {
                        seen[other] = true;
                        stack[sp++] = other;
                    }
                } else if (s_tr_x[other] != INT16_MIN) {
                    if (nend == 0) ends[nend++] = other;
                    else if (nend == 1 && ends[0] != other) ends[nend++] = other;
                    else if (nend >= 2 && ends[0] != other && ends[1] != other) nend = 3;
                }
            }
        }
        if (nend != 2 || tracer_has_link(ends[0], ends[1])) continue;
        if (s_tr_x[ends[0]] == INT16_MIN || s_tr_x[ends[1]] == INT16_MIN) continue;
        lv_draw_line_dsc_t dsc;
        lv_draw_line_dsc_init(&dsc);
        dsc.width = 4;
        dsc.round_start = 1;
        dsc.round_end = 1;
        dsc.dash_width = 12;
        dsc.dash_gap = 10;
        dsc.color = lv_color_hex(C_DIM);
        dsc.p1.x = (lv_value_precise_t)s_tr_x[ends[0]];
        dsc.p1.y = (lv_value_precise_t)s_tr_y[ends[0]];
        dsc.p2.x = (lv_value_precise_t)s_tr_x[ends[1]];
        dsc.p2.y = (lv_value_precise_t)s_tr_y[ends[1]];
        lv_draw_line(layer, &dsc);
    }
}

static void tracer_draw_cb(lv_event_t* e)
{
    if (s_saver_on || !s_tracer_on || !s_tr) return;
    if (lv_event_get_code(e) != LV_EVENT_DRAW_POST) return;
    lv_layer_t* layer = lv_event_get_layer(e);
    if (!layer) return;

    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) s_tr_x[i] = s_tr_y[i] = INT16_MIN;
    if (s_tr->me < 0) {
        lv_draw_label_dsc_t ld;
        lv_draw_label_dsc_init(&ld);
        ld.color = lv_color_hex(C_MID);
        ld.font = FONT_BODY;
        ld.align = LV_TEXT_ALIGN_CENTER;
        ld.text = "Waiting for packets...";
        ld.text_local = 1;
        lv_area_t a = { 20, (lv_coord_t)(s_h / 2 - 24), (lv_coord_t)(s_w - 20), (lv_coord_t)(s_h / 2 + 24) };
        lv_draw_label(layer, &ld, &a);
        return;
    }
    if (s_tracer_graph) tracer_layout_graph();
    else tracer_layout_map();

    uint8_t by_use[PKT_TR_MAX_NODES];
    int nuse = 0;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i)
        if (s_tr->nodes[i].used) by_use[nuse++] = (uint8_t)i;
    for (int i = 1; i < nuse; ++i) {
        for (int j = i; j > 0; --j) {
            int a = by_use[j], b = by_use[j - 1];
            if (s_tr->nodes[a].usage > s_tr->nodes[b].usage ||
                (s_tr->nodes[a].usage == s_tr->nodes[b].usage && s_tr->nodes[a].order < s_tr->nodes[b].order)) {
                by_use[j] = (uint8_t)b;
                by_use[j - 1] = (uint8_t)a;
            } else break;
        }
    }

    for (int l = 0; l < PKT_TR_MAX_LINKS; ++l) {
        const pkt_tr_link_t* L = &s_tr->links[l];
        if (!L->used || s_tr_x[L->a] == INT16_MIN || s_tr_x[L->b] == INT16_MIN) continue;
        int u = L->usage;
        lv_draw_line_dsc_t dsc;
        lv_draw_line_dsc_init(&dsc);
        dsc.width = u * 3 >= PKT_TR_BUSY ? 6 : 4;
        dsc.round_start = 1;
        dsc.round_end = 1;
        dsc.color = lv_color_hex(pkt_tracer_heat(u));
        dsc.p1.x = (lv_value_precise_t)s_tr_x[L->a];
        dsc.p1.y = (lv_value_precise_t)s_tr_y[L->a];
        dsc.p2.x = (lv_value_precise_t)s_tr_x[L->b];
        dsc.p2.y = (lv_value_precise_t)s_tr_y[L->b];
        lv_draw_line(layer, &dsc);
    }
    tracer_draw_hidden_bridges(layer);

    for (int k = nuse - 1; k >= 0; --k) {
        int i = by_use[k];
        const pkt_tr_node_t* n = &s_tr->nodes[i];
        int x = s_tr_x[i], y = s_tr_y[i];
        if (x == INT16_MIN) continue;
        uint32_t col = pkt_tracer_heat(n->usage);
        int r = n->kind == PKT_TR_ME ? 16 : (n->kind == PKT_TR_ROUTER ? 12 : 11);
        lv_draw_rect_dsc_t rd;
        lv_draw_rect_dsc_init(&rd);
        rd.bg_opa = LV_OPA_COVER;
        rd.border_width = 0;
        if (n->kind == PKT_TR_ME) {
            rd.bg_color = lv_color_hex(C_BG);
            rd.radius = LV_RADIUS_CIRCLE;
            lv_area_t a = { (lv_coord_t)(x - r), (lv_coord_t)(y - r), (lv_coord_t)(x + r), (lv_coord_t)(y + r) };
            lv_draw_rect(layer, &rd, &a);
            rd.bg_color = lv_color_hex(C_BLUE);
            int r2 = r - 5;
            lv_area_t b = { (lv_coord_t)(x - r2), (lv_coord_t)(y - r2), (lv_coord_t)(x + r2), (lv_coord_t)(y + r2) };
            lv_draw_rect(layer, &rd, &b);
        } else if (n->kind == PKT_TR_ROUTER) {
            rd.radius = 3;
            if (n->lookup == PKT_TR_AMBIGUOUS) {
                rd.bg_color = lv_color_hex(C_BG);
                rd.border_width = 3;
                rd.border_color = lv_color_hex(col);
                rd.border_opa = LV_OPA_COVER;
            } else {
                rd.bg_color = lv_color_hex(col);
            }
            lv_area_t a = { (lv_coord_t)(x - r), (lv_coord_t)(y - r), (lv_coord_t)(x + r), (lv_coord_t)(y + r) };
            lv_draw_rect(layer, &rd, &a);
        } else {
            rd.bg_color = lv_color_hex(col);
            rd.radius = LV_RADIUS_CIRCLE;
            lv_area_t a = { (lv_coord_t)(x - r), (lv_coord_t)(y - r), (lv_coord_t)(x + r), (lv_coord_t)(y + r) };
            lv_draw_rect(layer, &rd, &a);
        }
        if (i == s_tracer_sel) {
            lv_draw_rect_dsc_t ring;
            lv_draw_rect_dsc_init(&ring);
            ring.bg_opa = LV_OPA_TRANSP;
            ring.border_width = 3;
            ring.border_color = lv_color_hex(C_INK);
            ring.border_opa = LV_OPA_COVER;
            ring.radius = LV_RADIUS_CIRCLE;
            int rr = r + 7;
            lv_area_t a = { (lv_coord_t)(x - rr), (lv_coord_t)(y - rr), (lv_coord_t)(x + rr), (lv_coord_t)(y + rr) };
            lv_draw_rect(layer, &ring, &a);
        }
        if (k < 4 || i == s_tracer_sel || n->kind == PKT_TR_ME) {
            char text[40];
            tracer_node_label(n, text, sizeof(text));
            lv_point_t sz;
            lv_text_get_size(&sz, text, FONT_SMALL, 0, 0, 160, LV_TEXT_FLAG_NONE);
            int tw = sz.x + 10, th = sz.y + 4;
            if (tw < 12) tw = 12;
            lv_draw_rect_dsc_t pd;
            lv_draw_rect_dsc_init(&pd);
            pd.bg_color = lv_color_hex(MAP_LBL_PILL);
            pd.bg_opa = LV_OPA_90;
            pd.radius = 5;
            pd.border_width = 0;
            lv_area_t pa = { (lv_coord_t)(x - tw / 2), (lv_coord_t)(y + r + 2),
                             (lv_coord_t)(x - tw / 2 + tw), (lv_coord_t)(y + r + 2 + th) };
            lv_draw_rect(layer, &pd, &pa);
            lv_draw_label_dsc_t ld;
            lv_draw_label_dsc_init(&ld);
            ld.color = lv_color_hex(MAP_LBL_INK);
            ld.font = FONT_SMALL;
            ld.align = LV_TEXT_ALIGN_CENTER;
            ld.text = text;
            ld.text_local = 1;
            lv_area_t ta = { (lv_coord_t)(x - 80), (lv_coord_t)(y + r + 2), (lv_coord_t)(x + 80), (lv_coord_t)(y + r + 2 + th) };
            lv_draw_label(layer, &ld, &ta);
        }
    }

    /* Colour key: quiet (green) to busy (red) over 20 minutes. */
    const int ky = s_h - 22, kx = 16;
    for (int i = 0; i < 48; ++i) {
        lv_draw_rect_dsc_t rd;
        lv_draw_rect_dsc_init(&rd);
        rd.bg_opa = LV_OPA_COVER;
        rd.bg_color = lv_color_hex(pkt_tracer_heat(i * PKT_TR_BUSY / 47));
        rd.radius = 0;
        rd.border_width = 0;
        lv_area_t a = { (lv_coord_t)(kx + i * 4), (lv_coord_t)ky, (lv_coord_t)(kx + i * 4 + 4), (lv_coord_t)(ky + 8) };
        lv_draw_rect(layer, &rd, &a);
    }
    lv_draw_label_dsc_t ld;
    lv_draw_label_dsc_init(&ld);
    ld.color = lv_color_hex(C_MID);
    ld.font = FONT_SMALL;
    ld.text = s_tracer_graph ? "quiet..busy 20 min    hops to you ->" : "quiet..busy 20 min";
    ld.text_local = 1;
    lv_area_t ta = { (lv_coord_t)(kx + 200), (lv_coord_t)(ky - 8), (lv_coord_t)(s_w - 16), (lv_coord_t)(ky + 14) };
    lv_draw_label(layer, &ld, &ta);
}

static void tracer_press_cb(lv_event_t*)
{
    lv_indev_t* in = lv_indev_active();
    if (in) lv_indev_get_point(in, &s_tr_press);
}

static void tracer_click_cb(lv_event_t*)
{
    if (!s_tracer_on || !s_tr || !s_tiles) return;
    lv_indev_t* in = lv_indev_active();
    if (!in) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    int adx = p.x - s_tr_press.x, ady = p.y - s_tr_press.y;
    if (adx < 0) adx = -adx;
    if (ady < 0) ady = -ady;
    if (adx + ady > 18) return;
    lv_area_t a;
    lv_obj_get_coords(s_tiles, &a);
    int x = p.x - a.x1, y = p.y - a.y1;
    int best = -1, bd = 36 * 36;
    for (int i = 0; i < PKT_TR_MAX_NODES; ++i) {
        if (!tracer_shown(&s_tr->nodes[i]) || s_tr_x[i] == INT16_MIN) continue;
        int dx = s_tr_x[i] - x, dy = s_tr_y[i] - y;
        int d = dx * dx + dy * dy;
        if (d < bd) { bd = d; best = i; }
    }
    s_tracer_sel = (best >= 0 && best == s_tracer_sel) ? -1 : best;
    tracer_info_set();
    lv_obj_invalidate(s_tiles);
}

static void tracer_bar_build(lv_obj_t* parent)
{
    s_tracer_bar = lv_obj_create(parent);
    lv_obj_set_size(s_tracer_bar, LV_PCT(70), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(s_tracer_bar, 14, 0);
    lv_obj_set_style_pad_ver(s_tracer_bar, 10, 0);
    lv_obj_set_style_bg_color(s_tracer_bar, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_tracer_bar, LV_OPA_90, 0);
    lv_obj_set_style_radius(s_tracer_bar, 16, 0);
    lv_obj_set_style_border_width(s_tracer_bar, 0, 0);
    lv_obj_set_style_shadow_width(s_tracer_bar, 10, 0);
    lv_obj_set_style_shadow_opa(s_tracer_bar, LV_OPA_30, 0);
    lv_obj_align(s_tracer_bar, LV_ALIGN_TOP_LEFT, 16, 16);
    lv_obj_remove_flag(s_tracer_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_tracer_bar, LV_OBJ_FLAG_CLICKABLE);
    s_tracer_info = lv_label_create(s_tracer_bar);
    lv_obj_set_width(s_tracer_info, LV_PCT(100));
    lv_label_set_long_mode(s_tracer_info, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_tracer_info, FONT_SMALL, 0);
    lv_obj_set_style_text_color(s_tracer_info, lv_color_hex(C_INK), 0);
    lv_label_set_text(s_tracer_info, "Activity");
    lv_obj_add_flag(s_tracer_bar, LV_OBJ_FLAG_HIDDEN);
}

void map_set_tracer(bool on)
{
    pkt_tracer_init();
    if (on) {
        if (!s_tr) s_tr = (pkt_tr_snap_t*)heap_caps_calloc(1, sizeof(pkt_tr_snap_t), MALLOC_CAP_SPIRAM);
        if (s_tr) s_tr->me = -1;
        map_clear_route();
        hide_pop();
        s_tracer_on = true;
        s_tracer_fit = true;
        s_tracer_sel = -1;
        s_tr_seen = 0;
        pkt_tracer_snapshot(s_tr);
        if (s_snap) tracer_patch_me(s_snap);
        tracer_fabs(!s_tracer_graph);
        tracer_bar_show(true);
        if (!s_tracer_graph) fit_tracer();
        layout();
        if (s_tiles) lv_obj_invalidate(s_tiles);
    } else if (s_tracer_on) {
        s_tracer_on = false;
        s_tracer_fit = false;
        s_tracer_sel = -1;
        tracer_bar_show(false);
        tracer_fabs(true);
        if (s_tiles) lv_obj_invalidate(s_tiles);
        if (s_visible) layout();
    }
}

bool map_has_tracer(void) { return s_tracer_on; }

void map_set_tracer_graph(bool graph)
{
    if (s_tracer_graph == graph) return;
    s_tracer_graph = graph;
    if (!s_tracer_on) return;
    if (!graph) s_tracer_fit = true;
    tracer_fabs(!graph);
    if (!graph) fit_tracer();
    layout();
    tracer_info_set();
    if (s_tiles) lv_obj_invalidate(s_tiles);
}

bool map_tracer_graph(void) { return s_tracer_graph; }

int map_tracer_hop_limit(void) { return (int)s_tracer_hop_lim; }

bool map_hide_uncertain(void) { return s_hide_uncertain; }

void map_toggle_hide_uncertain(void)
{
    s_hide_uncertain = !s_hide_uncertain;
    ESP_LOGI(TAG, "hide interpolated unknowns %s", s_hide_uncertain ? "on" : "off");
    if (s_tracer_sel >= 0 && s_tr && !tracer_shown(&s_tr->nodes[s_tracer_sel]))
        s_tracer_sel = -1;
    if (s_tracer_on) tracer_info_set();
    if (s_uncert_btn) lv_obj_invalidate(s_uncert_btn);
    if (s_saver_on) {
        fit_saver(0, 0);
        if (s_visible) layout();
        else if (s_tiles) lv_obj_invalidate(s_tiles);
        return;
    }
    if (s_route_on && !s_tracer_on) {
        fit_route();
        if (s_visible) layout();
        else if (s_tiles) lv_obj_invalidate(s_tiles);
        return;
    }
    if (s_visible) layout();
    else if (s_tiles) lv_obj_invalidate(s_tiles);
}

void map_hide_uncertain_draw(lv_event_t* e)
{
    if (lv_event_get_code(e) != LV_EVENT_DRAW_POST) return;
    lv_obj_t* obj = (lv_obj_t*)lv_event_get_target(e);
    lv_layer_t* layer = lv_event_get_layer(e);
    if (!obj || !layer) return;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    int cx = (a.x1 + a.x2) / 2;
    int cy = (a.y1 + a.y2) / 2;
    int side = a.x2 - a.x1;
    if (a.y2 - a.y1 < side) side = a.y2 - a.y1;
    int r = side / 2 - (side > 50 ? 10 : 6);
    if (r < 10) r = 10;
    const bool on = s_hide_uncertain;
    const uint32_t red = 0xDC2626;
    const uint32_t mute = 0x9CA3AF;
    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_opa = LV_OPA_COVER;
    rd.bg_color = lv_color_hex(on ? red : C_BG);
    rd.radius = LV_RADIUS_CIRCLE;
    rd.border_width = on ? 0 : 3;
    rd.border_color = lv_color_hex(mute);
    rd.border_opa = on ? LV_OPA_TRANSP : LV_OPA_COVER;
    lv_area_t circ = { (lv_coord_t)(cx - r), (lv_coord_t)(cy - r),
                       (lv_coord_t)(cx + r), (lv_coord_t)(cy + r) };
    lv_draw_rect(layer, &rd, &circ);
    int bh = r / 3;
    if (bh < 5) bh = 5;
    int hw = (r * 5) / 8;
    lv_draw_rect_dsc_t br;
    lv_draw_rect_dsc_init(&br);
    br.bg_opa = LV_OPA_COVER;
    br.bg_color = lv_color_hex(on ? 0xFFFFFFu : mute);
    br.radius = bh / 2;
    br.border_width = 0;
    lv_area_t bar = { (lv_coord_t)(cx - hw), (lv_coord_t)(cy - bh / 2),
                      (lv_coord_t)(cx + hw), (lv_coord_t)(cy + bh / 2) };
    lv_draw_rect(layer, &br, &bar);
    lv_draw_label_dsc_t ld;
    lv_draw_label_dsc_init(&ld);
    ld.color = lv_color_hex(on ? red : 0x4B5563);
    ld.font = r >= 16 ? FONT_ROW : FONT_SMALL;
    ld.align = LV_TEXT_ALIGN_CENTER;
    ld.text = "?";
    ld.text_local = 1;
    lv_area_t ta = { (lv_coord_t)(cx - 14), (lv_coord_t)(cy - 12),
                     (lv_coord_t)(cx + 14), (lv_coord_t)(cy + 14) };
    lv_draw_label(layer, &ld, &ta);
}

void map_tracer_cycle_hop_limit(void)
{
    if (s_tracer_hop_lim == 0) s_tracer_hop_lim = 1;
    else if (s_tracer_hop_lim >= 6) s_tracer_hop_lim = 0;
    else s_tracer_hop_lim++;
    if (!s_tracer_on) return;
    if (s_tracer_sel >= 0 && s_tr && !tracer_shown(&s_tr->nodes[s_tracer_sel]))
        s_tracer_sel = -1;
    tracer_info_set();
    if (!s_tracer_graph) {
        s_tracer_fit = true;
        fit_tracer();
    }
    if (s_visible) layout();
    else if (s_tiles) lv_obj_invalidate(s_tiles);
}

void map_tracer_tick(const app_snapshot_t* snap)
{
    pkt_tracer_init();
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    pkt_tracer_advance(now_ms);
    tracer_resolve(snap);
    if (s_saver_on || !s_tracer_on) return;
    uint32_t ver = pkt_tracer_version();
    int64_t now_us = esp_timer_get_time();
    bool due = (now_us - s_tr_redraw_us) > 2000000;
    if (ver == s_tr_seen && !due && !s_tracer_fit) return;
    s_tr_seen = ver;
    s_tr_redraw_us = now_us;
    if (s_tr) {
        pkt_tracer_snapshot(s_tr);
        tracer_patch_me(snap ? snap : s_snap);
        if (s_tracer_sel >= 0 && (s_tracer_sel >= PKT_TR_MAX_NODES || !tracer_shown(&s_tr->nodes[s_tracer_sel])))
            s_tracer_sel = -1;
    }
    if (s_tracer_fit && !s_tracer_graph) {
        fit_tracer();
        if (s_visible) layout();
    }
    tracer_info_set();
    if (s_tiles) lv_obj_invalidate(s_tiles);
}



bool map_saver_on(void) { return s_saver_on; }

void map_saver_enter(void)
{
    if (s_saver_on) return;
    s_saver_on = true;
    s_saver_z_off = 0;
    s_saver_z_fit = 0;
    s_saver_orig_on = false;
    s_saver_has_orig = false;
    s_saver_orig_fallback = false;
    s_saver_sender_ci = -1;
    s_sv_route_on = s_route_on;
    s_sv_route_fit = s_route_fit;
    s_sv_route = s_route;
    s_sv_list_cb = s_route_list_cb;
    s_sv_cx = s_cx;
    s_sv_cy = s_cy;
    s_sv_z = s_z;
    s_sv_centered = s_centered;
    s_saver_ci = -2;
    hide_pop();
    route_bar_show(false);
    if (s_tracer_bar) lv_obj_add_flag(s_tracer_bar, LV_OBJ_FLAG_HIDDEN);
    tracer_fabs(false);
    if (s_uncert_btn) lv_obj_add_flag(s_uncert_btn, LV_OBJ_FLAG_HIDDEN);
    if (s_nomap) {
        if (tiles_drawable()) lv_obj_add_flag(s_nomap, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(s_nomap, LV_OBJ_FLAG_HIDDEN);
    }
    place_markers();
    if (s_tiles) lv_obj_invalidate(s_tiles);
}

void map_saver_leave(void)
{
    if (!s_saver_on) return;
    s_saver_on = false;
    s_saver_ci = -2;
    s_saver_orig_on = false;
    s_saver_has_orig = false;
    s_saver_z_off = 0;
    s_saver_z_fit = 0;
    s_cx = s_sv_cx;
    s_cy = s_sv_cy;
    s_z = s_sv_z;
    s_centered = s_sv_centered;
    s_route = s_sv_route;
    s_route_on = s_sv_route_on;
    s_route_fit = false;
    s_route_list_cb = s_sv_list_cb;
    if (s_zoom_lbl) {
        char b[16];
        snprintf(b, sizeof(b), "z%d", s_z);
        lv_label_set_text(s_zoom_lbl, b);
    }
    if (s_tracer_on) {
        route_bar_show(false);
        tracer_bar_show(true);
        tracer_fabs(!s_tracer_graph);
    } else {
        tracer_bar_show(false);
        tracer_fabs(true);
        route_bar_show(s_route_on);
    }
    /* Pins may have been left untouched while Live View was open. */
    rebuild_markers();
    place_markers();
    if (s_visible) layout();
    else if (s_tiles) lv_obj_invalidate(s_tiles);
}


/* Compare only what the overlay paints, so a new message with the same
 * path does not invalidate the tile layer. */
static bool route_vis_eq(const resolved_route_t* a, const resolved_route_t* b)
{
    if (!a || !b) return a == b;
    if (a->count != b->count || a->direct != b->direct || a->have_route != b->have_route)
        return false;
    for (int i = 0; i < a->count; ++i) {
        const route_point_t* p = &a->points[i];
        const route_point_t* q = &b->points[i];
        if (p->state != q->state || p->has_pos != q->has_pos)
            return false;
        if (p->lat_e6 != q->lat_e6 || p->lon_e6 != q->lon_e6)
            return false;
        if (strncmp(p->name, q->name, ROUTE_NAME_LEN) != 0)
            return false;
    }
    return true;
}

/* Invalidate only the on-screen bbox of a route overlay (object coords).
 * Skip if the box would cover more than a third of the map — that would
 * collapse into the same full-screen "blue flash" as lv_obj_invalidate(s_tiles). */
static void saver_invalidate_route(const resolved_route_t* r)
{
    if (!s_tiles || !r || r->count < 1) return;
    double left = s_cx - s_w / 2.0, top = s_cy - s_h / 2.0;
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    bool any = false;
    for (int i = 0; i < r->count; ++i) {
        if (!r->points[i].has_pos) continue;
        int px = (int)(lon2x(r->points[i].lon_e6 / 1e6, s_z) - left);
        int py = (int)(lat2y(r->points[i].lat_e6 / 1e6, s_z) - top);
        int a = px - 36, b = py - 36, c = px + 36, d = py + 36;
        if (!any) { x1 = a; y1 = b; x2 = c; y2 = d; any = true; }
        else {
            if (a < x1) x1 = a;
            if (b < y1) y1 = b;
            if (c > x2) x2 = c;
            if (d > y2) y2 = d;
        }
    }
    if (!any) return;
    int32_t w = s_w > 0 ? s_w : M_SCREEN_W;
    int32_t h = s_h > 0 ? s_h : M_SCREEN_H;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > w) x2 = w;
    if (y2 > h) y2 = h;
    if (x2 <= x1 || y2 <= y1) return;
    /* More than a third of the view: leave the overlay until a real camera change. */
    if ((int)(x2 - x1) * (int)(y2 - y1) > (w * h) / 3) return;
    lv_area_t obj, area;
    lv_obj_get_coords(s_tiles, &obj);
    area.x1 = obj.x1 + x1;
    area.y1 = obj.y1 + y1;
    area.x2 = obj.x1 + x2;
    area.y2 = obj.y1 + y2;
    lv_obj_invalidate_area(s_tiles, &area);
}

void map_saver_show(const resolved_route_t* route, int sender_ci, int reserve_l, int reserve_t, bool refit)
{
    if (!s_saver_on) return;
    bool any = false;
    if (route) {
        for (int i = 0; i < route->count; ++i) {
            if (route->points[i].has_pos) { any = true; break; }
        }
    }
    if (!refit) {
        /* Incremental: update overlay data only. Do not refit, layout, or
         * invalidate the whole tile layer (each of those flashes the map). */
        resolved_route_t old = s_route;
        if (any) {
            if (s_route_on && route_vis_eq(&s_route, route)) return;
            s_route = *route;
            s_route_on = true;
            s_saver_ci = -2;
        } else {
            if (!s_route_on && s_saver_ci == ((sender_ci < 0) ? -1 : sender_ci)) return;
            s_route_on = false;
            memset(&s_route, 0, sizeof(s_route));
            s_saver_ci = sender_ci;
            if (s_saver_ci < 0) s_saver_ci = -1;
        }
        s_saver_sender_ci = sender_ci;
        if (s_route_bar && !lv_obj_has_flag(s_route_bar, LV_OBJ_FLAG_HIDDEN))
            route_bar_show(false);
        if (s_saver_ci != -2) place_markers();
        if (any) {
            saver_invalidate_route(&old);
            saver_invalidate_route(&s_route);
        }
        return;
    }
    /* First open or an explicit refit (zoom reset): one layout + one full
     * overlay paint so the new camera's tiles and route appear together. */
    s_saver_orig_on = false;
    s_saver_z_off = 0;
    if (any) {
        s_route = *route;
        s_route_on = true;
        s_saver_ci = -2; /* route overlay already draws sender, hops and you */
        route_bar_show(false);
    } else {
        s_route_on = false;
        memset(&s_route, 0, sizeof(s_route));
        route_bar_show(false);
        s_saver_ci = sender_ci;
        if (s_saver_ci < 0) s_saver_ci = -1;
    }
    s_route_fit = true;
    s_saver_sender_ci = sender_ci;
    saver_capture_originator(sender_ci);
    if (s_visible) {
        fit_saver(reserve_l, reserve_t);
        layout();
    }
    place_markers();
    if (s_tiles) lv_obj_invalidate(s_tiles);
}

void map_saver_zoom(int delta)
{
    if (!s_saver_on || !delta || s_touch_lock) return;
    double fx = (s_w > 0 ? s_w : M_SCREEN_W) / 2.0;
    double fy = (s_h > 0 ? s_h : M_SCREEN_H) / 2.0;
    set_zoom(s_z + delta, fx, fy);
    if (s_saver_z_fit) s_saver_z_off = s_z - s_saver_z_fit;
    if (s_saver_orig_on && s_saver_has_orig) {
        saver_place_latlon(s_saver_olat, s_saver_olon);
        layout();
    }
}

void map_saver_centre_originator(void)
{
    if (!s_saver_on || s_touch_lock) return;
    /* Re-resolve now: positions may have arrived after the card was first shown. */
    saver_capture_originator(s_saver_sender_ci);
    if (!s_saver_has_orig) {
        ESP_LOGI(TAG, "saver centre: no positioned node on this route");
        return;
    }
    s_saver_orig_on = true;
    saver_place_latlon(s_saver_olat, s_saver_olon);
    s_centered = true;
    layout();
    if (s_saver_orig_fallback)
        ESP_LOGI(TAG, "saver centre fallback to first positioned node (sender has no position)");
    else
        ESP_LOGI(TAG, "saver centre on originator");
}

/* ---------- public ---------- */
static lv_obj_t* fab(lv_obj_t* parent, const char* sym, lv_event_cb_t cb)
{
    lv_obj_t* b = lv_button_create(parent);
    lv_obj_set_size(b, 64, 64);
    lv_obj_set_style_radius(b, 14, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_BG), 0);
    lv_obj_set_style_shadow_width(b, 10, 0);
    lv_obj_set_style_shadow_opa(b, LV_OPA_30, 0);
    lv_obj_t* l = lv_label_create(b);
    lv_label_set_text(l, sym);
    lv_obj_set_style_text_font(l, FONT_TITLE, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(C_INK), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
    return b;
}

void map_init(lv_obj_t* parent, void (*open_chat)(int))
{
    s_open_chat = open_chat;
    s_snap = (app_snapshot_t*)heap_caps_calloc(1, sizeof(app_snapshot_t), MALLOC_CAP_SPIRAM);
    s_req_q = xQueueCreate(40, sizeof(tkey_t));
    s_res_q = xQueueCreate(40, sizeof(result_t));

    s_box = parent;
    lv_obj_set_style_bg_color(s_box, lv_color_hex(C_MAP_BOX), 0);
    lv_obj_set_style_bg_opa(s_box, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_box, LV_OBJ_FLAG_SCROLLABLE);

    s_tiles = lv_obj_create(s_box);
    lv_obj_add_flag(s_tiles, LV_OBJ_FLAG_USER_1); /* map layer: tiles and pins sit outside the view on purpose (layout self-test skips it) */
    lv_obj_remove_style_all(s_tiles);
    /* Opaque fill: a full-layer invalidate used to flash the default theme
     * blue (styles were stripped). C_MAP_BOX matches the map chrome. */
    lv_obj_set_style_bg_color(s_tiles, lv_color_hex(C_MAP_BOX), 0);
    lv_obj_set_style_bg_opa(s_tiles, LV_OPA_COVER, 0);
    lv_obj_set_size(s_tiles, LV_PCT(100), LV_PCT(100));
    lv_obj_remove_flag(s_tiles, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_tiles, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_tiles, drag_cb, LV_EVENT_PRESSING, nullptr);
    lv_obj_add_event_cb(s_tiles, route_draw_cb, LV_EVENT_DRAW_POST, nullptr);
    lv_obj_add_event_cb(s_tiles, tracer_draw_cb, LV_EVENT_DRAW_POST, nullptr);
    lv_obj_add_event_cb(s_tiles, tracer_press_cb, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(s_tiles, tracer_click_cb, LV_EVENT_CLICKED, nullptr);
    for (int i = 0; i < GRID_C * GRID_R; ++i) {
        s_dsc[i].header.magic = LV_IMAGE_HEADER_MAGIC;
        s_dsc[i].header.cf = LV_COLOR_FORMAT_RGB565;
        s_dsc[i].header.w = TILE;
        s_dsc[i].header.h = TILE;
        s_dsc[i].header.stride = TILE * 2;
        s_dsc[i].data_size = TILE_BYTES;
        s_img[i] = lv_image_create(s_tiles);
        lv_obj_add_flag(s_img[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_img[i], LV_OBJ_FLAG_CLICKABLE);
    }

    s_msg = lv_label_create(s_box);
    lv_obj_set_width(s_msg, LV_PCT(90));
    lv_obj_set_style_text_align(s_msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_msg, FONT_ROW, 0);
    lv_obj_set_style_text_color(s_msg, lv_color_hex(C_MID), 0);
    lv_obj_center(s_msg);
    lv_obj_add_flag(s_msg, LV_OBJ_FLAG_HIDDEN);
    s_nomap = lv_label_create(s_box);
    lv_label_set_text(s_nomap, "No map");
    lv_obj_set_style_text_font(s_nomap, FONT_BODY, 0);
    lv_obj_set_style_text_color(s_nomap, lv_color_hex(C_MID), 0);
    lv_obj_set_style_bg_color(s_nomap, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_nomap, LV_OPA_80, 0);
    lv_obj_set_style_radius(s_nomap, 8, 0);
    lv_obj_set_style_pad_hor(s_nomap, 10, 0);
    lv_obj_set_style_pad_ver(s_nomap, 4, 0);
    lv_obj_align(s_nomap, LV_ALIGN_TOP_MID, 0, 16); /* top left holds the tab buttons */
    lv_obj_add_flag(s_nomap, LV_OBJ_FLAG_HIDDEN);

    s_zin = fab(s_box, LV_SYMBOL_PLUS, zin_cb);
    lv_obj_align(s_zin, LV_ALIGN_TOP_RIGHT, -16, 16);
    s_zout = fab(s_box, LV_SYMBOL_MINUS, zout_cb);
    lv_obj_align(s_zout, LV_ALIGN_TOP_RIGHT, -16, 92);
    s_zoom_lbl = lv_label_create(s_box);
    lv_label_set_text(s_zoom_lbl, "z12");
    lv_obj_set_style_text_font(s_zoom_lbl, FONT_SMALL, 0);
    lv_obj_set_style_text_color(s_zoom_lbl, lv_color_hex(C_INK), 0);
    lv_obj_align(s_zoom_lbl, LV_ALIGN_TOP_RIGHT, -34, 162);
    s_me_btn = fab(s_box, LV_SYMBOL_GPS, me_cb);
    lv_obj_align(s_me_btn, LV_ALIGN_BOTTOM_RIGHT, -16, -44);
    s_lead_btn = fab(s_box, "", [](lv_event_t*) {
        if (s_follow_lead) map_set_follow_leader(false);
        else map_set_follow_leader(true);
    });
    if (lv_obj_get_child(s_lead_btn, 0))
        lv_obj_delete(lv_obj_get_child(s_lead_btn, 0));
    lv_obj_add_event_cb(s_lead_btn, map_follow_draw, LV_EVENT_DRAW_POST, nullptr);
    lv_obj_align(s_lead_btn, LV_ALIGN_BOTTOM_RIGHT, -16 - 76 - 76, -44);
    lv_obj_add_flag(s_lead_btn, LV_OBJ_FLAG_HIDDEN);
    s_zzz_btn = fab(s_box, "zzz", [](lv_event_t*) { ui_lazy_discover_tap(); });
    if (lv_obj_get_child(s_zzz_btn, 0))
        lv_obj_set_style_text_font(lv_obj_get_child(s_zzz_btn, 0), FONT_SMALL, 0);
    lv_obj_align(s_zzz_btn, LV_ALIGN_BOTTOM_LEFT, 16, -44);
    ui_lazy_discover_bind(s_zzz_btn);
    s_uncert_btn = fab(s_box, "", [](lv_event_t*) { map_toggle_hide_uncertain(); });
    if (lv_obj_get_child(s_uncert_btn, 0))
        lv_obj_delete(lv_obj_get_child(s_uncert_btn, 0));
    lv_obj_add_event_cb(s_uncert_btn, map_hide_uncertain_draw, LV_EVENT_DRAW_POST, nullptr);
    lv_obj_align(s_uncert_btn, LV_ALIGN_BOTTOM_RIGHT, -16 - 76, -44);
    lv_obj_add_flag(s_uncert_btn, LV_OBJ_FLAG_HIDDEN);
    s_rf_btn = fab(s_box, LV_SYMBOL_REFRESH, refresh_cb);
    lv_obj_align(s_rf_btn, LV_ALIGN_BOTTOM_RIGHT, -16, -120);
    s_act_btn = fab(s_box, LV_SYMBOL_EYE_OPEN, act_cb); /* Activity: flash heard nodes */
    lv_obj_align(s_act_btn, LV_ALIGN_BOTTOM_RIGHT, -16, -196);
    s_dl_btn = fab(s_box, LV_SYMBOL_DOWNLOAD, dl_cb); /* Update maps over Wi-Fi */
    lv_obj_align(s_dl_btn, LV_ALIGN_BOTTOM_RIGHT, -16, -272);
    act_style();

    s_map_attr_lbl = lv_label_create(s_box);
    map_attr_add(s_map_attr_lbl); /* text follows the map source; pill style is applied there */
    lv_obj_align(s_map_attr_lbl, LV_ALIGN_BOTTOM_LEFT, 8, -8);
    attr_raise();

    /* Pin card: compact, bottom centre, sized to its text so the map stays visible. */
    s_pop = lv_obj_create(s_box);
    lv_obj_set_size(s_pop, M_SCREEN_W - 40 < 720 ? M_SCREEN_W - 40 : 720, LV_SIZE_CONTENT);
    lv_obj_align(s_pop, LV_ALIGN_BOTTOM_MID, 0, -16);
    lv_obj_set_style_bg_color(s_pop, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_pop, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_pop, 16, 0);
    lv_obj_set_style_border_width(s_pop, 0, 0);
    lv_obj_set_style_shadow_width(s_pop, 16, 0);
    lv_obj_set_style_shadow_opa(s_pop, LV_OPA_30, 0);
    lv_obj_set_style_pad_all(s_pop, 14, 0);
    lv_obj_set_style_pad_row(s_pop, 4, 0);
    lv_obj_set_flex_flow(s_pop, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(s_pop, LV_OBJ_FLAG_SCROLLABLE);
    s_pop_title = lv_label_create(s_pop);
    lv_obj_set_width(s_pop_title, LV_PCT(100));
    lv_label_set_long_mode(s_pop_title, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s_pop_title, FONT_ROW, 0);
    lv_obj_set_style_text_color(s_pop_title, lv_color_hex(C_INK), 0);
    s_pop_meta = lv_label_create(s_pop);
    lv_obj_set_width(s_pop_meta, LV_PCT(100));
    lv_label_set_long_mode(s_pop_meta, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_pop_meta, FONT_SMALL, 0);
    lv_obj_set_style_text_color(s_pop_meta, lv_color_hex(C_MID), 0);
    lv_obj_t* row = lv_obj_create(s_pop);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_set_style_pad_top(row, 6, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    struct { lv_obj_t** out; const char* t; lv_event_cb_t cb; bool primary; int w; } bs[] = {
        { &s_pop_btn, LV_SYMBOL_ENVELOPE "  Message", pop_chat_cb, true, 220 },
        { &s_pop_more, LV_SYMBOL_LIST "  More", pop_more_cb, false, 170 },
        { nullptr, "Close", pop_close_cb, false, 150 },
    };
    for (auto& d : bs) {
        lv_obj_t* bt = lv_button_create(row);
        lv_obj_set_size(bt, d.w, 56);
        lv_obj_set_style_bg_color(bt, lv_color_hex(d.primary ? C_BLUE : C_SURF), 0);
        lv_obj_set_style_radius(bt, 28, 0);
        lv_obj_set_style_shadow_width(bt, 0, 0);
        lv_obj_t* bl = lv_label_create(bt);
        lv_label_set_text(bl, d.t);
        lv_obj_set_style_text_color(bl, lv_color_hex(d.primary ? 0xFFFFFF : C_INK), 0);
        lv_obj_set_style_text_font(bl, FONT_BODY, 0);
        lv_obj_center(bl);
        lv_obj_add_event_cb(bt, d.cb, LV_EVENT_CLICKED, nullptr);
        if (d.out) *d.out = bt;
    }
    lv_obj_add_flag(s_pop, LV_OBJ_FLAG_HIDDEN);

    /* crosshair + bar for "set my position from the map" */
    s_cross = lv_label_create(s_box);
    lv_label_set_text(s_cross, "+");
    lv_obj_set_style_text_font(s_cross, FONT_TITLE, 0);
    lv_obj_set_style_text_color(s_cross, lv_color_hex(0xC0392B), 0);
    lv_obj_center(s_cross);
    lv_obj_remove_flag(s_cross, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_cross, LV_OBJ_FLAG_HIDDEN);
    s_pick_bar = lv_obj_create(s_box);
    lv_obj_set_size(s_pick_bar, LV_PCT(92), 130);
    lv_obj_align(s_pick_bar, LV_ALIGN_BOTTOM_MID, 0, -40);
    lv_obj_set_style_bg_color(s_pick_bar, lv_color_hex(C_BG), 0);
    lv_obj_set_style_radius(s_pick_bar, 16, 0);
    lv_obj_set_style_border_width(s_pick_bar, 0, 0);
    lv_obj_set_style_shadow_width(s_pick_bar, 16, 0);
    lv_obj_set_style_shadow_opa(s_pick_bar, LV_OPA_30, 0);
    lv_obj_set_style_pad_all(s_pick_bar, 14, 0);
    lv_obj_remove_flag(s_pick_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* pt = lv_label_create(s_pick_bar);
    lv_label_set_text(pt, "Drag the map so the red + is on your spot");
    lv_obj_set_style_text_font(pt, FONT_BODY, 0);
    lv_obj_set_style_text_color(pt, lv_color_hex(C_INK), 0);
    lv_obj_align(pt, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_t* pok = lv_button_create(s_pick_bar);
    lv_obj_set_size(pok, 230, 56);
    lv_obj_set_style_bg_color(pok, lv_color_hex(C_BLUE), 0);
    lv_obj_set_style_radius(pok, 28, 0);
    lv_obj_align(pok, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_t* pokl = lv_label_create(pok);
    lv_label_set_text(pokl, LV_SYMBOL_OK "  Use this spot");
    lv_obj_set_style_text_font(pokl, FONT_BODY, 0);
    lv_obj_center(pokl);
    lv_obj_add_event_cb(pok, pick_ok_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* pc = lv_button_create(s_pick_bar);
    lv_obj_set_size(pc, 140, 56);
    lv_obj_set_style_bg_color(pc, lv_color_hex(C_SURF), 0);
    lv_obj_set_style_radius(pc, 28, 0);
    lv_obj_align(pc, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_t* pcl = lv_label_create(pc);
    lv_label_set_text(pcl, "Cancel");
    lv_obj_set_style_text_color(pcl, lv_color_hex(C_INK), 0);
    lv_obj_set_style_text_font(pcl, FONT_BODY, 0);
    lv_obj_center(pcl);
    lv_obj_add_event_cb(pc, pick_cancel_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(s_pick_bar, LV_OBJ_FLAG_HIDDEN);

    route_bar_build(s_box);
    tracer_bar_build(s_box);
    pkt_tracer_init();

    s_cx = lon2x(HOME_LON, s_z);
    s_cy = lat2y(HOME_LAT, s_z);
    if (xTaskCreatePinnedToCore(worker, "map_tiles", 16384, nullptr, 3, nullptr, 1) != pdPASS)
        ESP_LOGE(TAG, "map tile worker failed to start");
    lv_timer_create(poll_cb, 40, nullptr);
}

bool map_big_labels(void) { return s_big; }

void map_set_big_labels(bool on)
{
    if (on == s_big) return;
    s_big = on; /* tiles of the other mode no longer match (key has big) and age out of the cache */
    s_n_pending = 0;
    if (!on && s_z > ZMAX) set_zoom(ZMAX, s_w / 2.0, s_h / 2.0);
    else if (on && s_z < ZMIN + 1) set_zoom(ZMIN + 1, s_w / 2.0, s_h / 2.0);
    if (s_visible) layout();
}

void map_set_visible(bool on)
{
    bool was = s_visible;
    s_visible = on;
    if (on && s_sd_tried && !s_sd_ok) s_sd_retry = true;
    if (on) {
        lv_obj_update_layout(s_box);
        int w = lv_obj_get_width(s_box), h = lv_obj_get_height(s_box);
        bool same = was && w == s_w && h == s_h;
        if (w > 0) s_w = w;
        if (h > 0) s_h = h;
        if (!same)
            ESP_LOGI("map", "map view %dx%d, tile grid %dx%d = %dx%d px", w, h, GRID_C, GRID_R, GRID_C * TILE, GRID_R * TILE);
        /* A saver view owns the camera. Do not let a chrome refresh re-fit
         * the ordinary route and undo centre-on-originator. */
        if (!s_saver_on) {
            if (s_route_fit) fit_route();
            if (s_tracer_on && s_tracer_fit && !s_tracer_graph) fit_tracer();
        }
        if (!same || !was) layout();
    }
}

void map_update(const app_snapshot_t* snap)
{
    if (!snap || !s_snap) return;
    bool changed = snap->gen != s_snap_gen;
    uint32_t cpg = contact_pos_gen();
    static uint32_t last_cpg = 0;
    bool self_moved = snap->self.tel_gps != s_snap->self.tel_gps
        || snap->self.tel_lat_e6 != s_snap->self.tel_lat_e6
        || snap->self.tel_lon_e6 != s_snap->self.tel_lon_e6
        || snap->self.tel_alt_cm != s_snap->self.tel_alt_cm;
    if (!changed && cpg == last_cpg && !self_moved) return;
    last_cpg = cpg;
    bool had_self = s_snap->self.lat_e6 || s_snap->self.lon_e6;
    if (changed) {
        memcpy(s_snap, snap, sizeof(*s_snap));
        s_snap_gen = snap->gen;
    } else if (self_moved) {
        /* Local / radio GPS jitter: move the Me pin only, no snapshot rebuild. */
        s_snap->self.tel_have = snap->self.tel_have;
        s_snap->self.tel_gps = snap->self.tel_gps;
        s_snap->self.tel_lat_e6 = snap->self.tel_lat_e6;
        s_snap->self.tel_lon_e6 = snap->self.tel_lon_e6;
        s_snap->self.tel_alt_cm = snap->self.tel_alt_cm;
    }
    /* With the radio's GPS on, the "Me" pin follows the live fix, not the advert position. */
    if (s_snap->self.tel_gps && (s_snap->self.tel_lat_e6 || s_snap->self.tel_lon_e6)) {
        s_snap->self.lat_e6 = s_snap->self.tel_lat_e6;
        s_snap->self.lon_e6 = s_snap->self.tel_lon_e6;
    }
    bool has_self = s_snap->self.lat_e6 || s_snap->self.lon_e6;
    if (!s_centered && has_self && !had_self) {
        s_centered = true;
        s_cx = lon2x(s_snap->self.lon_e6 / 1e6, s_z);
        s_cy = lat2y(s_snap->self.lat_e6 / 1e6, s_z);
        clamp_center();
    }
    /* Rebuild pin objects only when the set of people to mark changes.
     * Coordinate jitter (live GPS, telemetry, Find My) used to delete and
     * recreate every pin (120+ objects here). Each delete/create invalidates
     * an area; LVGL collapses more than LV_INV_BUF_SIZE (32) areas into a
     * full-screen redraw — the old "blue flash". Pins are hidden in Live
     * View anyway; the route is a DRAW_POST overlay. */
    static uint32_t last_who = 0, last_pos = 0;
    uint32_t who = 2166136261u ^ s_snap->n_contacts;
    uint32_t pos = 2166136261u ^ cpg;
    for (int i = 0; i < s_snap->n_contacts; ++i) {
        contact_pos_t pp = {};
        bool has = contact_best_pos(s_snap, s_snap->contacts[i].pubkey, &pp) && pp.has;
        who = (who ^ (has ? 1u : 0u) ^ s_snap->contacts[i].type) * 16777619u;
        who = (who ^ (uint32_t)s_snap->contacts[i].pubkey[0]
                  ^ ((uint32_t)s_snap->contacts[i].pubkey[1] << 8)) * 16777619u;
        if (has) {
            pos = (pos ^ (uint32_t)pp.lat_e6) * 16777619u;
            pos = (pos ^ (uint32_t)pp.lon_e6) * 16777619u;
        }
    }
    who = (who ^ (has_self ? 1u : 0u)) * 16777619u;
    pos = (pos ^ (uint32_t)s_snap->self.lat_e6 ^ (uint32_t)s_snap->self.lon_e6) * 16777619u;
    bool who_ch = who != last_who;
    bool pos_ch = pos != last_pos;
    last_who = who;
    last_pos = pos;
    if (s_saver_on) {
        /* Keep existing (hidden) pins. Recreating them on every GPS fix
         * was flashing the map. A sender-only pin still gets a move. */
        if (s_visible && s_saver_ci != -2 && (who_ch || pos_ch)) place_markers();
    } else if (who_ch) {
        rebuild_markers();
        if (s_visible) layout();
    } else {
        /* Names are not part of `who`: a late advert must not recreate every
         * pin (that flashes the map). Patch the label text in place. */
        if (changed) {
            for (int i = 0; i < s_n_marks; ++i) {
                int ci = s_mark_idx[i];
                if (ci < 0) continue;
                if (ci >= s_snap->n_contacts) continue;
                lv_obj_t* l = lv_obj_get_child(s_marks[i], 0);
                if (!l) continue;
                const char* want = s_snap->contacts[ci].name;
                const char* have = lv_label_get_text(l);
                if (!have || strcmp(have, want) != 0) lv_label_set_text(l, want);
            }
        }
        if (pos_ch && s_visible) place_markers();
    }
    if (s_visible && (s_follow_me || s_follow_lead)) map_follow_tick(s_snap);
}

bool map_sd_mounted(void) { return s_sd_mounted; }
bool map_sd_tried(void) { return s_sd_tried; }

void map_focus(double lat, double lon)
{
    if (s_z < 13) {
        s_z = 13;
        if (s_zoom_lbl) lv_label_set_text(s_zoom_lbl, "z13");
    }
    s_cx = lon2x(lon, s_z);
    s_cy = lat2y(lat, s_z);
    clamp_center();
    s_centered = true;
    if (s_visible) layout();
}

/* ---------- shared tile cache for other map views (LVGL thread only) ---------- */
bool map_tiles_ready(void) { return tiles_drawable(); }

void map_tiles_frame(int z)
{
    s_stamp++;
    s_cur_z = z;
}

void map_tiles_release(void)
{
    s_pref_z = -1;
    s_cur_z = s_z;
}

void map_tiles_prefetch(int z) { s_pref_z = z; }

bool map_tile_settled(int z, int32_t x, int32_t y)
{
    if (!tiles_drawable()) return true;
    if (z < 0 || z > 24) return true;
    int n = 1 << z;
    if (x < 0 || y < 0 || x >= n || y >= n) return true;
    tkey_t k = { (int8_t)z, (int8_t)s_big, x, y, s_pv };
    centry_t* e = cache_find(&k);
    if (e) {
        e->used = s_stamp;
        return true; /* pixels, or a miss already stored */
    }
    if (!pending(&k) && s_n_pending < 32 && xQueueSend(s_req_q, &k, 0) == pdTRUE)
        s_pending[s_n_pending++] = k;
    return false;
}

const uint8_t* map_tile(int z, int32_t x, int32_t y)
{
    if (!tiles_drawable()) return nullptr;
    int n = 1 << z;
    if (x < 0 || y < 0 || x >= n || y >= n) return nullptr;
    tkey_t k = { (int8_t)z, (int8_t)s_big, x, y, s_pv }; /* same label style as the Map tab */
    centry_t* e = cache_find(&k);
    if (e) {
        e->used = s_stamp;
        return (!e->missing && e->buf) ? e->buf : nullptr;
    }
    if (!pending(&k) && s_n_pending < 32 && xQueueSend(s_req_q, &k, 0) == pdTRUE) s_pending[s_n_pending++] = k;
    return nullptr;
}

void map_tiles_listen(void (*cb)(void)) { s_tile_listener = cb; }

void map_sd_kick(void)
{
    if (s_sd_tried && !s_sd_ok) s_sd_retry = true;
}

void map_tiles_retry_missing(void)
{
    for (int i = 0; i < CACHE_N; ++i)
        if (s_cache[i].valid && (s_cache[i].missing || s_cache[i].approx)) drop_entry(&s_cache[i]);
}

/* ---------- Wi-Fi map downloads ---------- */
void map_set_download_cb(void (*cb)(void)) { s_dl_cb = cb; }
int map_tile_zoom(int z) { return z - (s_big ? 1 : 0); }
void map_get_bounds(int* tile_z, double* north, double* west, double* south, double* east)
{
    double l = s_cx - s_w / 2.0, r = s_cx + s_w / 2.0, t = s_cy - s_h / 2.0, b = s_cy + s_h / 2.0;
    if (tile_z) *tile_z = s_z - (s_big ? 1 : 0);
    if (north) *north = y2lat(t, s_z);
    if (south) *south = y2lat(b, s_z);
    if (west) *west = x2lon(l, s_z);
    if (east) *east = x2lon(r, s_z);
}
