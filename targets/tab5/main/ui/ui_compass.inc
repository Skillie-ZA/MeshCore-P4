// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/* Compass / Navigate, the GPS screen, and a heading (course over ground)
 * taken from successive companion-radio GPS fixes. No magnetometer: when
 * there is no valid heading, the compass is north-up and the screen says so.
 * Own position is the companion's live telemetry, falling back to the
 * radio's advert lat/lon. Included from ui_shell.cpp. */

#define GPS_FAST_POLL_S  5
#define HDG_MIN_M        10.0
#define HDG_MAX_AGE_S    90

static lv_obj_t *s_comp_root, *s_comp_rose, *s_comp_name, *s_comp_dist, *s_comp_brg, *s_comp_age, *s_comp_up, *s_comp_follow;
static uint8_t   s_comp_key[32];
static void gps_map_cb(lv_event_t*);
static void gps_on_cb(lv_event_t*);
static void gps_off_cb(lv_event_t*);
static bool      s_comp_has;
static int32_t   s_hdg_la, s_hdg_lo;
static uint32_t  s_hdg_up;
static float     s_hdg_deg;
static bool      s_hdg_ok;
static uint32_t  s_gps_fast_poll;
static uint32_t  s_gps_adv_gen;
static int       s_gps_adv_step; /* 0 idle, 1 wait set-position, 2 wait advert */
static bool      s_gps_adv_noloc;

static double bearing_deg(double la1, double lo1, double la2, double lo2)
{
    const double r = 0.017453292519943295;
    double y = sin((lo2 - lo1) * r) * cos(la2 * r);
    double x = cos(la1 * r) * sin(la2 * r) - sin(la1 * r) * cos(la2 * r) * cos((lo2 - lo1) * r);
    double d = atan2(y, x) * (180.0 / M_PI);
    if (d < 0) d += 360.0;
    return d;
}

static void nav_fmt_dist(double m, char* out, size_t n)
{
    if (m < 1000.0) snprintf(out, n, "%.0f m", m);
    else if (m < 10000.0) snprintf(out, n, "%.2f km", m / 1000.0);
    else snprintf(out, n, "%.1f km", m / 1000.0);
}

static void nav_fmt_age(uint32_t ts, uint32_t tel_up, char* out, size_t n)
{
    time_t now = time(nullptr);
    if (now > 1700000000 && ts > 1600000000u && (uint32_t)now >= ts) {
        uint32_t a = (uint32_t)now - ts;
        if (a < 10) snprintf(out, n, "just now");
        else if (a < 60) snprintf(out, n, "%u s ago", (unsigned)a);
        else if (a < 3600) snprintf(out, n, "%u min ago", (unsigned)(a / 60));
        else if (a < 86400) snprintf(out, n, "%u h ago", (unsigned)(a / 3600));
        else snprintf(out, n, "%u d ago", (unsigned)(a / 86400));
        return;
    }
    if (tel_up) {
        uint32_t a = up_s() >= tel_up ? up_s() - tel_up : 0;
        if (a < 60) snprintf(out, n, "telemetry %u s ago", (unsigned)a);
        else snprintf(out, n, "telemetry %u min ago", (unsigned)(a / 60));
        return;
    }
    snprintf(out, n, "age unknown");
}

static void heading_feed(const app_snapshot_t* s)
{
    if (!s) return;
    double la, lo;
    if (!my_position(s, &la, &lo) || !s->self.tel_gps) {
        /* Advert-only position does not move; do not invent a heading from it. */
        if (!s->self.tel_gps) s_hdg_ok = false;
        return;
    }
    int32_t lae = (int32_t)lround(la * 1e6), loe = (int32_t)lround(lo * 1e6);
    uint32_t t = s->self.tel_up_s ? s->self.tel_up_s : up_s();
    if (!s_hdg_up) {
        s_hdg_la = lae;
        s_hdg_lo = loe;
        s_hdg_up = t;
        s_hdg_ok = false;
        return;
    }
    if (lae == s_hdg_la && loe == s_hdg_lo) {
        if (t > s_hdg_up + HDG_MAX_AGE_S) s_hdg_ok = false;
        return;
    }
    double d = dist_km(s_hdg_la / 1e6, s_hdg_lo / 1e6, la, lo) * 1000.0;
    uint32_t dt = t >= s_hdg_up ? t - s_hdg_up : 0;
    if (d >= HDG_MIN_M && dt > 0 && dt <= HDG_MAX_AGE_S) {
        s_hdg_deg = (float)bearing_deg(s_hdg_la / 1e6, s_hdg_lo / 1e6, la, lo);
        s_hdg_ok = true;
        s_hdg_la = lae;
        s_hdg_lo = loe;
        s_hdg_up = t;
    } else if (dt > HDG_MAX_AGE_S) {
        s_hdg_ok = false;
        s_hdg_la = lae;
        s_hdg_lo = loe;
        s_hdg_up = t;
    } else if (d >= 3.0) {
        /* Small move: slide the anchor so jitter does not accumulate, keep last heading. */
        /* Leave the anchor if we have not yet reached 10 m, so a slow walk can still set heading. */
    }
}

static bool gps_fast_needed(void)
{
    return s_view == V_GPS || s_view == V_COMPASS || map_follow_me() || map_follow_leader();
}

static void gps_fast_tick(const app_snapshot_t* s)
{
    if (!s || !online(s) || !gps_fast_needed()) return;
    if (ble_transport_gps_state() != 2) return;
    uint32_t now = up_s();
    if (s_gps_fast_poll && now - s_gps_fast_poll < GPS_FAST_POLL_S) return;
    s_gps_fast_poll = now;
    ble_transport_refresh_gps();
}

static void gps_advert_tick(void)
{
    if (!s_gps_adv_step) return;
    uint32_t g = 0;
    int ok = ble_transport_op_result(&g);
    if (g == s_gps_adv_gen) return;
    s_gps_adv_gen = g;
    if (s_gps_adv_step == 1) {
        if (!ok) {
            s_gps_adv_step = 0;
            toast("Could not set position", "The radio refused the new coordinates. The advert was not sent.");
            mark();
            return;
        }
        ble_transport_advert_mode(true);
        s_gps_adv_step = 2;
        return;
    }
    s_gps_adv_step = 0;
    if (ok) {
        if (s_gps_adv_noloc)
            toast("Advert sent", "Flood advert sent. Advert-location sharing is off on the radio, so the position may not be included. Turn it on in Privacy & sharing.");
        else
            toast("Advert sent", "Flood advert sent with your live GPS position.");
    } else {
        toast("Advert failed", "The radio did not accept the advert. Check the connection and try again.");
    }
    mark();
}

static void nav_set_key(const uint8_t key[32])
{
    if (!key) {
        memset(s_comp_key, 0, 32);
        s_comp_has = false;
        map_set_nav_target(nullptr);
        return;
    }
    memcpy(s_comp_key, key, 32);
    s_comp_has = true;
    map_set_nav_target(key);
}

static int nav_contact_i(const app_snapshot_t* s)
{
    if (!s || !s_comp_has) return -1;
    return find_contact(s, s_comp_key);
}

static void compass_draw_cb(lv_event_t* e)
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
    int r = side / 2 - 16;
    if (r < 80) r = 80;
    /* Course-up: rotate the rose so travel direction sits at the top.
     * North-up fallback: heading 0. */
    double hdg = s_hdg_ok ? (double)s_hdg_deg : 0.0;
    const double deg2rad = 0.017453292519943295;

    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_opa = LV_OPA_COVER;
    rd.bg_color = lv_color_hex(C_SURF);
    rd.radius = LV_RADIUS_CIRCLE;
    rd.border_width = 4;
    rd.border_color = lv_color_hex(C_INK);
    rd.border_opa = LV_OPA_COVER;
    lv_area_t circ = { (lv_coord_t)(cx - r), (lv_coord_t)(cy - r),
                       (lv_coord_t)(cx + r), (lv_coord_t)(cy + r) };
    lv_draw_rect(layer, &rd, &circ);

    /* Tick marks; N/E/S/W after rotating by -heading (course at top). */
    for (int d = 0; d < 360; d += 10) {
        double ang = (d - hdg) * deg2rad;
        /* 0° is north, drawn toward the top after subtracting heading. */
        int inner = (d % 90 == 0) ? r - 22 : (d % 30 == 0) ? r - 14 : r - 8;
        int x0 = cx + (int)lround(sin(ang) * inner);
        int y0 = cy - (int)lround(cos(ang) * inner);
        int x1 = cx + (int)lround(sin(ang) * (r - 4));
        int y1 = cy - (int)lround(cos(ang) * (r - 4));
        lv_draw_line_dsc_t ld;
        lv_draw_line_dsc_init(&ld);
        ld.width = (d % 90 == 0) ? 4 : 2;
        ld.color = lv_color_hex((d % 90 == 0) ? C_INK : C_MID);
        ld.round_start = 1;
        ld.round_end = 1;
        ld.p1.x = (lv_value_precise_t)x0;
        ld.p1.y = (lv_value_precise_t)y0;
        ld.p2.x = (lv_value_precise_t)x1;
        ld.p2.y = (lv_value_precise_t)y1;
        lv_draw_line(layer, &ld);
    }
    static const char* card[4] = { "N", "E", "S", "W" };
    static const int card_d[4] = { 0, 90, 180, 270 };
    for (int i = 0; i < 4; ++i) {
        double ang = (card_d[i] - hdg) * deg2rad;
        int tx = cx + (int)lround(sin(ang) * (r - 40));
        int ty = cy - (int)lround(cos(ang) * (r - 40));
        lv_draw_label_dsc_t lab;
        lv_draw_label_dsc_init(&lab);
        lab.color = lv_color_hex(i == 0 ? C_RED : C_INK);
        lab.font = FONT_ROW;
        lab.align = LV_TEXT_ALIGN_CENTER;
        lab.text = card[i];
        lab.text_local = 1;
        lv_area_t ta = { (lv_coord_t)(tx - 16), (lv_coord_t)(ty - 14),
                         (lv_coord_t)(tx + 16), (lv_coord_t)(ty + 16) };
        lv_draw_label(layer, &lab, &ta);
    }

    /* Needle toward the contact, in the same rotated frame. */
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    double mla, mlo;
    int ci = nav_contact_i(&snap);
    bool point = false;
    double brg = 0;
    if (ci >= 0 && my_position(&snap, &mla, &mlo)) {
        const contact_t* c = &snap.contacts[ci];
        contact_pos_t cp;
        if (contact_best_pos(&snap, c->pubkey, &cp) && cp.has) {
            brg = bearing_deg(mla, mlo, cp.lat_e6 / 1e6, cp.lon_e6 / 1e6);
            point = true;
        }
    }
    if (point) {
        double ang = (brg - hdg) * deg2rad;
        int tipx = cx + (int)lround(sin(ang) * (r - 28));
        int tipy = cy - (int)lround(cos(ang) * (r - 28));
        double left = ang + 2.6, right = ang - 2.6;
        int bx1 = cx + (int)lround(sin(left) * 22);
        int by1 = cy - (int)lround(cos(left) * 22);
        int bx2 = cx + (int)lround(sin(right) * 22);
        int by2 = cy - (int)lround(cos(right) * 22);
        lv_draw_line_dsc_t nd;
        lv_draw_line_dsc_init(&nd);
        nd.width = 8;
        nd.round_start = 1;
        nd.round_end = 1;
        nd.color = lv_color_hex(C_BLUE);
        nd.p1.x = (lv_value_precise_t)cx;
        nd.p1.y = (lv_value_precise_t)cy;
        nd.p2.x = (lv_value_precise_t)tipx;
        nd.p2.y = (lv_value_precise_t)tipy;
        lv_draw_line(layer, &nd);
        nd.p1.x = (lv_value_precise_t)bx1;
        nd.p1.y = (lv_value_precise_t)by1;
        lv_draw_line(layer, &nd);
        nd.p1.x = (lv_value_precise_t)bx2;
        nd.p1.y = (lv_value_precise_t)by2;
        lv_draw_line(layer, &nd);
    }
    /* Hub */
    lv_draw_rect_dsc_t hub;
    lv_draw_rect_dsc_init(&hub);
    hub.bg_opa = LV_OPA_COVER;
    hub.bg_color = lv_color_hex(C_INK);
    hub.radius = LV_RADIUS_CIRCLE;
    hub.border_width = 0;
    lv_area_t ha = { (lv_coord_t)(cx - 8), (lv_coord_t)(cy - 8),
                     (lv_coord_t)(cx + 8), (lv_coord_t)(cy + 8) };
    lv_draw_rect(layer, &hub, &ha);
}

static void compass_labels(const app_snapshot_t* s)
{
    if (!s_comp_name) return;
    int ci = nav_contact_i(s);
    if (ci < 0) {
        lv_label_set_text(s_comp_name, "No contact selected");
        lv_label_set_text(s_comp_dist, "");
        lv_label_set_text(s_comp_brg, "");
        lv_label_set_text(s_comp_age, "Pick someone from their details or the GPS screen.");
    } else {
        const contact_t* c = &s->contacts[ci];
        lv_label_set_text(s_comp_name, c->name[0] ? c->name : "Contact");
        double mla, mlo;
        contact_pos_t cp;
        bool have = contact_best_pos(s, c->pubkey, &cp) && cp.has;
        if (!have) {
            lv_label_set_text(s_comp_dist, "No position for this contact");
            lv_label_set_text(s_comp_brg, "Waiting for an advert, telemetry or Find My fix.");
            lv_label_set_text(s_comp_age, "No location yet");
        } else if (!my_position(s, &mla, &mlo)) {
            lv_label_set_text(s_comp_dist, "Your position is unknown");
            lv_label_set_text(s_comp_brg, "Need a companion GPS fix (or a set advert position).");
            char age[48], line[96];
            contact_pos_fmt_age(&cp, age, sizeof(age));
            snprintf(line, sizeof(line), "Their position %s (%s)", age, contact_pos_source(&cp));
            lv_label_set_text(s_comp_age, line);
        } else {
            double d = dist_km(mla, mlo, cp.lat_e6 / 1e6, cp.lon_e6 / 1e6) * 1000.0;
            double brg = bearing_deg(mla, mlo, cp.lat_e6 / 1e6, cp.lon_e6 / 1e6);
            char ds[32], bs[72];
            nav_fmt_dist(d, ds, sizeof(ds));
            lv_label_set_text(s_comp_dist, ds);
            snprintf(bs, sizeof(bs), "Bearing %.0f°  (%s)", brg,
                     compass(mla, mlo, cp.lat_e6 / 1e6, cp.lon_e6 / 1e6));
            lv_label_set_text(s_comp_brg, bs);
            char age[48], line[96];
            contact_pos_fmt_age(&cp, age, sizeof(age));
            snprintf(line, sizeof(line), "Their position %s (%s)", age, contact_pos_source(&cp));
            lv_label_set_text(s_comp_age, line);
        }
    }
    if (s_hdg_ok)
        lv_label_set_text(s_comp_up, "Up: direction of travel (course over ground)");
    else
        lv_label_set_text(s_comp_up, "Up: North  —  no heading (stationary or no fix)");
    if (s_comp_follow) {
        const char* t = map_follow_leader() ? "Stop following" : "Follow on map";
        lv_label_set_text(lv_obj_get_child(s_comp_follow, 0), t);
    }
}

static void compass_follow_cb(lv_event_t*)
{
    if (!s_comp_has) return;
    map_set_nav_target(s_comp_key);
    if (map_follow_leader()) {
        map_set_follow_leader(false);
        mark();
        return;
    }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (map_set_follow_leader(true)) go(V_MAP);
    else {
        toast("Cannot follow", "Need a position for you and for this contact.");
        mark();
    }
}

static void compass_make(void)
{
    if (s_comp_root) return;
    if (!s_list) return;
    lv_obj_t* scr = lv_obj_get_parent(s_list);
    s_comp_root = box(scr, C_BG);
    lv_obj_set_width(s_comp_root, LV_PCT(100));
    lv_obj_set_flex_grow(s_comp_root, 1);
    lv_obj_set_flex_flow(s_comp_root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(s_comp_root, 16, 0);
    lv_obj_set_style_pad_ver(s_comp_root, 8, 0);
    lv_obj_set_style_pad_row(s_comp_root, 6, 0);
    lv_obj_add_flag(s_comp_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_comp_root, LV_OBJ_FLAG_SCROLLABLE);

    s_comp_name = label(s_comp_root, "", FONT_ROW, C_INK);
    lv_obj_set_width(s_comp_name, LV_PCT(100));
    lv_obj_set_style_text_align(s_comp_name, LV_TEXT_ALIGN_CENTER, 0);

    s_comp_rose = lv_obj_create(s_comp_root);
    lv_obj_set_width(s_comp_rose, LV_PCT(100));
    lv_obj_set_flex_grow(s_comp_rose, 1);
    lv_obj_set_style_bg_opa(s_comp_rose, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_comp_rose, 0, 0);
    lv_obj_remove_flag(s_comp_rose, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_comp_rose, compass_draw_cb, LV_EVENT_DRAW_POST, nullptr);

    s_comp_dist = label(s_comp_root, "", FONT_TITLE, C_INK);
    lv_obj_set_width(s_comp_dist, LV_PCT(100));
    lv_obj_set_style_text_align(s_comp_dist, LV_TEXT_ALIGN_CENTER, 0);
    s_comp_brg = label(s_comp_root, "", FONT_BODY, C_INK);
    lv_obj_set_width(s_comp_brg, LV_PCT(100));
    lv_obj_set_style_text_align(s_comp_brg, LV_TEXT_ALIGN_CENTER, 0);
    s_comp_age = label(s_comp_root, "", FONT_META, C_MID);
    lv_obj_set_width(s_comp_age, LV_PCT(100));
    lv_obj_set_style_text_align(s_comp_age, LV_TEXT_ALIGN_CENTER, 0);
    s_comp_up = label(s_comp_root, "", FONT_SMALL, C_MID);
    lv_obj_set_width(s_comp_up, LV_PCT(100));
    lv_obj_set_style_text_align(s_comp_up, LV_TEXT_ALIGN_CENTER, 0);

    s_comp_follow = make_btn(s_comp_root, "Follow on map", 420, 64, C_BLUE, 0xFFFFFF, compass_follow_cb, nullptr, FONT_ROW);
    lv_obj_set_style_radius(s_comp_follow, 24, 0);
    lv_obj_set_align(s_comp_follow, LV_ALIGN_BOTTOM_MID);
}

static void compass_set_visible(bool on)
{
    compass_make();
    if (!s_comp_root) return;
    if (on) lv_obj_remove_flag(s_comp_root, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_comp_root, LV_OBJ_FLAG_HIDDEN);
}

static void compass_tick(const app_snapshot_t* s)
{
    if (s_view != V_COMPASS || !s) return;
    compass_labels(s);
    if (s_comp_rose) lv_obj_invalidate(s_comp_rose);
}

static void compass_open_key(const uint8_t key[32])
{
    nav_set_key(key);
    go(V_COMPASS);
}

void ui_compass_open(const uint8_t key[32])
{
    compass_open_key(key);
}

bool ui_follow_leader_open(const uint8_t key[32])
{
    nav_set_key(key);
    if (map_set_follow_leader(true)) { go(V_MAP); return true; }
    toast("Cannot follow", "Need a position for you and for this contact.");
    return false;
}

static void act_compass(int)
{
    compass_open_key(s_menu_key);
}

static void act_follow_leader(int)
{
    ui_follow_leader_open(s_menu_key);
}

static void exp_compass_cb(lv_event_t* e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (idx < 0 || idx >= snap.n_contacts) return;
    compass_open_key(snap.contacts[idx].pubkey);
}

static void exp_lead_cb(lv_event_t* e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (idx < 0 || idx >= snap.n_contacts) return;
    nav_set_key(snap.contacts[idx].pubkey);
    if (map_set_follow_leader(true)) go(V_MAP);
    else toast("Cannot follow", "Need a position for you and for this contact.");
}

static void gps_open(int)
{
    if (ble_transport_gps_state() == 2) ble_transport_refresh_gps();
    go(V_GPS);
}

static void gps_send_cb(lv_event_t*)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (!online(&snap)) { toast("Not connected", "Connect the companion radio first."); return; }
    if (!snap.self.tel_gps || !(snap.self.tel_lat_e6 || snap.self.tel_lon_e6)) {
        ble_transport_refresh_gps();
        toast("No GPS fix", "The companion radio has not reported a live position yet.");
        return;
    }
    if (s_gps_adv_step) return;
    uint32_t g = 0;
    ble_transport_op_result(&g);
    s_gps_adv_gen = g;
    s_gps_adv_noloc = (snap.self.other_have && snap.self.adv_loc == 0);
    s_gps_adv_step = 1;
    ble_transport_set_position(snap.self.tel_lat_e6, snap.self.tel_lon_e6);
    flash("Setting position, then sending a flood advert...");
    mark();
}

static uint8_t s_gps_pick_key[8][32];
static int     s_gps_pick_n;
static int     s_gps_pick_follow; /* 0 = compass, 1 = follow-the-leader */
static void gps_pick_one(int i)
{
    if (i < 0 || i >= s_gps_pick_n) return;
    if (s_gps_pick_follow) ui_follow_leader_open(s_gps_pick_key[i]);
    else compass_open_key(s_gps_pick_key[i]);
}
static void gps_pick_menu(int follow)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    sheet_item_t it[10];
    int n = 0;
    s_gps_pick_n = 0;
    s_gps_pick_follow = follow ? 1 : 0;
    for (int i = 0; i < snap.n_contacts && s_gps_pick_n < 8; ++i) {
        const contact_t* c = &snap.contacts[i];
        contact_pos_t pp;
        if (!contact_best_pos(&snap, c->pubkey, &pp) || !pp.has) continue;
        memcpy(s_gps_pick_key[s_gps_pick_n], c->pubkey, 32);
        char l[56];
        snprintf(l, sizeof(l), LV_SYMBOL_GPS "   %s", c->name[0] ? c->name : "Contact");
        it[n++] = item(l, gps_pick_one, s_gps_pick_n);
        s_gps_pick_n++;
    }
    if (!n) {
        toast(follow ? "No one to follow" : "No one to navigate to",
              "No contact has shared a position yet.");
        return;
    }
    it[n++] = item("Cancel", nullptr);
    if (follow)
        sheet_open("Follow on map", "Opens the map and keeps you and that contact in view.", it, n);
    else
        sheet_open("Navigate to", "Opens the compass for that contact.", it, n);
}

static void gps_follow_me_cb(lv_event_t*)
{
    map_set_follow_me(!map_follow_me());
    if (map_follow_me()) go(V_MAP);
    else mark();
}

#ifdef UI_HAS_MBUS
static lv_obj_t* s_gps_src_btn[3];
static lv_obj_t* s_gps_active_lbl;
static lv_obj_t* s_gps_mod_lbl;
static lv_obj_t* s_gps_pos_title;
static lv_obj_t* s_gps_pos_meta;
static lv_obj_t* s_gps_hdg_title;
static lv_obj_t* s_gps_sat_title;
static lv_obj_t* s_gps_sat_meta;

static lv_obj_t* gps_row_title(lv_obj_t* r)
{
    lv_obj_t* col = r ? lv_obj_get_child(r, 1) : nullptr;
    return col ? lv_obj_get_child(col, 0) : nullptr;
}
static lv_obj_t* gps_row_meta(lv_obj_t* r)
{
    lv_obj_t* col = r ? lv_obj_get_child(r, 1) : nullptr;
    return col && lv_obj_get_child_count(col) > 1 ? lv_obj_get_child(col, 1) : nullptr;
}

static void gps_src_paint_btns(void)
{
    int cur = m5_gps_source();
    for (int i = 0; i < 3; ++i) {
        lv_obj_t* b = s_gps_src_btn[i];
        if (!b) continue;
        bool on = (i == cur);
        lv_obj_set_style_bg_color(b, lv_color_hex(on ? C_BLUE : C_SURF), 0);
        lv_obj_t* lab = lv_obj_get_child(b, 0);
        if (lab) lv_obj_set_style_text_color(lab, lv_color_hex(on ? 0xFFFFFF : C_INK), 0);
    }
}

/* In-place GPS page text. Call ≤1 Hz; set_lbl no-ops when unchanged. */
static void gps_page_paint(const app_snapshot_t* s)
{
    if (!s || s_view != V_GPS) return;
    const self_info_t* me = &s->self;
    int pref = m5_gps_source();
    int act = m5_gps_active_source();
    const char* act_n = m5_gps_source_name(act);
    char t[96], m[160];

    if (s_gps_active_lbl) {
        if (pref == M5_GPS_SRC_AUTO)
            snprintf(t, sizeof(t), "Active: %s (Auto)", act_n);
        else
            snprintf(t, sizeof(t), "Active: %s", act_n);
        set_lbl(s_gps_active_lbl, t);
    }
    if (s_gps_mod_lbl) {
        m5_gps_status_line(t, sizeof(t));
        set_lbl(s_gps_mod_lbl, t);
    }

    double dla, dlo;
    bool have = my_position(s, &dla, &dlo);
    int32_t la = have ? (int32_t)lround(dla * 1e6) : 0;
    int32_t lo = have ? (int32_t)lround(dlo * 1e6) : 0;
    s_gps_lat = la;
    s_gps_lon = lo;
    if (s_gps_pos_title) {
        if (have) snprintf(t, sizeof(t), "%.5f, %.5f", dla, dlo);
        else if (act == M5_GPS_SRC_LOCAL) snprintf(t, sizeof(t), "Waiting for a local fix");
        else snprintf(t, sizeof(t), "Position not available");
        set_lbl(s_gps_pos_title, t);
    }
    if (s_gps_pos_meta) {
        m5_gps_info_t loc = {};
        m5_gps_get(&loc);
        if (act == M5_GPS_SRC_LOCAL && me->tel_gps) {
            snprintf(m, sizeof(m), "Local M5 GPS  -  altitude %.0f m", me->tel_alt_cm / 100.0);
        } else if (act == M5_GPS_SRC_LOCAL) {
            snprintf(m, sizeof(m), "Local M5 GPS  -  no fix yet");
        } else if (me->tel_gps) {
            uint32_t age = me->tel_up_s ? (up_s() >= me->tel_up_s ? up_s() - me->tel_up_s : 0) : 0;
            snprintf(m, sizeof(m), "Live companion GPS  -  altitude %.0f m  -  %u s old",
                     me->tel_alt_cm / 100.0, (unsigned)age);
        } else if (me->gps == 2 && me->tel_have) {
            snprintf(m, sizeof(m), "No GPS position in telemetry yet (no fix?)");
        } else if (have) {
            snprintf(m, sizeof(m), "From the radio's advert settings (not a live fix)");
        } else {
            snprintf(m, sizeof(m), "Waiting for a companion GPS fix");
        }
        set_lbl(s_gps_pos_meta, m);
    }
    if (s_gps_hdg_title) {
        if (s_hdg_ok) snprintf(t, sizeof(t), "Heading %.0f°  (course over ground)", (double)s_hdg_deg);
        else snprintf(t, sizeof(t), "No heading");
        set_lbl(s_gps_hdg_title, t);
    }
    if (s_gps_sat_title || s_gps_sat_meta) {
        m5_gps_info_t loc = {};
        m5_gps_get(&loc);
        if (s_gps_sat_title) {
            if (act == M5_GPS_SRC_LOCAL && loc.present) {
                const char* fix = !loc.fix ? "no fix" : loc.dim == 2 ? "fix 2D" : loc.dim == 3 ? "fix 3D" : "fix";
                snprintf(t, sizeof(t), "%d sat%s, %s, HDOP %.1f, quality %d",
                         loc.sats, loc.sats == 1 ? "" : "s", fix, (double)loc.hdop, loc.quality);
            } else if (me->time_sync > 1700000000) {
                time_t tt = me->time_sync; struct tm lt; localtime_r(&tt, &lt);
                strftime(t, sizeof(t), "Clock last synced %H:%M:%S", &lt);
            } else {
                snprintf(t, sizeof(t), "Last sync: never");
            }
            set_lbl(s_gps_sat_title, t);
        }
        if (s_gps_sat_meta) {
            if (act == M5_GPS_SRC_LOCAL && loc.present)
                snprintf(m, sizeof(m), "From the M5 GPS v2.1 module");
            else
                snprintf(m, sizeof(m), "Satellites, HDOP, fix quality: not provided by the radio");
            set_lbl(s_gps_sat_meta, m);
        }
    }
}

static void gps_src_cb(lv_event_t* e)
{
    int src = (int)(intptr_t)lv_event_get_user_data(e);
    if (m5_gps_source() == src) return;
    m5_gps_set_source(src);
    gps_src_paint_btns();
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    gps_page_paint(&snap);
}

static void gps_src_row(void)
{
    section("SOURCE");
    lv_obj_t* row = box(s_list, C_BG);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_ver(row, 8, 0);
    lv_obj_set_style_pad_column(row, 10, 0);
    static const char* names[] = { "Auto", "Local", "Companion" };
    for (int i = 0; i < 3; ++i)
        s_gps_src_btn[i] = make_btn(row, names[i], 200, 64, C_SURF, C_INK, gps_src_cb, (void*)(intptr_t)i);
    gps_src_paint_btns();
    lv_obj_t* st = list_row(MC_ADV_SENSOR, "Active: Auto", "not detected", nullptr, 0, nullptr, 0, false);
    s_gps_active_lbl = gps_row_title(st);
    s_gps_mod_lbl = gps_row_meta(st);
}
#endif

static void view_gps(const app_snapshot_t* s)
{
#ifdef UI_HAS_MBUS
    s_gps_src_btn[0] = s_gps_src_btn[1] = s_gps_src_btn[2] = nullptr;
    s_gps_active_lbl = s_gps_mod_lbl = s_gps_pos_title = s_gps_pos_meta = nullptr;
    s_gps_hdg_title = s_gps_sat_title = s_gps_sat_meta = nullptr;
    gps_src_row();
#endif
    const self_info_t* me = &s->self;
    section("GPS");
    const char* st = me->gps == 2 ? "Companion GPS on" : me->gps == 1 ? "Companion GPS fitted, switched off"
                     : me->gps == 0 ? "No GPS on the companion radio" : "Checking the companion radio...";
    char tm[64], ts[24] = "--:--";
    time_t now = time(nullptr);
    if (now > 1700000000) { struct tm lt; localtime_r(&now, &lt); strftime(ts, sizeof(ts), "%H:%M", &lt); }
    const char* src = me->time_src == 2 ? "GPS via radio" : me->time_src == 1 ? "radio clock" : "not set";
    snprintf(tm, sizeof(tm), "Time %s  (%s)", ts, src);
    list_row(MC_ADV_SENSOR, st, tm, nullptr, 0, nullptr, 0, false);

    char a[64], b[96];
    int32_t la = 0, lo = 0;
    double dla, dlo;
    bool have = my_position(s, &dla, &dlo);
    if (have) { la = (int32_t)lround(dla * 1e6); lo = (int32_t)lround(dlo * 1e6); }
    s_gps_lat = la;
    s_gps_lon = lo;
    if (have) snprintf(a, sizeof(a), "%.5f, %.5f", dla, dlo);
    else snprintf(a, sizeof(a), "Position not available");
    if (me->tel_gps) {
        uint32_t age = me->tel_up_s ? (up_s() >= me->tel_up_s ? up_s() - me->tel_up_s : 0) : 0;
        snprintf(b, sizeof(b), "Live companion GPS  -  altitude %.0f m  -  %u s old",
                 me->tel_alt_cm / 100.0, (unsigned)age);
    } else if (me->gps == 2 && me->tel_have) snprintf(b, sizeof(b), "No GPS position in telemetry yet (no fix?)");
    else if (have) snprintf(b, sizeof(b), "From the radio's advert settings (not a live fix)");
    else snprintf(b, sizeof(b), "Waiting for a companion GPS fix");
    lv_obj_t* posr = list_row(MC_ADV_CHAT, a, b, nullptr, 0, nullptr, 0, false);
#ifdef UI_HAS_MBUS
    s_gps_pos_title = gps_row_title(posr);
    s_gps_pos_meta = gps_row_meta(posr);
#else
    (void)posr;
#endif

    char hdg[96], h2[160];
    if (s_hdg_ok) snprintf(hdg, sizeof(hdg), "Heading %.0f°  (course over ground)", (double)s_hdg_deg);
    else snprintf(hdg, sizeof(hdg), "No heading");
    snprintf(h2, sizeof(h2), "No magnetometer: heading needs movement between GPS fixes (about 10 m). Polled every %d s while this screen is open.", GPS_FAST_POLL_S);
    lv_obj_t* hdgr = list_row(MC_ADV_SENSOR, hdg, h2, nullptr, 0, nullptr, 0, false);
#ifdef UI_HAS_MBUS
    s_gps_hdg_title = gps_row_title(hdgr);
#else
    (void)hdgr;
#endif

    char cbuf[96], d[64] = "Last sync: never";
    snprintf(cbuf, sizeof(cbuf), "Satellites, HDOP, fix quality: not provided by the radio");
    if (me->time_sync > 1700000000) {
        time_t t = me->time_sync; struct tm lt; localtime_r(&t, &lt);
        strftime(d, sizeof(d), "Clock last synced %H:%M:%S", &lt);
    }
    lv_obj_t* satr = list_row(MC_ADV_SENSOR, d, cbuf, nullptr, 0, nullptr, 0, false);
#ifdef UI_HAS_MBUS
    s_gps_sat_title = gps_row_title(satr);
    s_gps_sat_meta = gps_row_meta(satr);
    gps_page_paint(s);
#else
    (void)satr;
#endif

    bool fix = me->tel_gps && (me->tel_lat_e6 || me->tel_lon_e6) && online(s);
    lv_obj_t* row = box(s_list, C_BG);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(row, 10, 0);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_set_style_pad_ver(row, 8, 0);
    if (have) make_btn(row, LV_SYMBOL_GPS "  Show on map", 300, 72, C_BLUE, 0xFFFFFF, gps_map_cb, nullptr);
    make_btn(row, map_follow_me() ? "Stop follow-me" : "Follow me on the map", 320, 72, map_follow_me() ? C_BLUE : C_SURF,
             map_follow_me() ? 0xFFFFFFu : (uint32_t)C_INK, gps_follow_me_cb, nullptr);
    lv_obj_t* send = make_btn(row, s_gps_adv_step ? "Sending advert..." : LV_SYMBOL_WIFI "  Send my position",
                              360, 72, fix && !s_gps_adv_step ? C_BLUE : C_SURF,
                              fix && !s_gps_adv_step ? 0xFFFFFFu : (uint32_t)C_MID,
                              gps_send_cb, nullptr);
    if (!fix || s_gps_adv_step) {
        lv_obj_add_state(send, LV_STATE_DISABLED);
        lv_obj_remove_flag(send, LV_OBJ_FLAG_CLICKABLE);
    }
    if (me->gps == 1) make_btn(row, "Turn GPS on", 260, 72, C_SURF, C_INK, gps_on_cb, nullptr);
    else if (me->gps == 2) make_btn(row, "Turn GPS off", 260, 72, C_SURF, C_INK, gps_off_cb, nullptr);
    make_btn(row, LV_SYMBOL_GPS "  Navigate to...", 300, 72, C_SURF, C_INK, [](lv_event_t*) { gps_pick_menu(0); }, nullptr);
    make_btn(row, LV_SYMBOL_GPS "  Follow on map...", 320, 72, C_SURF, C_INK, [](lv_event_t*) { gps_pick_menu(1); }, nullptr);
    if (s_comp_has) make_btn(row, "Open compass", 260, 72, C_SURF, C_INK, [](lv_event_t*) { go(V_COMPASS); }, nullptr);
}

static void gps_map_cb(lv_event_t*)
{
    if (s_gps_lat || s_gps_lon) { map_focus(s_gps_lat / 1e6, s_gps_lon / 1e6); go(V_MAP); }
}
static void gps_on_cb(lv_event_t*) { ble_transport_set_gps(true); flash("GPS on requested"); }
static void gps_off_cb(lv_event_t*) { ble_transport_set_gps(false); flash("GPS off requested"); }
