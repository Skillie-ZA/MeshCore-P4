// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/* Readings over time, sensor averages and telemetry positions.
 * Included from ui_pages.inc. Everything here lives in RAM only: it is gone after a
 * restart and nothing goes to the SD card. */

static uint32_t up_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }

/* ---- positions learned from telemetry (move the map pin) ---- */
typedef struct { uint8_t k[6]; int32_t la, lo; uint32_t t; } telpos_t;
static telpos_t s_telpos[16];
static int      s_n_telpos;
static uint32_t s_telpos_gen;

static const telpos_t* telpos_find(const uint8_t* k)
{
    for (int i = 0; i < s_n_telpos; ++i) if (memcmp(s_telpos[i].k, k, 6) == 0) return &s_telpos[i];
    return nullptr;
}
static void telpos_set(const uint8_t* k, int32_t la, int32_t lo)
{
    telpos_t* p = (telpos_t*)telpos_find(k);
    if (!p) {
        if (s_n_telpos < 16) p = &s_telpos[s_n_telpos++];
        else { p = &s_telpos[0]; for (int i = 1; i < 16; ++i) if (s_telpos[i].t < p->t) p = &s_telpos[i]; }
        memcpy(p->k, k, 6);
        p->la = p->lo = 0;
    }
    if (p->la != la || p->lo != lo) { s_telpos_gen++; contact_pos_bump(); }
    p->la = la; p->lo = lo; p->t = up_s();
}
/* Called on every UI tick on the fresh snapshot, before anything draws. */
static void telpos_apply(app_snapshot_t* s)
{
    if (!s_n_telpos) return;
    for (int i = 0; i < s->n_contacts; ++i) {
        const telpos_t* p = telpos_find(s->contacts[i].pubkey);
        if (p) { s->contacts[i].lat_e6 = p->la; s->contacts[i].lon_e6 = p->lo; }
    }
    s->gen += s_telpos_gen * 0x10000u; /* a new telemetry position redraws the map */
}

static double dist_km(double la1, double lo1, double la2, double lo2)
{
    const double r = 0.017453292519943295;
    double a = sin((la2 - la1) * r / 2), b = sin((lo2 - lo1) * r / 2);
    double h = a * a + cos(la1 * r) * cos(la2 * r) * b * b;
    return 12742.0 * asin(sqrt(h < 1 ? h : 1));
}
static const char* compass(double la1, double lo1, double la2, double lo2)
{
    const double r = 0.017453292519943295;
    double y = sin((lo2 - lo1) * r) * cos(la2 * r);
    double x = cos(la1 * r) * sin(la2 * r) - sin(la1 * r) * cos(la2 * r) * cos((lo2 - lo1) * r);
    double d = atan2(y, x) / r;
    if (d < 0) d += 360;
    static const char* n[8] = { "north", "north-east", "east", "south-east", "south", "south-west", "west", "north-west" };
    return n[((int)((d + 22.5) / 45)) & 7];
}

/* Our own best position: live GPS first, then the advert position. */
static bool my_position(const app_snapshot_t* s, double* la, double* lo)
{
    if (s->self.tel_gps && (s->self.tel_lat_e6 || s->self.tel_lon_e6)) { *la = s->self.tel_lat_e6 / 1e6; *lo = s->self.tel_lon_e6 / 1e6; return true; }
#ifdef UI_HAS_MBUS
    /* Local-only: never fall back to the radio advert position. */
    if (m5_gps_source() == M5_GPS_SRC_LOCAL) return false;
#endif
    if (s->self.lat_e6 || s->self.lon_e6) { *la = s->self.lat_e6 / 1e6; *lo = s->self.lon_e6 / 1e6; return true; }
    return false;
}

/* ---- readings history ---- */
#define HS_NODES 8
#define HS_SER   10
#define HS_PTS   60
enum { HT_BATT = 0xF0, HT_NOISE, HT_SNR, HT_RSSI, HT_QUEUE }; /* status values (not LPP types) */
typedef struct { uint8_t ch, ty, n; float v[HS_PTS]; uint32_t t[HS_PTS]; } hser_t;
typedef struct { uint8_t k[6]; bool used; uint32_t last; uint8_t ns; hser_t s[HS_SER]; } hnode_t;
static hnode_t* s_hist;

static hnode_t* hist_node(const uint8_t* k, bool make)
{
    if (!s_hist) {
        if (!make) return nullptr;
        s_hist = (hnode_t*)heap_caps_calloc(HS_NODES, sizeof(hnode_t), MALLOC_CAP_SPIRAM);
        if (!s_hist) return nullptr;
    }
    hnode_t* victim = nullptr;
    for (int i = 0; i < HS_NODES; ++i) {
        hnode_t* h = &s_hist[i];
        if (h->used && memcmp(h->k, k, 6) == 0) return h;
        if (!h->used) { if (!victim || victim->used) victim = h; }
        else if (!victim || (victim->used && h->last < victim->last)) victim = h;
    }
    if (!make || !victim) return nullptr;
    memset(victim, 0, sizeof(*victim));
    memcpy(victim->k, k, 6);
    victim->used = true;
    return victim;
}

static void hist_add(hnode_t* h, uint8_t ch, uint8_t ty, float v, uint32_t t)
{
    if (!h || v != v) return;
    hser_t* se = nullptr;
    for (int i = 0; i < h->ns; ++i) if (h->s[i].ch == ch && h->s[i].ty == ty) { se = &h->s[i]; break; }
    if (!se) {
        if (h->ns >= HS_SER) return;
        se = &h->s[h->ns++];
        memset(se, 0, sizeof(*se));
        se->ch = ch; se->ty = ty;
    }
    if (se->n == HS_PTS) {
        memmove(se->v, se->v + 1, sizeof(float) * (HS_PTS - 1));
        memmove(se->t, se->t + 1, sizeof(uint32_t) * (HS_PTS - 1));
        se->n--;
    }
    se->v[se->n] = v; se->t[se->n] = t; se->n++;
    h->last = t;
}

/* Name, unit and decimals for a series. */
static const char* ser_name(uint8_t ch, uint8_t ty, const char** unit, int* dec)
{
    *unit = ""; *dec = 0;
    switch (ty) {
    case 0: return "Digital in";
    case 1: return "Digital out";
    case 2: *dec = 2; return "Analog in";
    case 3: *dec = 2; return "Analog out";
    case 100: return "Value";
    case 101: *unit = "lux"; return "Light";
    case 102: return "Presence";
    case 103: *unit = "C"; *dec = 1; return "Temperature";
    case 104: *unit = "%"; *dec = 1; return "Humidity";
    case 115: *unit = "hPa"; *dec = 1; return "Pressure";
    case 116: *unit = "V"; *dec = 2; return ch == 1 ? "Battery" : "Voltage";
    case 117: *unit = "A"; *dec = 3; return "Current";
    case 118: *unit = "Hz"; return "Frequency";
    case 120: *unit = "%"; return "Percent";
    case 121: *unit = "m"; return "Altitude";
    case 125: *unit = "ppm"; return "Gas level";
    case 128: *unit = "W"; return "Power";
    case 130: *unit = "m"; *dec = 3; return "Distance";
    case 131: *unit = "kWh"; *dec = 3; return "Energy";
    case 132: *unit = "deg"; return "Direction";
    case 142: return "Switch";
    case HT_BATT: *unit = "V"; *dec = 2; return "Battery";
    case HT_NOISE: *unit = "dBm"; return "Noise floor";
    case HT_SNR: *unit = "dB"; *dec = 1; return "Last SNR";
    case HT_RSSI: *unit = "dBm"; return "Last signal";
    case HT_QUEUE: return "Waiting to send";
    default: return "Reading";
    }
}

/* Live telemetry value (Cayenne LPP as the nodes send it). */
static bool lpp_scalar(uint8_t ty, const uint8_t* v, float* f)
{
    switch (ty) {
    case 0: case 1: case 102: case 120: case 142: *f = v[0]; return true;
    case 2: case 3: *f = be_s(v, 2) / 100.0f; return true;
    case 100: case 118: *f = (float)be_u(v, 4); return true;
    case 101: case 125: case 128: case 132: *f = (float)be_u(v, 2); return true;
    case 103: *f = be_s(v, 2) / 10.0f; return true;
    case 104: *f = v[0] / 2.0f; return true;
    case 115: *f = be_u(v, 2) / 10.0f; return true;
    case 116: *f = be_u(v, 2) / 100.0f; return true;
    case 117: *f = be_u(v, 2) / 1000.0f; return true;
    case 121: *f = (float)be_s(v, 2); return true;
    case 130: case 131: *f = be_u(v, 4) / 1000.0f; return true;
    default: return false;
    }
}

static void record_telem(const uint8_t* k, const uint8_t* p, int n)
{
    hnode_t* h = hist_node(k, true);
    uint32_t t = up_s();
    int i = 0;
    while (i + 2 <= n) {
        uint8_t ch = p[i], ty = p[i + 1];
        int sz = lpp_size(ty);
        if (sz < 0 || i + 2 + sz > n) break;
        const uint8_t* v = p + i + 2;
        float f;
        if (ty == 136) {
            double la = be_s(v, 3) / 10000.0, lo = be_s(v + 3, 3) / 10000.0;
            if (la != 0 || lo != 0) telpos_set(k, (int32_t)(la * 1e6), (int32_t)(lo * 1e6));
        } else if (lpp_scalar(ty, v, &f)) hist_add(h, ch, ty, f, t);
        i += 2 + sz;
    }
}

static void record_status(const uint8_t* k, const uint8_t* d, int n)
{
    if (n < 44) return;
    hnode_t* h = hist_node(k, true);
    uint32_t t = up_s();
    hist_add(h, 0, HT_BATT, rd16(d) / 1000.0f, t);
    hist_add(h, 0, HT_NOISE, (int16_t)rd16(d + 4), t);
    hist_add(h, 0, HT_SNR, (int16_t)rd16(d + 42) / 4.0f, t);
    hist_add(h, 0, HT_RSSI, (int16_t)rd16(d + 6), t);
    hist_add(h, 0, HT_QUEUE, rd16(d + 2), t);
}

/* ---- chart drawing ---- */
static lv_obj_t* chart_make(int pts, int32_t lo, int32_t hi, bool scatter, int32_t xspan)
{
    lv_obj_t* c = lv_chart_create(s_list);
    lv_obj_set_size(c, LV_PCT(100), 170);
    lv_obj_set_style_bg_color(c, lv_color_hex(C_SURF), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_radius(c, 12, 0);
    lv_obj_set_style_pad_all(c, 14, 0);
    lv_obj_set_style_line_color(c, lv_color_hex(C_LINE), LV_PART_MAIN);
    lv_obj_set_style_line_width(c, 3, LV_PART_ITEMS);
    lv_obj_set_style_width(c, 8, LV_PART_INDICATOR);
    lv_obj_set_style_height(c, 8, LV_PART_INDICATOR);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_chart_set_type(c, scatter ? LV_CHART_TYPE_SCATTER : LV_CHART_TYPE_LINE);
    lv_chart_set_div_line_count(c, 3, 0);
    lv_chart_set_point_count(c, (uint32_t)pts);
    lv_chart_set_axis_range(c, LV_CHART_AXIS_PRIMARY_Y, lo, hi);
    if (scatter) lv_chart_set_axis_range(c, LV_CHART_AXIS_PRIMARY_X, 0, xspan > 0 ? xspan : 1);
    return c;
}

/* Chart values are whole numbers: keep 2 decimals unless the numbers are huge. */
static int32_t chart_scale(float vmax) { return vmax < 1e6f ? 100 : 1; }
static void chart_range(float mn, float mx, int32_t sc, int32_t* lo, int32_t* hi)
{
    float pad = (mx - mn) * 0.15f;
    if (pad < 0.01f * (mx < 0 ? -mx : mx)) pad = 0.01f * (mx < 0 ? -mx : mx);
    if (pad <= 0) pad = 1;
    *lo = (int32_t)floorf((mn - pad) * sc);
    *hi = (int32_t)ceilf((mx + pad) * sc);
    if (*hi <= *lo) *hi = *lo + 1;
}

static void hist_series_draw(const hser_t* se, uint32_t now)
{
    const char* unit; int dec;
    const char* nm = ser_name(se->ch, se->ty, &unit, &dec);
    float mn = se->v[0], mx = se->v[0];
    for (int i = 1; i < se->n; ++i) { if (se->v[i] < mn) mn = se->v[i]; if (se->v[i] > mx) mx = se->v[i]; }
    char k[48], v[96], span[24];
    if (se->ty < 0xF0) snprintf(k, sizeof(k), "%s (%u)", nm, se->ch);
    else snprintf(k, sizeof(k), "%s", nm);
    snprintf(v, sizeof(v), "now %.*f %s   low %.*f   high %.*f", dec, se->v[se->n - 1], unit, dec, mn, dec, mx);
    kv(k, v);
    if (se->n < 2) { wrap_note("One reading so far. Ask again later to draw a chart."); return; }
    float am = fabsf(mn) > fabsf(mx) ? fabsf(mn) : fabsf(mx);
    int32_t sc = chart_scale(am), lo, hi;
    chart_range(mn, mx, sc, &lo, &hi);
    int32_t xs = (int32_t)(se->t[se->n - 1] - se->t[0]);
    lv_obj_t* c = chart_make(se->n, lo, hi, true, xs);
    lv_chart_series_t* s = lv_chart_add_series(c, lv_color_hex(C_BLUE), LV_CHART_AXIS_PRIMARY_Y);
    for (int i = 0; i < se->n; ++i)
        lv_chart_set_series_value_by_id2(c, s, (uint32_t)i, (int32_t)(se->t[i] - se->t[0]), (int32_t)lroundf(se->v[i] * sc));
    lv_chart_refresh(c);
    fmt_secs((uint32_t)xs, span, sizeof(span));
    char ago[24];
    fmt_secs(now - se->t[se->n - 1], ago, sizeof(ago));
    char t[128];
    snprintf(t, sizeof(t), "%u readings over %s, newest %s ago. Left is oldest, right is newest.", se->n, span, ago);
    wrap_note(t);
}

/* Draws the node's saved readings. status=true for status values, false for telemetry. */
static int hist_draw(const uint8_t* k, bool status)
{
    hnode_t* h = hist_node(k, false);
    if (!h) return 0;
    uint32_t now = up_s();
    int drawn = 0;
    for (int i = 0; i < h->ns; ++i) {
        const hser_t* se = &h->s[i];
        if (!se->n || (se->ty >= 0xF0) != status) continue;
        if (!drawn) section(status ? "STATUS OVER TIME  (this session)" : "READINGS OVER TIME  (this session)");
        hist_series_draw(se, now);
        drawn++;
    }
    return drawn;
}

/* ---- auto repeat while a page is open ---- */
static bool    s_auto_ask;
static int64_t s_auto_next;
#define AUTO_ASK_S 300

static void auto_toggle_cb(lv_event_t*)
{
    s_auto_ask = !s_auto_ask;
    s_auto_next = esp_timer_get_time() + (int64_t)AUTO_ASK_S * 1000000;
    flash(s_auto_ask ? "Asks every 5 min while this page is open" : "Auto repeat off");
    mark();
}
static void auto_btn(lv_obj_t* row)
{
    pill_btn(row, s_auto_ask ? LV_SYMBOL_LOOP "  Every 5 min: on" : LV_SYMBOL_LOOP "  Every 5 min: off", auto_toggle_cb, 0, false,
             s_auto_ask ? C_BLUE : C_INK, 260);
}

/* ---- sensor averages (min / max / average over time windows) ---- */
#define AV_B 6
#define AV_E 8
typedef struct { uint8_t ch, ty; bool ok; float mn, mx, av; } aent_t;
static aent_t   s_av[AV_B][AV_E];
static uint8_t  s_av_n[AV_B];
static bool     s_av_got[AV_B];
static uint32_t s_av_range;   /* whole span in seconds; 0 = not asked yet */
static int      s_av_i;       /* window being asked (AV_B-1 = newest) */
static bool     s_av_run;
static uint8_t  s_av_key[6];

/* Value encoding used by the sensor firmware's min/max/avg reply (LPPData). */
static int mma_size(uint8_t t)
{
    switch (t) {
    case 136: return 9;
    case 134: case 113: return 6;
    case 100: case 118: case 130: case 131: case 133: return 4;
    case 135: return 3;
    case 2: case 3: case 101: case 103: case 125: case 115: case 104: case 121: case 116: case 117: case 132: case 128: return 2;
    default: return 1;
    }
}
static uint32_t mma_mult(uint8_t t)
{
    switch (t) {
    case 117: case 130: case 131: return 1000;
    case 116: case 2: case 3: return 100;
    case 103: case 115: case 104: return 10;
    default: return 1;
    }
}
static bool mma_signed(uint8_t t) { return t == 121 || t == 103 || t == 134 || t == 2 || t == 3 || t == 136 || t == 113; }
static float mma_val(const uint8_t* p, int sz, uint8_t ty, bool* empty)
{
    uint32_t v = 0;
    bool all_ff = true;
    for (int i = 0; i < sz; ++i) { v = (v << 8) | p[i]; if (p[i] != 0xFF) all_ff = false; }
    if (all_ff) *empty = true; /* "no data" from some sensor chips */
    float sign = 1;
    if (mma_signed(ty) && sz < 4) {
        uint32_t bit = 1ul << (sz * 8 - 1);
        if (v & bit) { v = (bit << 1) - v; sign = -1; }
    }
    return sign * ((float)v / (float)mma_mult(ty));
}

static void av_parse(int b, const mc_req_t* r)
{
    s_av_n[b] = 0;
    s_av_got[b] = true;
    const uint8_t* d = r->data + 6; /* after code, reserved, tag */
    int n = (int)r->len - 6;
    int i = 4;                       /* sensor's clock */
    while (i + 2 <= n && s_av_n[b] < AV_E) {
        uint8_t ch = d[i], ty = d[i + 1];
        if (ch == 0) break;
        int sz = mma_size(ty);
        if (i + 2 + 3 * sz > n) break;
        aent_t* e = &s_av[b][s_av_n[b]++];
        bool empty = false;
        e->ch = ch; e->ty = ty;
        e->mn = mma_val(d + i + 2, sz, ty, &empty);
        e->mx = mma_val(d + i + 2 + sz, sz, ty, &empty);
        e->av = mma_val(d + i + 2 + 2 * sz, sz, ty, &empty);
        e->ok = !empty && !(e->mn == 0 && e->mx == 0 && e->av == 0);
        i += 2 + 3 * sz;
    }
}

static void av_ask(void)
{
    uint32_t w = s_av_range / AV_B;
    uint32_t start = (uint32_t)(AV_B - s_av_i) * w, end = (uint32_t)(AV_B - 1 - s_av_i) * w;
    uint8_t a[8];
    memcpy(a, &start, 4);
    memcpy(a + 4, &end, 4);
    page_request(RQ_AVG, a, 8);
}
static void av_start(uint32_t range)
{
    memset(s_av, 0, sizeof(s_av));
    memset(s_av_n, 0, sizeof(s_av_n));
    memset(s_av_got, 0, sizeof(s_av_got));
    memcpy(s_av_key, s_page_key, 6);
    s_av_range = range;
    s_av_i = AV_B - 1;
    s_av_run = true;
    av_ask();
}
static void av_range_cb(lv_event_t* e) { av_start((uint32_t)(uintptr_t)lv_event_get_user_data(e)); }

/* Called from page_tick when the shown request changes state. */
static void av_tick(const mc_req_t* r)
{
    if (!s_av_run || r->kind != RQ_AVG || r->id != s_page_req) return;
    if (r->state == RS_DONE) {
        av_parse(s_av_i, r);
        bool here = s_view == V_PAGE && s_page == P_AVG && memcmp(s_page_key, s_av_key, 6) == 0;
        if (s_av_i > 0 && here) { s_av_i--; av_ask(); }
        else s_av_run = false;
    } else if (r->state == RS_FAILED || r->state == RS_TIMEOUT) s_av_run = false;
}

static void av_window_text(int b, char* out, size_t cap)
{
    uint32_t w = s_av_range / AV_B;
    char a[24], z[24];
    fmt_secs((uint32_t)(AV_B - b) * w, a, sizeof(a));
    if (b == AV_B - 1) snprintf(out, cap, "Last %s", a);
    else { fmt_secs((uint32_t)(AV_B - 1 - b) * w, z, sizeof(z)); snprintf(out, cap, "%s - %s ago", a, z); }
}

static void av_draw(void)
{
    if (!s_av_range || memcmp(s_page_key, s_av_key, 6) != 0) return;
    /* every channel/type seen in any window */
    struct { uint8_t ch, ty; } keys[AV_E];
    int nk = 0;
    for (int b = 0; b < AV_B; ++b)
        for (int j = 0; j < s_av_n[b]; ++j) {
            bool have = false;
            for (int q = 0; q < nk; ++q) if (keys[q].ch == s_av[b][j].ch && keys[q].ty == s_av[b][j].ty) have = true;
            if (!have && nk < AV_E) { keys[nk].ch = s_av[b][j].ch; keys[nk].ty = s_av[b][j].ty; nk++; }
        }
    int got = 0;
    for (int b = 0; b < AV_B; ++b) got += s_av_got[b];
    if (!got) return;
    if (!nk) { wrap_note("The sensor answered but keeps no history for this time."); return; }
    for (int q = 0; q < nk; ++q) {
        const char* unit; int dec;
        const char* nm = ser_name(keys[q].ch, keys[q].ty, &unit, &dec);
        char t[64];
        snprintf(t, sizeof(t), "%s (%u)  -  %s", nm, keys[q].ch, unit[0] ? unit : "value");
        section(t);
        float mn = 1e30f, mx = -1e30f;
        int pts = 0;
        const aent_t* row[AV_B] = {};
        for (int b = 0; b < AV_B; ++b)
            for (int j = 0; j < s_av_n[b]; ++j)
                if (s_av[b][j].ch == keys[q].ch && s_av[b][j].ty == keys[q].ty && s_av[b][j].ok) {
                    row[b] = &s_av[b][j];
                    if (row[b]->mn < mn) mn = row[b]->mn;
                    if (row[b]->mx > mx) mx = row[b]->mx;
                    pts++;
                }
        if (pts >= 2) {
            float am = fabsf(mn) > fabsf(mx) ? fabsf(mn) : fabsf(mx);
            int32_t sc = chart_scale(am), lo, hi;
            chart_range(mn, mx, sc, &lo, &hi);
            lv_obj_t* c = chart_make(AV_B, lo, hi, false, 0);
            lv_chart_series_t* smx = lv_chart_add_series(c, lv_color_hex(C_RED), LV_CHART_AXIS_PRIMARY_Y);
            lv_chart_series_t* sav = lv_chart_add_series(c, lv_color_hex(C_BLUE), LV_CHART_AXIS_PRIMARY_Y);
            lv_chart_series_t* smn = lv_chart_add_series(c, lv_color_hex(C_GREEN), LV_CHART_AXIS_PRIMARY_Y);
            for (int b = 0; b < AV_B; ++b) {
                lv_chart_set_series_value_by_id(c, smx, (uint32_t)b, row[b] ? (int32_t)lroundf(row[b]->mx * sc) : LV_CHART_POINT_NONE);
                lv_chart_set_series_value_by_id(c, sav, (uint32_t)b, row[b] ? (int32_t)lroundf(row[b]->av * sc) : LV_CHART_POINT_NONE);
                lv_chart_set_series_value_by_id(c, smn, (uint32_t)b, row[b] ? (int32_t)lroundf(row[b]->mn * sc) : LV_CHART_POINT_NONE);
            }
            lv_chart_refresh(c);
            wrap_note("Red = highest, blue = average, green = lowest. Left is oldest, right is now.");
        }
        for (int b = AV_B - 1; b >= 0; --b) {
            if (!s_av_got[b]) continue;
            char k[40], v[96];
            av_window_text(b, k, sizeof(k));
            if (row[b]) snprintf(v, sizeof(v), "avg %.*f   (%.*f - %.*f)", dec, row[b]->av, dec, row[b]->mn, dec, row[b]->mx);
            else snprintf(v, sizeof(v), "no readings");
            kv(k, v, row[b] ? C_INK : C_MID);
        }
    }
}
