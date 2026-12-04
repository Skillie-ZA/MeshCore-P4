// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "tile_net.h"
#include "sdkconfig.h"
#include "wifi_mgr.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include <strings.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs.h"

#include "png_selftest.h"

extern "C" unsigned lodepng_decode32(unsigned char** out, unsigned* w, unsigned* h, const unsigned char* in, size_t insize);
bool map_sd_mounted(void); /* map_view.cpp */
static void mem_clear(void);

static const char* TAG = "tiles";

/* OSM rejects a library name or another app's name in the User-Agent (tile policy): name this app and its project URL. */
#define UA        "MeshCore-P4/1.0.1 (+" CONFIG_MCP4_REPO_URL ")"
#define MAX_BYTES (150 * 1024)
#define WANT_N    48
#define FAIL_N    64
#define MIN_GAP_US 500000 /* <= 2 requests per second */
#define OLD_SECS  (30 * 86400)
/* Browse-as-you-go cache (OSM tile usage policy): a tile on the card is used without asking the server for at least
 * 7 days, whatever the server's headers say, longer when Cache-Control max-age / Expires say so (capped at 30 days).
 * Only tiles being looked at are re-fetched once they are older than that; offline, or when the re-fetch fails, the
 * old tile stays in use. */
#define KEEP_MIN_SECS (7 * 86400)
#define KEEP_MAX_SECS (30 * 86400)
#define CLOCK_OK(t)   ((t) > 1700000000)

typedef struct { int8_t z; int32_t x, y; int64_t t; } tref_t;

static SemaphoreHandle_t s_mx;
static TaskHandle_t      s_task;
static QueueHandle_t     s_arr_q;
static tref_t            s_want[WANT_N];
static int               s_n_want;
static tref_t            s_fail[FAIL_N];
static int               s_fail_i;
static volatile bool     s_ondemand = true;
static char              s_url[160];      /* template in use */
static char              s_curl[160];     /* custom template ("" = none saved) */
static char              s_root[48] = "/sdcard/tiles"; /* tile folder of the current source */
static int               s_prov;          /* index into k_prov */
static volatile uint32_t s_prov_gen = 1;
static volatile bool     s_drop_req;      /* the UI changed source: net task drops its connection */
static tile_job_t        s_job;
static volatile bool     s_job_on;
static volatile bool     s_cancel;
static tile_prog_t       s_prog;
static volatile uint32_t s_gen = 1;
static volatile uint32_t s_retry_gen = 1;
static int64_t           s_block_until;
static uint8_t*          s_buf;
static uint32_t          s_len;
static bool              s_over;
static bool              s_hdr_blocked;
static int               s_tls_code;
static int               s_tls_flags;
static int               s_fail_streak;
static bool              s_soft_miss;
static int64_t           s_hdr_ttl;      /* seconds the server allows caching (Cache-Control max-age, else Expires - Date); -1 none */
static time_t            s_hdr_date, s_hdr_exp;

/* OSM's block page is one fixed 6725-byte palette PNG for every z/x/y. */
static const uint8_t OSM_BLOCK_SIG[] = { 0x87, 0x88, 0x88, 0x7c, 0x7c, 0x7c, 0x72, 0x74 };
#define OSM_BLOCK_LEN 6725u

/* The UI can ask for the URL before tile_net_init() has run (Settings during boot): no mutex yet = no lock. */
static void lock(void) { if (s_mx) xSemaphoreTake(s_mx, portMAX_DELAY); }
static void unlock(void) { if (s_mx) xSemaphoreGive(s_mx); }

/* ---------- map sources ----------
 * Only servers whose published terms allow an app like this to show their tiles (with attribution and an
 * identifying User-Agent). Area downloads ("Update maps") are NOT allowed for tile.openstreetmap.org (its usage
 * policy forbids bulk / prefetch downloading) nor for the volunteer / noncommercial servers below: those get tiles
 * of the view being looked at only, which are then kept on the SD card (>= 7 days) for offline use. Area downloads
 * stay available only for a custom tile server URL you set yourself (not an OSM server). */
static const tile_prov_t k_prov[] = {
    { "", "OpenStreetMap", TILE_NET_DEFAULT_URL, "\xC2\xA9 OpenStreetMap contributors", 19, 500, false,
      "Standard OSM map (PNG). Public OSM servers allow viewed tiles only (no area downloads). Tiles are kept on the SD card for at least 7 days and work offline." },
    { "topo", "OpenTopoMap", "https://tile.opentopomap.org/{z}/{x}/{y}.png",
      "\xC2\xA9 OpenStreetMap contributors, SRTM | \xC2\xA9 OpenTopoMap (CC-BY-SA)", 17, 1000, false,
      "Topographic: contours, hill shading (PNG, zoom 17 max). Volunteer server: viewed tiles only, 1 per second." },
    { "cyclosm", "CyclOSM", "https://a.tile-cyclosm.openstreetmap.fr/cyclosm/{z}/{x}/{y}.png",
      "\xC2\xA9 OpenStreetMap contributors | CyclOSM, tiles OSM France", 19, 1000, false,
      "Cycling / outdoor map (PNG). OSM France fair use: viewed tiles only, 1 per second." },
    { "hot", "OSM Humanitarian", "https://a.tile.openstreetmap.fr/hot/{z}/{x}/{y}.png",
      "\xC2\xA9 OpenStreetMap contributors | HOT style, tiles OSM France", 19, 1000, false,
      "Humanitarian style (PNG). OSM France fair use: viewed tiles only, 1 per second." },
    { "custom", "Custom URL", nullptr, "", 19, 500, true,
      "Your own template with {z} {x} {y} (optional {s}), 256 px PNG or JPEG. Area downloads allowed; check that server's policy. Not for OSM servers." },
};
#define N_PROV ((int)(sizeof(k_prov) / sizeof(k_prov[0])))

int tile_net_prov_count(void) { return N_PROV; }
const tile_prov_t* tile_net_prov_info(int i) { return &k_prov[i < 0 || i >= N_PROV ? 0 : i]; }
int tile_net_prov(void) { return s_prov; }
uint32_t tile_net_prov_gen(void) { return s_prov_gen; }
/* Custom URLs that point at the public OSM tile servers get the OSM rule too (no bulk download). */
static bool is_osm_host(const char* u)
{
    return strstr(u, "tile.openstreetmap.org") || strstr(u, "tile.osm.org") || strstr(u, "tile.openstreetmap.de");
}
static bool area_allowed(void)
{
    if (!k_prov[s_prov].area_ok) return false;
    return s_prov != N_PROV - 1 || !is_osm_host(s_curl);
}
bool tile_net_area_ok(void) { return area_allowed(); }
bool tile_net_prov_is_osm(void) { return s_prov == 0 || (s_prov == N_PROV - 1 && is_osm_host(s_curl)); }
void tile_net_root(char* out, int cap) { lock(); snprintf(out, cap, "%s", s_root); unlock(); }
void tile_net_get_custom_url(char* out, int cap) { lock(); snprintf(out, cap, "%s", s_curl); unlock(); }
void tile_net_attrib(char* out, int cap)
{
    if (s_prov != N_PROV - 1) { snprintf(out, cap, "%s", k_prov[s_prov].attrib); return; }
    /* Custom servers typically still use OSM data: show the standard credit. */
    snprintf(out, cap, "Map data \xC2\xA9 OpenStreetMap contributors");
}

static uint32_t url_hash(const char* u)
{
    uint32_t x = 2166136261u;
    for (; *u; ++u) x = (x ^ (uint8_t)*u) * 16777619u;
    return x;
}
/* caller holds the lock (or runs before the task exists) */
static void apply_prov(int i)
{
    s_prov = i;
    if (i == N_PROV - 1) {
        snprintf(s_url, sizeof(s_url), "%s", s_curl);
        snprintf(s_root, sizeof(s_root), "/sdcard/tiles/custom_%08lx", (unsigned long)url_hash(s_curl));
    } else {
        snprintf(s_url, sizeof(s_url), "%s", k_prov[i].url);
        if (k_prov[i].id[0]) snprintf(s_root, sizeof(s_root), "/sdcard/tiles/%s", k_prov[i].id);
        else snprintf(s_root, sizeof(s_root), "/sdcard/tiles");
    }
    s_n_want = 0;
    memset(s_fail, 0, sizeof(s_fail));
}

/* ---------- settings ---------- */
static void load_settings(void)
{
    s_curl[0] = 0;
    int prov = 0;
    nvs_handle_t h;
    if (nvs_open("tiles", NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof(s_curl);
        char u[160];
        bool have_url = nvs_get_str(h, "url", u, &n) == ESP_OK && u[0] && strcmp(u, TILE_NET_DEFAULT_URL) != 0;
        if (have_url) snprintf(s_curl, sizeof(s_curl), "%s", u);
        char id[16];
        n = sizeof(id);
        if (nvs_get_str(h, "pid", id, &n) == ESP_OK) {
            for (int i = 0; i < N_PROV; ++i) if (!strcmp(id, k_prov[i].id[0] ? k_prov[i].id : "osm")) prov = i;
        } else if (have_url) prov = N_PROV - 1; /* older firmware: a custom URL was the source */
        if (prov == N_PROV - 1 && !s_curl[0]) prov = 0;
        uint8_t v = 1;
        if (nvs_get_u8(h, "od", &v) == ESP_OK) s_ondemand = v != 0;
        nvs_close(h);
    }
    apply_prov(prov);
    ESP_LOGI(TAG, "map source %s, tiles in %s", k_prov[prov].name, s_root);
}

static void save_prov(void)
{
    nvs_handle_t h;
    if (nvs_open("tiles", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "pid", k_prov[s_prov].id[0] ? k_prov[s_prov].id : "osm");
    if (s_curl[0]) nvs_set_str(h, "url", s_curl);
    else nvs_erase_key(h, "url");
    nvs_commit(h);
    nvs_close(h);
}

void tile_net_cancel(void);
static void prov_changed(void)
{
    if (s_job_on) tile_net_cancel(); /* an area download for the old source stops */
    s_block_until = 0;               /* a pause belonged to the old server */
    s_drop_req = true;
    s_prov_gen++;
    mem_clear(); /* PSRAM tiles belong to the old source */
    s_retry_gen++;
    s_gen++;
    ESP_LOGI(TAG, "map source now %s (tiles in %s)", k_prov[s_prov].name, s_root);
    if (s_task) xTaskNotifyGive(s_task);
}

bool tile_net_set_prov(int i)
{
    if (i < 0 || i >= N_PROV) return false;
    if (i == N_PROV - 1 && !s_curl[0]) return false;
    lock();
    bool same = i == s_prov;
    if (!same) apply_prov(i);
    unlock();
    if (same) return true;
    save_prov();
    prov_changed();
    if (tile_net_ondemand_forced()) ESP_LOGI(TAG, "%s: no area downloads; tiles load while panning", k_prov[i].name);
    return true;
}

bool tile_net_ondemand(void) { return s_ondemand; }
void tile_net_set_ondemand(bool on)
{
    s_ondemand = on;
    nvs_handle_t h;
    if (nvs_open("tiles", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "od", on ? 1 : 0); nvs_commit(h); nvs_close(h); }
    s_gen++;
}
void tile_net_get_url(char* out, int cap) { lock(); snprintf(out, cap, "%s", s_url); unlock(); }
bool tile_net_set_url(const char* url)
{
    if (!url || !url[0] || !strcmp(url, TILE_NET_DEFAULT_URL)) { return tile_net_set_prov(0); }
    char u[160];
    snprintf(u, sizeof(u), "%s", url);
    if (strncmp(u, "http://", 7) && strncmp(u, "https://", 8)) return false;
    if (!strstr(u, "{z}") || !strstr(u, "{x}") || !strstr(u, "{y}")) return false;
    lock();
    snprintf(s_curl, sizeof(s_curl), "%s", u);
    apply_prov(N_PROV - 1);
    unlock();
    save_prov();
    prov_changed();
    return true;
}
const char* tile_net_host(char* out, int cap)
{
    char u[160];
    tile_net_get_url(u, sizeof(u));
    const char* p = strstr(u, "://");
    p = p ? p + 3 : u;
    int n = 0;
    while (p[n] && p[n] != '/' && n < cap - 1) { out[n] = p[n]; n++; }
    out[n] = 0;
    return out;
}

/* ---------- PNG ---------- */
bool tile_net_png_to_565(const uint8_t* in, uint32_t n, uint8_t* out)
{
    /* LVGL's lodepng returns an lv_draw_buf_t* (RGBA bytes in ->data), not a raw buffer. */
    unsigned char* res = nullptr;
    unsigned w = 0, h = 0;
    unsigned e = lodepng_decode32(&res, &w, &h, in, n);
    lv_draw_buf_t* db = (lv_draw_buf_t*)res;
    if (e || !db) { if (db) lv_draw_buf_destroy(db); return false; }
    if (w != 256 || h != 256 || !db->data) { lv_draw_buf_destroy(db); return false; }
    uint32_t stride = db->header.stride ? db->header.stride : 256 * 4;
    uint16_t* d = (uint16_t*)out;
    for (int y = 0; y < 256; ++y) {
        const uint8_t* s = db->data + (size_t)y * stride;
        for (int x = 0; x < 256; ++x, s += 4) {
            /* transparent pixels over the OSM land colour */
            uint32_t a = s[3], r = s[0], g = s[1], b = s[2];
            if (a != 255) { r = (r * a + 242 * (255 - a)) / 255; g = (g * a + 239 * (255 - a)) / 255; b = (b * a + 233 * (255 - a)) / 255; }
            d[y * 256 + x] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
    }
    lv_draw_buf_destroy(db);
    return true;
}

bool tile_net_is_osm_block(const uint8_t* d, uint32_t n)
{
    /* The live block image is 6725 bytes. Also match a copy a few bytes off that size. */
    return d && n >= 0x58 && n <= 12000 && memcmp(d + 0x50, OSM_BLOCK_SIG, sizeof(OSM_BLOCK_SIG)) == 0;
}

void tile_net_png_selftest(void)
{
    uint8_t* out = (uint8_t*)heap_caps_malloc(256 * 256 * 2, MALLOC_CAP_SPIRAM);
    if (!out) return;
    int64_t t0 = esp_timer_get_time();
    bool ok = tile_net_png_to_565(k_png_selftest, sizeof(k_png_selftest), out);
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    const uint16_t* p = (const uint16_t*)out;
    uint16_t q[4] = { p[64 * 256 + 64], p[64 * 256 + 192], p[192 * 256 + 64], p[192 * 256 + 192] };
    bool good = ok && q[0] == 0xF800 && q[1] == 0x07E0 && q[2] == 0x001F && q[3] == (uint16_t)(((242 >> 3) << 11) | ((239 >> 2) << 5) | (233 >> 3));
    ESP_LOGI(TAG, "PNG tile self-test %s in %d ms (red %04x green %04x blue %04x land %04x)", good ? "OK" : "FAILED", ms, q[0], q[1], q[2], q[3]);
    heap_caps_free(out);
}

/* ---------- queues ---------- */
static bool failed_recently(int z, int32_t x, int32_t y)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < FAIL_N; ++i)
        if (s_fail[i].t && s_fail[i].z == z && s_fail[i].x == x && s_fail[i].y == y && now - s_fail[i].t < 300000000LL) return true;
    return false;
}
static void mark_failed(int z, int32_t x, int32_t y)
{
    s_fail[s_fail_i] = { (int8_t)z, x, y, esp_timer_get_time() };
    s_fail_i = (s_fail_i + 1) % FAIL_N;
}

/* Sources whose policy rules out area downloads (OpenStreetMap, OpenTopoMap, CyclOSM, HOT) can only fill the card
 * tile by tile as the map is viewed, so for them loading while panning is always on; otherwise, with the
 * setting off, nothing would ever download (the Tab5 had it off: maps-2026-11-19-1322 fetched nothing). */
static bool od_eff(void) { return s_ondemand || !area_allowed(); }
bool tile_net_ondemand_forced(void) { return !s_ondemand && !area_allowed(); }

static void tile_path(char* out, int cap, int z, int32_t x, int32_t y, const char* ext);
static bool tile_stale(time_t mt)
{
    time_t now = time(nullptr);
    return CLOCK_OK(now) && now - mt > KEEP_MIN_SECS; /* no clock: cannot tell, keep using the card */
}

/* Decoder: this exact tile was just read from the card. Ask for a fresh copy only if it is past its keep time. */
void tile_net_check_stale(int z, int32_t x, int32_t y)
{
    if (!s_mx || !wifi_mgr_up() || !CLOCK_OK(time(nullptr))) return; /* offline: the card copy is used as is */
    if (z < 0 || z > k_prov[s_prov].zmax) return;
    struct stat st;
    char p[96];
    const char* ext[2] = { "jpg", "png" };
    for (int i = 0; i < 2; ++i) {
        tile_path(p, sizeof(p), z, x, y, ext[i]);
        if (stat(p, &st) == 0 && st.st_size > 0) {
            if (tile_stale(st.st_mtime ? st.st_mtime : 1)) tile_net_want(z, x, y);
            return;
        }
    }
}

void tile_net_want(int z, int32_t x, int32_t y)
{
    if (!s_mx || !od_eff() || !wifi_mgr_up()) return;
    if (z < 0 || z > 19 || x < 0 || y < 0 || x >= (1 << z) || y >= (1 << z)) return;
    int zm = k_prov[s_prov].zmax;
    if (z > zm) { x >>= (z - zm); y >>= (z - zm); z = zm; } /* deeper than the server goes: its last zoom, shown scaled */
    lock();
    bool skip = failed_recently(z, x, y);
    for (int i = 0; i < s_n_want && !skip; ++i)
        if (s_want[i].z == z && s_want[i].x == x && s_want[i].y == y) { s_want[i].t = esp_timer_get_time(); skip = true; }
    if (!skip) {
        if (s_n_want == WANT_N) { memmove(&s_want[0], &s_want[1], sizeof(tref_t) * (WANT_N - 1)); s_n_want--; } /* drop the oldest */
        s_want[s_n_want++] = { (int8_t)z, x, y, esp_timer_get_time() };
    }
    unlock();
    if (!skip && s_task) xTaskNotifyGive(s_task);
}

static bool pop_want(tref_t* out)
{
    lock();
    int64_t now = esp_timer_get_time();
    bool got = false;
    while (s_n_want > 0) {
        tref_t r = s_want[--s_n_want]; /* newest first: what is on screen now */
        if (now - r.t > 90000000LL) continue; /* stale (map moved on long ago) */
        *out = r;
        got = true;
        break;
    }
    unlock();
    return got;
}

bool tile_net_next_arrival(int* z, int32_t* x, int32_t* y)
{
    if (!s_arr_q) return false;
    tref_t r;
    if (xQueueReceive(s_arr_q, &r, 0) != pdTRUE) return false;
    *z = r.z; *x = r.x; *y = r.y;
    return true;
}
uint32_t tile_net_retry_gen(void) { return s_retry_gen; }
uint32_t tile_net_gen(void) { return s_gen; }

/* ---------- no SD card: PSRAM tile cache (this session only) ----------
 * Without a card there is nowhere to keep tiles, but the maps should still fill in over Wi-Fi. Downloaded tiles
 * are kept encoded (PNG/JPEG, typically 15-50 KB each) in PSRAM, tagged with the map source generation. Only tiles
 * the decoder asked for are fetched (the same on-demand path and rate limit), so this stays browse-as-you-go.
 * Least recently used tiles go first when the cache is full; an evicted tile is fetched again only if it is looked
 * at again. */
#define MEM_N      64
#define MEM_BUDGET (3 * 1024 * 1024)
typedef struct {
    int8_t   z;
    int32_t  x, y;
    uint32_t pgen;
    uint8_t* data;
    uint32_t len;
    uint32_t lru;
    bool     png;
} mem_tile_t;
static mem_tile_t s_mem[MEM_N];
static int        s_mem_n;
static uint32_t   s_mem_bytes;
static uint32_t   s_mem_lru;

static int mem_find_locked(int z, int32_t x, int32_t y)
{
    for (int i = 0; i < s_mem_n; ++i)
        if (s_mem[i].pgen == s_prov_gen && s_mem[i].z == z && s_mem[i].x == x && s_mem[i].y == y) return i;
    return -1;
}

static void mem_drop_locked(int i)
{
    heap_caps_free(s_mem[i].data);
    s_mem_bytes -= s_mem[i].len;
    s_mem[i] = s_mem[--s_mem_n];
}

static void mem_clear(void)
{
    lock();
    while (s_mem_n > 0) mem_drop_locked(s_mem_n - 1);
    unlock();
}

static bool mem_store(int z, int32_t x, int32_t y, const uint8_t* d, uint32_t n, bool png)
{
    if (n == 0 || n > MEM_BUDGET) return false;
    uint8_t* buf = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
    if (!buf) { ESP_LOGW(TAG, "no PSRAM for tile z%d %ld/%ld (%lu bytes)", z, (long)x, (long)y, (unsigned long)n); return false; }
    memcpy(buf, d, n);
    lock();
    int i = mem_find_locked(z, x, y);
    if (i >= 0) mem_drop_locked(i);
    while (s_mem_n > 0 && (s_mem_n == MEM_N || s_mem_bytes + n > MEM_BUDGET)) {
        int lru = 0;
        for (int k = 1; k < s_mem_n; ++k) if (s_mem[k].lru < s_mem[lru].lru) lru = k;
        mem_drop_locked(lru);
    }
    s_mem[s_mem_n++] = { (int8_t)z, x, y, s_prov_gen, buf, n, ++s_mem_lru, png };
    int cnt = s_mem_n;
    uint32_t kb = s_mem_bytes = s_mem_bytes + n;
    unlock();
    if (cnt == 1 || (cnt % 20) == 0) ESP_LOGI(TAG, "no SD card: tile z%d %ld/%ld kept in PSRAM (%d tiles, %lu KB)", z, (long)x, (long)y, cnt, (unsigned long)(kb / 1024));
    return true;
}

static bool mem_have(int z, int32_t x, int32_t y)
{
    if (!s_mx) return false;
    lock();
    bool have = mem_find_locked(z, x, y) >= 0;
    unlock();
    return have;
}

uint32_t tile_net_mem_copy(int z, int32_t x, int32_t y, uint8_t* dst, uint32_t cap, bool* png)
{
    if (!s_mx || !dst) return 0;
    uint32_t n = 0;
    lock();
    int i = mem_find_locked(z, x, y);
    if (i >= 0 && s_mem[i].len <= cap) {
        memcpy(dst, s_mem[i].data, s_mem[i].len);
        n = s_mem[i].len;
        if (png) *png = s_mem[i].png;
        s_mem[i].lru = ++s_mem_lru;
    }
    unlock();
    return n;
}

bool tile_net_online_ready(void) { return wifi_mgr_up() || s_mem_n > 0; }

/* ---------- files ---------- */
static void tile_path(char* out, int cap, int z, int32_t x, int32_t y, const char* ext)
{
    char root[48];
    tile_net_root(root, sizeof(root));
    snprintf(out, cap, "%s/%d/%ld/%ld.%s", root, z, (long)x, (long)y, ext);
}

/* First failure wins, so a later tile does not hide the reason. */
static void note_err(const char* msg)
{
    lock();
    if (!s_prog.err[0]) snprintf(s_prog.err, sizeof(s_prog.err), "%s", msg);
    unlock();
}

static void drop_client(void);

/* HTTP 200 plus the block image is not a map. Pause like a 403. */
static int note_block(void)
{
    ESP_LOGW(TAG, "tile server blocked this client; pausing downloads for 10 min");
    s_block_until = esp_timer_get_time() + 600000000LL;
    lock();
    snprintf(s_prog.err, sizeof(s_prog.err), "%s", "Tile server blocked downloads. Set another tile source.");
    if (!s_prog.running) s_prog.finished = true;
    unlock();
    drop_client();
    return -1;
}

static void note_write(int err)
{
    note_err(err == ENOSPC ? "SD card is full" : "Cannot write tiles to the SD card");
}

/* 0 = none, else st_mtime of the file (1 if the clock was unknown).
 * A stored block image is removed so it is not treated as already downloaded. */
static time_t tile_exists(int z, int32_t x, int32_t y)
{
    char p[96];
    struct stat st;
    tile_path(p, sizeof(p), z, x, y, "jpg");
    if (stat(p, &st) == 0 && st.st_size > 0) return st.st_mtime ? st.st_mtime : 1;
    tile_path(p, sizeof(p), z, x, y, "png");
    if (stat(p, &st) == 0 && st.st_size > 0) {
        if (st.st_size >= 6000 && st.st_size <= 8000) {
            FILE* f = fopen(p, "rb");
            uint8_t sig[sizeof(OSM_BLOCK_SIG)];
            bool hit = f && fseek(f, 0x50, SEEK_SET) == 0 && fread(sig, 1, sizeof(sig), f) == sizeof(sig)
                       && memcmp(sig, OSM_BLOCK_SIG, sizeof(sig)) == 0;
            if (f) fclose(f);
            if (hit) { unlink(p); ESP_LOGW(TAG, "removed blocked tile %s", p); return 0; }
        }
        return st.st_mtime ? st.st_mtime : 1;
    }
    if (mem_have(z, x, y)) { /* no SD card: kept in PSRAM this session, so never stale */
        time_t now = time(nullptr);
        return CLOCK_OK(now) ? now : 1;
    }
    return 0;
}

static bool mkdir_ok(const char* p)
{
    if (mkdir(p, 0775) == 0) return true;
    return errno == EEXIST || errno == EISDIR;
}

static void mkdirs(int z, int32_t x)
{
    char p[96], root[48];
    tile_net_root(root, sizeof(root));
    if (!mkdir_ok("/sdcard/tiles")) return;
    if (strcmp(root, "/sdcard/tiles") && !mkdir_ok(root)) return; /* per-source folder, e.g. tiles/topo */
    snprintf(p, sizeof(p), "%s/%d", root, z);
    if (!mkdir_ok(p)) return;
    snprintf(p, sizeof(p), "%s/%d/%ld", root, z, (long)x);
    mkdir_ok(p);
}

static int s_save_n;

static bool save_tile(int z, int32_t x, int32_t y, const uint8_t* d, uint32_t n, bool png)
{
    mkdirs(z, x);
    char tmp[96], dst[96], other[96];
    tile_path(tmp, sizeof(tmp), z, x, y, "tmp");
    tile_path(dst, sizeof(dst), z, x, y, png ? "png" : "jpg");
    tile_path(other, sizeof(other), z, x, y, png ? "jpg" : "png");
    FILE* f = fopen(tmp, "wb");
    if (!f) {
        int err = errno;
        ESP_LOGW(TAG, "cannot write %s (errno %d)", tmp, err);
        note_write(err);
        return false;
    }
    bool bad = fwrite(d, 1, n, f) != n;
    if (!bad) bad = fflush(f) != 0;
    if (!bad) bad = fsync(fileno(f)) != 0;
    int err = errno;
    if (bad) {
        fclose(f);
        unlink(tmp);
        ESP_LOGW(TAG, "short write %s (errno %d)", tmp, err);
        note_write(err);
        return false;
    }
    if (fclose(f) != 0) {
        err = errno;
        unlink(tmp);
        ESP_LOGW(TAG, "close %s failed (errno %d)", tmp, err);
        note_write(err);
        return false;
    }
    unlink(dst);
    unlink(other); /* the decoder prefers .jpg: never leave an older copy of the other kind */
    if (rename(tmp, dst) != 0) {
        err = errno;
        unlink(tmp);
        ESP_LOGW(TAG, "rename %s failed (errno %d)", dst, err);
        note_write(err);
        return false;
    }
    struct stat st;
    int sr = stat(dst, &st);
    if (sr != 0 || st.st_size != (off_t)n) {
        unlink(dst);
        ESP_LOGW(TAG, "saved %s is %ld bytes, expected %lu", dst, sr == 0 ? (long)st.st_size : -1L, (unsigned long)n);
        note_write(sr == 0 ? 0 : errno);
        return false;
    }
    if (++s_save_n == 1 || (s_save_n % 20) == 0) ESP_LOGI(TAG, "saved %s (%lu bytes)", dst, (unsigned long)n);
    return true;
}

/* ---------- HTTP ---------- */
static esp_http_client_handle_t s_cli;
static char s_cli_host[64];

static bool saw_block(void)
{
    return s_hdr_blocked || tile_net_is_osm_block(s_buf, s_len);
}

/* The name is what the strip can show. The log line keeps the full code. */
/* HTTP_EVENT_ERROR passes this. Layout matches esp_tls_last_error in ESP-IDF 5.4. */
struct tls_err_view { esp_err_t last_error; int code; int flags; };
#define TLS_CERT_VERIFY_FAILED  (-0x2700) /* MBEDTLS_ERR_X509_CERT_VERIFY_FAILED */
#define TLS_BADCERT_NOT_TRUSTED 0x08

static void note_transport(esp_err_t e)
{
    if (s_tls_code == TLS_CERT_VERIFY_FAILED || (s_tls_flags & TLS_BADCERT_NOT_TRUSTED)) {
        note_err("Tile server certificate was rejected");
        return;
    }
    if (e == ESP_ERR_NO_MEM) { note_err("Not enough memory to download tiles"); return; }
    if (e == ESP_ERR_HTTP_CONNECT) { note_err("Cannot reach the tile server"); return; }
    if (e == ESP_ERR_TIMEOUT || e == ESP_ERR_HTTP_EAGAIN) { note_err("Tile download timed out"); return; }
    if (e == ESP_ERR_HTTP_FETCH_HEADER || e == ESP_ERR_HTTP_CONNECTION_CLOSED) {
        note_err("Tile server closed the connection");
        return;
    }
    char m[72];
    const char* n = esp_err_to_name(e);
    snprintf(m, sizeof(m), "Tile download failed (%.36s)", n ? n : "?");
    note_err(m);
}

/* Four hard failures in a row means the next tiles will fail too. Pause and let the job end. */
static void note_streak(int rc)
{
    if (rc != 0) { s_fail_streak = 0; return; }
    if (s_soft_miss) return;
    if (++s_fail_streak < 4) return;
    note_err("Tile download failed");
    s_block_until = esp_timer_get_time() + 120000000LL;
}

/* "Thu, 03 Dec 2026 10:42:28 GMT" -> time_t (0 if it does not parse) */
static time_t http_date(const char* v)
{
    struct tm tm = {};
    if (!strptime(v, "%a, %d %b %Y %H:%M:%S", &tm)) return 0;
    int y = tm.tm_year + 1900, m = tm.tm_mon + 1;
    long yy = y - (m <= 2), era = (yy >= 0 ? yy : yy - 399) / 400, yoe = yy - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + tm.tm_mday - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = era * 146097 + doe - 719468;
    return (time_t)(days * 86400L + tm.tm_hour * 3600L + tm.tm_min * 60L + tm.tm_sec);
}

static esp_err_t http_ev(esp_http_client_event_t* e)
{
    if (e->event_id == HTTP_EVENT_ERROR && e->data) {
        tls_err_view* er = (tls_err_view*)e->data;
        s_tls_code = er->code;
        s_tls_flags = er->flags;
    }
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key && e->header_value && e->header_value[0]
        && strcasecmp(e->header_key, "x-blocked") == 0) s_hdr_blocked = true;
    if (e->event_id == HTTP_EVENT_ON_HEADER && e->header_key && e->header_value) {
        if (strcasecmp(e->header_key, "cache-control") == 0) {
            const char* m = strcasestr(e->header_value, "max-age=");
            if (m) s_hdr_ttl = strtoll(m + 8, nullptr, 10);
        } else if (strcasecmp(e->header_key, "expires") == 0) s_hdr_exp = http_date(e->header_value);
        else if (strcasecmp(e->header_key, "date") == 0) s_hdr_date = http_date(e->header_value);
    }
    if (e->event_id == HTTP_EVENT_ON_DATA && e->data_len > 0) {
        if (s_len + (uint32_t)e->data_len > MAX_BYTES) { s_over = true; return ESP_OK; }
        memcpy(s_buf + s_len, e->data, e->data_len);
        s_len += e->data_len;
    }
    return ESP_OK;
}

static void build_url(char* out, int cap, int z, int32_t x, int32_t y)
{
    char t[160];
    tile_net_get_url(t, sizeof(t));
    int k = 0;
    for (const char* p = t; *p && k < cap - 12; ) {
        if (!strncmp(p, "{z}", 3)) { k += snprintf(out + k, cap - k, "%d", z); p += 3; }
        else if (!strncmp(p, "{x}", 3)) { k += snprintf(out + k, cap - k, "%ld", (long)x); p += 3; }
        else if (!strncmp(p, "{y}", 3)) { k += snprintf(out + k, cap - k, "%ld", (long)y); p += 3; }
        else if (!strncmp(p, "{s}", 3)) { out[k++] = "abc"[(x + y) % 3]; p += 3; }
        else out[k++] = *p++;
    }
    out[k] = 0;
}

static void drop_client(void)
{
    if (s_cli) { esp_http_client_cleanup(s_cli); s_cli = nullptr; }
    s_cli_host[0] = 0;
}

/* 1 ok (saved), 0 failed (skip tile), -1 server refused (stop) */
static int fetch(int z, int32_t x, int32_t y)
{
    static int64_t last;
    s_soft_miss = false;
    uint32_t pgen = s_prov_gen;
    int64_t gap = (int64_t)k_prov[s_prov].gap_ms * 1000; /* per-source rate limit (>= MIN_GAP_US) */
    if (gap < MIN_GAP_US) gap = MIN_GAP_US;
    int64_t now = esp_timer_get_time();
    if (now - last < gap) vTaskDelay(pdMS_TO_TICKS((gap - (now - last)) / 1000 + 1));
    last = esp_timer_get_time();
    char url[200], host[64];
    build_url(url, sizeof(url), z, x, y);
    tile_net_host(host, sizeof(host));
    if (s_cli && strcmp(host, s_cli_host)) drop_client();
    if (!s_cli) {
        esp_http_client_config_t c = {};
        c.url = url;
        c.user_agent = UA;
        c.timeout_ms = 15000;
        c.crt_bundle_attach = esp_crt_bundle_attach;
        c.event_handler = http_ev;
        c.buffer_size = 4096;
        c.buffer_size_tx = 1024;
        c.keep_alive_enable = true;
        s_cli = esp_http_client_init(&c);
        if (!s_cli) { note_err("Not enough memory to download tiles"); return 0; }
        snprintf(s_cli_host, sizeof(s_cli_host), "%s", host);
        esp_http_client_set_header(s_cli, "Accept", "image/png,image/jpeg;q=0.9,*/*;q=0.1");
    } else esp_http_client_set_url(s_cli, url);
    s_len = 0;
    s_over = false;
    s_hdr_blocked = false;
    s_soft_miss = false;
    s_hdr_ttl = -1;
    s_hdr_date = s_hdr_exp = 0;
    s_tls_code = 0;
    s_tls_flags = 0;
    esp_err_t e = esp_http_client_perform(s_cli);
    int code = e == ESP_OK ? esp_http_client_get_status_code(s_cli) : 0;
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "z%d %ld/%ld: %s tls 0x%x flags 0x%x", z, (long)x, (long)y, esp_err_to_name(e),
                 (unsigned)(s_tls_code < 0 ? -s_tls_code : s_tls_code), (unsigned)s_tls_flags);
        if (saw_block()) return note_block();
        note_transport(e);
        drop_client();
        mark_failed(z, x, y);
        return 0;
    }
    if (code == 403 || code == 429 || code == 418 || code == 401) {
        ESP_LOGW(TAG, "server refused (HTTP %d); pausing downloads for 10 min", code);
        s_block_until = esp_timer_get_time() + 600000000LL;
        lock(); snprintf(s_prog.err, sizeof(s_prog.err), "Tile server refused (HTTP %d) - paused 10 min", code); unlock();
        drop_client();
        return -1;
    }
    if (saw_block()) return note_block();
    int64_t clen = esp_http_client_get_content_length(s_cli);
    if (clen > 0 && !esp_http_client_is_complete_data_received(s_cli)) {
        ESP_LOGW(TAG, "z%d %ld/%ld: incomplete body (%lu of %lld)", z, (long)x, (long)y, (unsigned long)s_len, (long long)clen);
        note_err("Tile download was cut off");
        mark_failed(z, x, y);
        drop_client();
        return 0;
    }
    if (code == 404) { s_soft_miss = true; mark_failed(z, x, y); return 0; }
    if (code != 200 || s_over || s_len < 8) {
        ESP_LOGW(TAG, "z%d %ld/%ld: HTTP %d, %lu bytes%s", z, (long)x, (long)y, code, (unsigned long)s_len, s_over ? " (too big)" : "");
        if (s_over) note_err("Tile was larger than 150 KB");
        else { char m[72]; snprintf(m, sizeof(m), "Tile server returned HTTP %d", code); note_err(m); }
        mark_failed(z, x, y);
        return 0;
    }
    bool jpg = s_buf[0] == 0xFF && s_buf[1] == 0xD8;
    bool png = s_buf[0] == 0x89 && s_buf[1] == 'P' && s_buf[2] == 'N' && s_buf[3] == 'G';
    if (png && s_len > 24) { /* IHDR width/height must be 256 */
        uint32_t w = ((uint32_t)s_buf[16] << 24) | (s_buf[17] << 16) | (s_buf[18] << 8) | s_buf[19];
        uint32_t h = ((uint32_t)s_buf[20] << 24) | (s_buf[21] << 16) | (s_buf[22] << 8) | s_buf[23];
        if (w != 256 || h != 256) { ESP_LOGW(TAG, "tile is %lux%lu, need 256x256", (unsigned long)w, (unsigned long)h); note_err("Tile was not 256x256"); mark_failed(z, x, y); return 0; }
    }
    if (!jpg && !png) { ESP_LOGW(TAG, "z%d %ld/%ld: not a JPEG or PNG", z, (long)x, (long)y); note_err("Response was not a map tile"); mark_failed(z, x, y); return 0; }
    if (pgen != s_prov_gen) return 0; /* source changed while downloading: never file it under the new one */
    bool on_card = map_sd_mounted() && save_tile(z, x, y, s_buf, s_len, png);
    if (!on_card && !mem_store(z, x, y, s_buf, s_len, png)) { mark_failed(z, x, y); return 0; }
    {   /* Honour a longer server lifetime: the card keeps 7 days by default, so push the file time forward by the extra. */
        int64_t ttl = s_hdr_ttl;
        if (ttl < 0 && s_hdr_exp > 0 && s_hdr_date > 0) ttl = (int64_t)(s_hdr_exp - s_hdr_date);
        time_t now = time(nullptr);
        if (on_card && ttl > KEEP_MIN_SECS && CLOCK_OK(now)) {
            if (ttl > KEEP_MAX_SECS) ttl = KEEP_MAX_SECS;
            char dst[96];
            tile_path(dst, sizeof(dst), z, x, y, png ? "png" : "jpg");
            struct utimbuf ub = { now, (time_t)(now + (ttl - KEEP_MIN_SECS)) };
            utime(dst, &ub); /* best effort: if the card driver has no utime the 7-day minimum still applies */
        }
    }
    tref_t r = { (int8_t)z, x, y, 0 };
    if (xQueueSend(s_arr_q, &r, 0) != pdTRUE) s_retry_gen++; /* too many at once: map retries all missing */
    return 1;
}

/* ---------- area jobs ---------- */
static int32_t lon2t(double lon, int z) { double n = (double)(1 << z); int32_t v = (int32_t)floor((lon + 180.0) / 360.0 * n); return v < 0 ? 0 : v >= (1 << z) ? (1 << z) - 1 : v; }
static int32_t lat2t(double lat, int z)
{
    if (lat > 85.0511) lat = 85.0511;
    if (lat < -85.0511) lat = -85.0511;
    double r = lat * M_PI / 180.0;
    double n = (double)(1 << z);
    int32_t v = (int32_t)floor((1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0 * n);
    return v < 0 ? 0 : v >= (1 << z) ? (1 << z) - 1 : v;
}

/* tile range of a job at zoom z: the view box, widened by the overview box at low zooms */
static void job_box(const tile_job_t* j, int z, int32_t* x0, int32_t* x1, int32_t* y0, int32_t* y1)
{
    double n = j->north, s = j->south, w = j->west, e = j->east;
    if (j->ov_zmax > 0 && z <= j->ov_zmax) {
        if (j->ov_north > n) n = j->ov_north;
        if (j->ov_south < s) s = j->ov_south;
        if (j->ov_west < w) w = j->ov_west;
        if (j->ov_east > e) e = j->ov_east;
    }
    *x0 = lon2t(w, z); *x1 = lon2t(e, z); *y0 = lat2t(n, z); *y1 = lat2t(s, z);
}

uint32_t tile_net_count(const tile_job_t* j)
{
    uint32_t n = 0;
    for (int z = j->zmin; z <= j->zmax; ++z) {
        int32_t x0, x1, y0, y1;
        job_box(j, z, &x0, &x1, &y0, &y1);
        n += (uint32_t)(x1 - x0 + 1) * (uint32_t)(y1 - y0 + 1);
    }
    return n;
}

bool tile_net_start(const tile_job_t* j)
{
    if (!s_mx || s_job_on || !area_allowed()) return false;
    tile_job_t c = *j;
    if (c.zmax > TILE_NET_ZMAX_AREA) c.zmax = TILE_NET_ZMAX_AREA;
    if (c.zmin < 0) c.zmin = 0;
    if (c.zmin > c.zmax) return false;
    uint32_t n = tile_net_count(&c);
    if (n == 0 || n > TILE_NET_MAX_JOB) return false;
    lock();
    s_job = c;
    memset(&s_prog, 0, sizeof(s_prog));
    s_prog.running = true;
    s_prog.total = n;
    unlock();
    s_cancel = false;
    s_fail_streak = 0;
    s_block_until = 0; /* a new Update maps overrides a pause from the last run */
    s_job_on = true;
    s_gen++;
    ESP_LOGI(TAG, "update maps: z%d-%d, %lu tiles to check%s%s", c.zmin, c.zmax, (unsigned long)n, c.refresh_old ? ", refresh > 30 days" : "",
             c.ov_zmax > 0 ? " (with region overview)" : "");
    if (s_task) xTaskNotifyGive(s_task);
    return true;
}

void tile_net_cancel(void) { if (s_job_on) s_cancel = true; if (s_task) xTaskNotifyGive(s_task); }

void tile_net_progress(tile_prog_t* out)
{
    if (!s_mx) { memset(out, 0, sizeof(*out)); return; }
    lock();
    *out = s_prog;
    unlock();
}

static void prog_add(uint32_t* f, uint32_t v) { lock(); *f += v; unlock(); s_gen++; }

static void finish_job(bool cancelled)
{
    lock();
    s_prog.running = false;
    s_prog.waiting_wifi = false;
    s_prog.finished = true;
    s_prog.cancelled = cancelled;
    unlock();
    s_job_on = false;
    s_gen++;
    ESP_LOGI(TAG, "update maps %s: %lu checked, %lu downloaded (%lu KB), %lu already there, %lu failed",
             cancelled ? "cancelled" : "done", (unsigned long)s_prog.checked, (unsigned long)s_prog.fetched,
             (unsigned long)(s_prog.bytes / 1024), (unsigned long)s_prog.present, (unsigned long)s_prog.failed);
}

/* Job cursor */
static int     s_jz = -1;
static int32_t s_jx, s_jy, s_jx0, s_jx1, s_jy1;

static bool job_next(int* z, int32_t* x, int32_t* y)
{
    if (s_jz < 0) {
        s_jz = s_job.zmin;
        int32_t y0;
        job_box(&s_job, s_jz, &s_jx0, &s_jx1, &y0, &s_jy1);
        s_jy = y0;
        s_jx = s_jx0;
    }
    if (s_jz > s_job.zmax) return false;
    *z = s_jz; *x = s_jx; *y = s_jy;
    if (++s_jx > s_jx1) {
        s_jx = s_jx0;
        if (++s_jy > s_jy1) {
            if (++s_jz <= s_job.zmax) {
                int32_t y0;
                job_box(&s_job, s_jz, &s_jx0, &s_jx1, &y0, &s_jy1);
                s_jy = y0;
                s_jx = s_jx0;
            }
        }
    }
    return true;
}

static void net_task(void*)
{
    bool was_up = false;
    for (;;) {
        if (s_drop_req) { s_drop_req = false; drop_client(); } /* map source changed */
        bool up = wifi_mgr_up(); /* no SD card needed: tiles then go to the PSRAM cache */
        if (up != was_up) {
            was_up = up;
            if (up) { s_retry_gen++; ESP_LOGI(TAG, "Wi-Fi up: missing tiles %s (source %s)", od_eff() ? (s_ondemand ? "load while panning" : "load while panning (always for this source)") : "only with Update maps", k_prov[s_prov].name); }
            else drop_client();
        }
        if (s_job_on && s_cancel) { s_jz = -1; finish_job(true); continue; }
        bool blocked = s_block_until && esp_timer_get_time() < s_block_until;
        if (s_job_on) {
            bool w = !up;
            if (w != s_prog.waiting_wifi) { lock(); s_prog.waiting_wifi = w; unlock(); s_gen++; }
            if (blocked) { s_jz = -1; finish_job(false); continue; }
        }
        if (!up || blocked) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)); continue; }

        tref_t r;
        if (od_eff() && pop_want(&r)) {
            time_t have = tile_exists(r.z, r.x, r.y);
            if (!have || tile_stale(have)) { /* missing, or older than its keep time and being looked at */
                int rc = fetch(r.z, r.x, r.y);
                if (rc > 0) { prog_add(&s_prog.ondemand_fetched, 1); }
                note_streak(rc);
            }
            continue;
        }
        if (s_job_on) {
            /* check up to 32 tiles per round between on-demand requests */
            for (int k = 0; k < 32 && s_job_on && !s_cancel; ++k) {
                int z; int32_t x, y;
                if (!job_next(&z, &x, &y)) { s_jz = -1; finish_job(false); break; }
                time_t mt = tile_exists(z, x, y);
                time_t now = time(nullptr);
                bool old = s_job.refresh_old && mt > 1 && now > 1700000000 && now - mt > OLD_SECS;
                if (mt && !old) { lock(); s_prog.checked++; s_prog.present++; unlock(); s_gen++; continue; }
                int rc = fetch(z, x, y);
                lock();
                s_prog.checked++;
                if (rc > 0) { s_prog.fetched++; s_prog.bytes += s_len; }
                else s_prog.failed++;
                unlock();
                s_gen++;
                note_streak(rc);
                if (rc < 0 || (s_block_until && esp_timer_get_time() < s_block_until)) { s_jz = -1; finish_job(false); }
                break; /* one download per round: on-demand requests get their turn */
            }
            continue;
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    }
}

void tile_net_init(void)
{
    if (s_mx) return;
    s_mx = xSemaphoreCreateMutex();
    s_arr_q = xQueueCreate(64, sizeof(tref_t));
    s_buf = (uint8_t*)heap_caps_malloc(MAX_BYTES + 16, MALLOC_CAP_SPIRAM);
    load_settings();
    /* TLS verify of a 4096-bit chain needs a deep stack; internal RAM. */
    xTaskCreatePinnedToCore(net_task, "tile_net", 24576, nullptr, 2, &s_task, 0);
}
