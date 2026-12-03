// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Find My: member trail colours, session tracks with timestamps, GPX export to the SD card.
 * Shared by Tab5-Meshcore and JC1060-Meshcore; included by ui_findmy.inc before fm_trail_add().
 */
#include <sys/stat.h>
#include <sys/unistd.h>
#include "gpx_writer.h"

/* ---------- colours: 16 high-contrast colours (red is "me"), stable per member ----------
 * Preferred colour from a hash of the member's key; if another current member already has it, the next free
 * one. Kept for as long as the member is in the list, so a colour never changes under someone. Only with more
 * than 16 members do colours repeat. */
static const uint32_t k_fm_pal[16] = { 0x1565C0, 0x2E7D32, 0x8E24AA, 0xEF6C00, 0x00897B, 0xC2185B, 0x5D4037, 0x00B8D4,
                                       0x7CB342, 0x3949AB, 0xF9A825, 0x455A64, 0x9E9D24, 0xF06292, 0x00C853, 0x8D6E63 };
static uint8_t s_fm_colx[FM_MAX];    /* palette index + 1, 0 = not assigned (per slot) */
static uint8_t s_fm_colk[FM_MAX][6]; /* key the slot's colour belongs to */

static uint32_t fm_col(int slot)
{
    if (slot < 0 || slot >= FM_MAX || !s_fm || !s_fm[slot].used) return k_fm_pal[0];
    const uint8_t* k = s_fm[slot].k;
    if (s_fm_colx[slot] && memcmp(s_fm_colk[slot], k, 6) == 0) return k_fm_pal[s_fm_colx[slot] - 1];
    uint32_t h = 2166136261u;
    for (int i = 0; i < 6; ++i) h = (h ^ k[i]) * 16777619u;
    int pref = (int)(h % 16), pick = pref;
    for (int j = 0; j < 16; ++j) {
        int c = (pref + j) % 16;
        bool taken = false;
        for (int o = 0; o < FM_MAX && !taken; ++o)
            taken = o != slot && s_fm[o].used && s_fm_colx[o] == c + 1 && memcmp(s_fm_colk[o], s_fm[o].k, 6) == 0;
        if (!taken) { pick = c; break; }
    }
    s_fm_colx[slot] = (uint8_t)(pick + 1);
    memcpy(s_fm_colk[slot], k, 6);
    return k_fm_pal[pick];
}

/* ---------- session tracks (PSRAM, with time) ----------
 * Every position fix of a member (and our own GPS fixes) since the last stop / boot. 1024 points per track;
 * when full, every second older point is dropped so the whole session stays covered. */
#define FM_TRK_PTS 1024
#define FM_TRK_ME  FM_MAX
#define FM_ELE_NONE INT32_MIN
typedef struct { int32_t la, lo, ele; uint32_t ts; } fm_tp_t;
typedef struct {
    bool     used;
    uint8_t  k[6];
    char     name[MC_NAME_LEN + 8];
    uint32_t col;
    int      n;
    uint32_t pts_total;  /* fixes seen (before thinning) */
    fm_tp_t* p;
} fm_trk_t;
static fm_trk_t s_fm_trk[FM_MAX + 1];

static uint32_t fm_wall_of(int32_t t_up) /* fix time (board up-time s) -> unix time, 0 = clock not set */
{
    time_t now = time(nullptr);
    if (now < 1700000000) return 0;
    int32_t ago = fm_now() - t_up;
    if (ago < 0) ago = 0;
    return (uint32_t)(now - ago);
}

static void fm_trk_put(fm_trk_t* t, int32_t la, int32_t lo, int32_t ele, uint32_t ts)
{
    if (!la && !lo) return;
    if (!t->p) {
        t->p = (fm_tp_t*)heap_caps_malloc(FM_TRK_PTS * sizeof(fm_tp_t), MALLOC_CAP_SPIRAM);
        if (!t->p) return;
        t->n = 0;
    }
    if (t->n > 0) {
        fm_tp_t* l = &t->p[t->n - 1];
        if (ts && l->ts && ts < l->ts) return; /* older than what we have */
        if (fm_dist_m(l->la, l->lo, la, lo) < 3.0) { /* same place: just move its time on */
            if (ts) l->ts = ts;
            return;
        }
    }
    if (t->n >= FM_TRK_PTS) { /* thin: keep every second point, always the newest */
        int k = 0;
        for (int i = 0; i < t->n - 1; i += 2) t->p[k++] = t->p[i];
        t->p[k++] = t->p[t->n - 1];
        t->n = k;
    }
    t->p[t->n++] = { la, lo, ele, ts };
    t->pts_total++;
}

static void fm_trk_member(const fm_member_t* m, int slot, int32_t la, int32_t lo, int32_t t_up)
{
    fm_trk_t* t = nullptr;
    for (int i = 0; i < FM_MAX && !t; ++i) if (s_fm_trk[i].used && memcmp(s_fm_trk[i].k, m->k, 6) == 0) t = &s_fm_trk[i];
    for (int i = 0; i < FM_MAX && !t; ++i) if (!s_fm_trk[i].used) { t = &s_fm_trk[i]; memset(t, 0, sizeof(*t) - sizeof(t->p)); t->used = true; memcpy(t->k, m->k, 6); }
    if (!t) return;
    strlcpy(t->name, m->name[0] ? m->name : "member", sizeof(t->name));
    t->col = fm_col(slot);
    fm_trk_put(t, la, lo, FM_ELE_NONE, fm_wall_of(t_up));
}

static void fm_trk_me(int32_t la, int32_t lo, int32_t ele_cm, const char* self_name)
{
    fm_trk_t* t = &s_fm_trk[FM_TRK_ME];
    if (!t->used) { t->used = true; t->n = 0; }
    snprintf(t->name, sizeof(t->name), "Me (%.32s)", self_name && self_name[0] ? self_name : "this radio");
    t->col = C_RED;
    time_t now = time(nullptr);
    fm_trk_put(t, la, lo, ele_cm, now >= 1700000000 ? (uint32_t)now : 0);
}

static int fm_trk_points(int* ntrk)
{
    int p = 0, k = 0;
    for (auto& t : s_fm_trk) if (t.used && t.n > 0) { p += t.n; k++; }
    if (ntrk) *ntrk = k;
    return p;
}

static void fm_trk_clear(void) /* end of a session: PSRAM given back */
{
    for (auto& t : s_fm_trk) { if (t.p) heap_caps_free(t.p); memset(&t, 0, sizeof(t)); }
    ESP_LOGI("findmy", "session trails cleared");
}

/* ---------- GPX export ---------- */
static bool s_fm_gpx_stop; /* the dialog came from a stop: the trails are cleared afterwards */

static void fm_gpx_default(char* o, size_t n)
{
    time_t now = time(nullptr);
    struct tm lt;
    if (now >= 1700000000) { localtime_r(&now, &lt); strftime(o, n, "findmy-%Y-%m-%d-%H%M", &lt); }
    else snprintf(o, n, "findmy-up%lu", (unsigned long)up_s());
}

/* name: already sanitised. 0 = written; otherwise *err says why. */
static int fm_gpx_write(const char* name, char* path, size_t pn, int* ntrk, int* npts, const char** err)
{
    *ntrk = *npts = 0;
    if (!map_sd_mounted()) { *err = "No SD card. Insert the card and tap Save, or choose Don't save."; return -1; }
    mkdir("/sdcard/tracks", 0775);
    struct stat st;
    if (stat("/sdcard/tracks", &st) != 0) { *err = "Could not create /tracks on the SD card (card full or read-only?)."; return -1; }
    int k = 1;
    for (; k < 1000; ++k) {
        if (k == 1) snprintf(path, pn, "/sdcard/tracks/%s.gpx", name);
        else snprintf(path, pn, "/sdcard/tracks/%s-%d.gpx", name, k);
        if (stat(path, &st) != 0) break;
    }
    if (k >= 1000) { *err = "Too many files with that name. Choose another name."; return -1; }
    gpx_trk_t trk[FM_MAX + 1] = {};
    gpx_pt_t* buf[FM_MAX + 1] = {};
    int nt = 0, np = 0;
    int order[FM_MAX + 1], no = 0;
    order[no++] = FM_TRK_ME; /* me first, then members */
    for (int i = 0; i < FM_MAX; ++i) order[no++] = i;
    bool oom = false;
    for (int q = 0; q < no; ++q) {
        fm_trk_t* t = &s_fm_trk[order[q]];
        if (!t->used || t->n <= 0 || !t->p) continue;
        gpx_pt_t* b = (gpx_pt_t*)heap_caps_malloc(t->n * sizeof(gpx_pt_t), MALLOC_CAP_SPIRAM);
        if (!b) { oom = true; break; }
        for (int i = 0; i < t->n; ++i)
            b[i] = { t->p[i].la, t->p[i].lo, t->p[i].ele == FM_ELE_NONE ? 0 : t->p[i].ele, t->p[i].ele != FM_ELE_NONE, t->p[i].ts };
        buf[nt] = b;
        trk[nt] = { t->name, t->col, b, t->n };
        np += t->n;
        nt++;
    }
    int rc = -1;
    if (oom) *err = "Out of memory while preparing the file.";
    else {
        char tmp[96];
        snprintf(tmp, sizeof(tmp), "/sdcard/tracks/~export.tmp");
        FILE* f = fopen(tmp, "w");
        if (!f) *err = "Could not create the file on the SD card (card full or read-only?).";
        else {
            static char vb[4096];
            setvbuf(f, vb, _IOFBF, sizeof(vb));
            int w = gpx_write(f, name, (uint32_t)(time(nullptr) >= 1700000000 ? time(nullptr) : 0), trk, nt);
            if (fclose(f) != 0) w = -1;
            if (w != 0) { unlink(tmp); *err = "Writing to the SD card failed (card full or removed?)."; }
            else if (rename(tmp, path) != 0) { unlink(tmp); *err = "Could not name the file on the SD card."; }
            else rc = 0;
        }
    }
    for (int i = 0; i < nt; ++i) heap_caps_free(buf[i]);
    *ntrk = nt;
    *npts = np;
    return rc;
}

static void fm_gpx_save(void)
{
    char nm[56];
    if (!gpx_sanitize(gf_val(0), nm, sizeof(nm))) { gf_msg("Use letters, digits, - or _ in the name."); return; }
    static char path[128];
    const char* err = "";
    int nt, np;
    if (fm_gpx_write(nm, path, sizeof(path), &nt, &np, &err) != 0) {
        ESP_LOGW("findmy", "GPX export failed: %s", err);
        gf_msg(err);
        return;
    }
    ESP_LOGI("findmy", "GPX saved: %s (%d trails, %d points)", path, nt, np);
    gf_close();
    if (s_fm_gpx_stop) fm_trk_clear();
    s_fm_gpx_stop = false;
    static char body[200];
    snprintf(body, sizeof(body), "%s\n%d trail%s, %d point%s.", path + 7 /* without /sdcard */, nt, nt == 1 ? "" : "s", np, np == 1 ? "" : "s");
    toast("Trails saved", body);
}

static void fm_gpx_dont(void)
{
    if (s_fm_gpx_stop) fm_trk_clear();
    s_fm_gpx_stop = false;
}

/* stop = after a session was stopped (Don't save then discards the trails) */
static void fm_gpx_ask(bool stop)
{
    int nt = 0, np = fm_trk_points(&nt);
    if (np == 0) {
        if (stop) fm_trk_clear();
        else toast("No trails yet", "Trails are recorded from position fixes of members (and your radio's GPS) during a session.");
        return;
    }
    s_fm_gpx_stop = stop;
    static char def[40], info[200];
    fm_gpx_default(def, sizeof(def));
    snprintf(info, sizeof(info), "%d trail%s, %d point%s. Saved on the SD card as /tracks/<name>.gpx%s", nt, nt == 1 ? "" : "s", np,
             np == 1 ? "" : "s", map_sd_mounted() ? "." : "  -  no SD card inserted!");
    static const char* labels[1] = { "Name" };
    const char* vals[1] = { def };
    gf_show(stop ? "Save trails as GPX?" : "Export trails (GPX)", info, 1, labels, vals, fm_gpx_save);
    lv_textarea_set_max_length(s_gf_ta[0], 48);
    gf_cancel(stop ? "Don't save" : "Cancel", fm_gpx_dont);
}
static void fm_gpx_export(int) { fm_gpx_ask(false); }
