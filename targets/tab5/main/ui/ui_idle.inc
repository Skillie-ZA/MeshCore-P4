// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/* After 5 minutes of no touch (default; saved idl_st values below 300 s are
 * migrated up to 300 s), show the last received message's route on the
 * full-screen map, with a small message card. A new incoming message
 * switches the route and card live, clears any manual zoom or originator
 * centre, and re-fits the whole route. Any touch
 * or key returns to the screen the user was on, except the footer tools
 * (zoom, centre-on-originator, map-source, toggle interpolated unknown hops, and lock).
 * The Live View tab
 * reuses this same chrome (card, footer icons, involved nodes only) but does
 * not dismiss on touch; Back on the footer leaves it. A padlock on both
 * screens locks the view: touches do not close the saver or pan or zoom,
 * and only a long-press on the padlock unlocks it. Live updates keep
 * running while it is locked. Travel lock and
 * the PIN page skip the screensaver path. Dim-after-idle (Settings >
 * Display) still runs on its own timer. The map object is reused: no
 * second tile grid, and the card is created once. */

enum { IDL_OFF = 0, IDL_SHOW };

static int       s_idl;
static int       s_live; /* 1 = Live View tab is showing this same route chrome */
static lv_obj_t* s_idl_root;
static lv_obj_t* s_idl_card;
static lv_obj_t* s_idl_pack; /* compact card + lazy status, not the full overlay */
static lv_obj_t* s_lazy_bn_live;
static lv_obj_t* s_lazy_bn_chat;
static int64_t   s_lazy_holdoff_us; /* ignore stop-taps just after Start */
static lv_obj_t* s_idl_from;
static lv_obj_t* s_idl_where;
static lv_obj_t* s_idl_txt;
static lv_obj_t* s_idl_meta;
static lv_obj_t* s_idl_zin;
static lv_obj_t* s_idl_zout;
static lv_obj_t* s_idl_orig;
static lv_obj_t* s_idl_src; /* map source (same layers icon and menu as Map / Find My) */
static lv_obj_t* s_idl_uncert; /* toggle interpolated unknown hops: no-entry + '?' */
static lv_obj_t* s_idl_zzz;  /* lazy discover */
static lv_obj_t* s_idl_lock;  /* padlock: click to lock, long-press to unlock */
static lv_obj_t* s_idl_foot;  /* saver footer bar; Live View uses the main footer */
static lv_obj_t* s_idl_badge; /* small "Locked" chip, top right */
static lv_obj_t* s_live_ft_slot; /* FTG_LIVE mid-group, set from build_nav */
static uint32_t  s_idl_msg;
static uint16_t  s_idl_start_s = 300; /* from NVS idl_st; values below 300 s migrate to 300 */

static bool idle_up(void) { return s_idl != IDL_OFF; }
static bool live_up(void) { return s_live != 0; }
static bool on_live_chrome(void) { return s_live != 0 || idle_up(); }

static lv_obj_t* s_zzz_bound[4];
static int       s_n_zzz_bound;
static void idle_fab_theme(lv_obj_t* b);
static void idle_tool_eat(lv_event_t* e);
static void lazy_bn_tick(void);
static void lazy_bn_text(char* t, size_t n, const rc_lazy_status_t* st);

static char s_lazy_look[24];

static void lazy_label(char* t, size_t n)
{
    rc_lazy_status_t st = {};
    route_cache_lazy_status(&st);
    if (!st.running) snprintf(t, n, "zzz");
    else {
        int m = (st.left_s + 59) / 60;
        if (m < 1) m = 1;
        snprintf(t, n, "zzz %d %dm", st.asked, m);
    }
}

static void lazy_paint_btn(lv_obj_t* b)
{
    if (!b) return;
    rc_lazy_status_t st = {};
    route_cache_lazy_status(&st);
    lv_obj_t* lab = lv_obj_get_child(b, 0);
    char t[24];
    lazy_label(t, sizeof(t));
    if (lab) {
        set_lbl(lab, t);
        lv_obj_set_style_text_align(lab, LV_TEXT_ALIGN_CENTER, 0);
    }
    if (st.running) {
        lv_obj_set_style_bg_color(b, lv_color_hex(C_BLUE), 0);
        lv_obj_set_style_text_color(b, lv_color_hex(0xFFFFFF), 0);
        if (lab) lv_obj_set_style_text_color(lab, lv_color_hex(0xFFFFFF), 0);
    } else if (b == s_idl_zzz) {
        idle_fab_theme(b);
    } else {
        /* Map FAB uses C_BG / C_INK, not the footer theme. */
        lv_obj_set_style_bg_color(b, lv_color_hex(C_BG), 0);
        lv_obj_set_style_text_color(b, lv_color_hex(C_INK), 0);
        if (lab) lv_obj_set_style_text_color(lab, lv_color_hex(C_INK), 0);
    }
}

void ui_lazy_discover_bind(void* btn)
{
    lv_obj_t* b = (lv_obj_t*)btn;
    if (!b) return;
    for (int i = 0; i < s_n_zzz_bound; ++i) if (s_zzz_bound[i] == b) { lazy_paint_btn(b); return; }
    if (s_n_zzz_bound < 4) s_zzz_bound[s_n_zzz_bound++] = b;
    lazy_paint_btn(b);
}

/* Live View / the screensaver also live on layer_top (same layer as sheets).
 * A later move_foreground of that overlay was covering the Lazy discover
 * confirm sheet and looking like it had closed after a few seconds. Only
 * restack when something is actually above the object (no extra invalidate). */
static lv_obj_t* s_lazy_panel;
static lv_obj_t* s_lazy_panel_txt;
static lv_obj_t* s_lazy_panel_stop;
static bool      s_lazy_panel_want; /* user has not hidden the card this run */
static char      s_lazy_panel_look[160];

static void layer_raise(lv_obj_t* o)
{
    if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    lv_obj_t* top = lv_layer_top();
    if (!top) return;
    if (lv_obj_get_parent(o) != top) lv_obj_set_parent(o, top);
    int n = (int)lv_obj_get_child_count(top);
    if (n > 0 && lv_obj_get_child(top, n - 1) == o) return;
    lv_obj_move_foreground(o);
}

static void overlay_keep_up(void)
{
    if (s_lazy_panel) layer_raise(s_lazy_panel);
    /* sheet_open() cards only (already on layer_top). Do not steal a Find My
     * Details view, which reuses s_sheet but lives on the screen. */
    if (s_sheet && lv_obj_get_parent(s_sheet) == lv_layer_top()) layer_raise(s_sheet);
}

static void lazy_panel_hide(void)
{
    s_lazy_panel_want = false;
    if (s_lazy_panel && !lv_obj_has_flag(s_lazy_panel, LV_OBJ_FLAG_HIDDEN))
        lv_obj_add_flag(s_lazy_panel, LV_OBJ_FLAG_HIDDEN);
    s_lazy_panel_look[0] = 0;
}

/* Hide / X closes the card only. The neighbours crawl keeps running until
 * the user taps zzz (or Stop), there are no targets left, or the hour is up. */
static void lazy_panel_hide_cb(lv_event_t* e)
{
    lv_event_stop_bubbling(e);
    lazy_panel_hide();
}

static void lazy_panel_stop_cb(lv_event_t* e)
{
    lv_event_stop_bubbling(e);
    if (route_cache_lazy_running()) {
        route_cache_lazy_stop();
        s_lazy_look[0] = 0;
        flash("Lazy discover stopped");
    }
    lazy_panel_hide();
    /* Button labels are refreshed by the next tick. */
}

static void lazy_panel_make(void)
{
    if (s_lazy_panel) return;
    int w = M_SCREEN_W - 32;
    if (w > 560) w = 560;
    if (w < 240) w = M_SCREEN_W - 16;
    lv_obj_t* c = lv_obj_create(lv_layer_top());
    lv_obj_set_size(c, w, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(c, lv_color_hex(C_SURF), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c, 16, 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_pad_hor(c, 14, 0);
    lv_obj_set_style_pad_ver(c, 10, 0);
    lv_obj_set_style_pad_row(c, 8, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_shadow_width(c, 16, 0);
    lv_obj_set_style_shadow_opa(c, LV_OPA_30, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c, idle_tool_eat, LV_EVENT_PRESSED, nullptr);
    lv_obj_align(c, LV_ALIGN_TOP_MID, 0, M_HUD_H + 8);

    lv_obj_t* head = lv_obj_create(c);
    lv_obj_remove_style_all(head);
    lv_obj_set_size(head, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(head, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* title = lv_label_create(head);
    lv_label_set_text(title, "Lazy discover");
    lv_obj_set_style_text_font(title, FONT_ROW, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(C_INK), 0);
    lv_obj_set_flex_grow(title, 1);
    lv_obj_t* xb = lv_button_create(head);
    plain(xb, C_SURF);
    lv_obj_set_size(xb, 44, 44);
    lv_obj_add_event_cb(xb, lazy_panel_hide_cb, LV_EVENT_CLICKED, nullptr);
    label(xb, LV_SYMBOL_CLOSE, FONT_ROW, C_MID);

    lv_obj_t* txt = lv_label_create(c);
    lv_obj_set_width(txt, LV_PCT(100));
    lv_obj_set_style_text_font(txt, FONT_SMALL, 0);
    lv_obj_set_style_text_color(txt, lv_color_hex(C_INK), 0);
    lv_label_set_long_mode(txt, LV_LABEL_LONG_WRAP);
    lv_label_set_text(txt, "");
    s_lazy_panel_txt = txt;

    lv_obj_t* row = lv_obj_create(c);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* hide = lv_button_create(row);
    plain(hide, C_LINE);
    lv_obj_set_size(hide, LV_SIZE_CONTENT, 44);
    lv_obj_set_style_pad_hor(hide, 16, 0);
    lv_obj_set_style_radius(hide, 12, 0);
    lv_obj_add_event_cb(hide, lazy_panel_hide_cb, LV_EVENT_CLICKED, nullptr);
    label(hide, "Hide", FONT_META, C_INK);

    lv_obj_t* stop = lv_button_create(row);
    plain(stop, C_RED);
    lv_obj_set_size(stop, LV_SIZE_CONTENT, 44);
    lv_obj_set_style_pad_hor(stop, 16, 0);
    lv_obj_set_style_radius(stop, 12, 0);
    lv_obj_add_event_cb(stop, lazy_panel_stop_cb, LV_EVENT_CLICKED, nullptr);
    label(stop, "Stop", FONT_META, 0xFFFFFF);
    s_lazy_panel_stop = stop;

    lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
    s_lazy_panel = c;
}

static void lazy_panel_tick(void)
{
    rc_lazy_status_t st = {};
    route_cache_lazy_status(&st);
    if (!s_lazy_panel_want) {
        if (s_lazy_panel && !lv_obj_has_flag(s_lazy_panel, LV_OBJ_FLAG_HIDDEN))
            lv_obj_add_flag(s_lazy_panel, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lazy_panel_make();
    char t[160];
    if (st.running) {
        lazy_bn_text(t, sizeof(t), &st);
    } else {
        snprintf(t, sizeof(t), "Finished after %d request%s. The scan has stopped. Hide this, or start again from zzz.",
                 st.asked, st.asked == 1 ? "" : "s");
    }
    if (s_lazy_panel_txt && strcmp(s_lazy_panel_look, t) != 0) {
        snprintf(s_lazy_panel_look, sizeof(s_lazy_panel_look), "%s", t);
        set_lbl(s_lazy_panel_txt, t);
    }
    if (s_lazy_panel_stop) {
        bool show_stop = st.running;
        bool hid = lv_obj_has_flag(s_lazy_panel_stop, LV_OBJ_FLAG_HIDDEN);
        if (show_stop && hid) lv_obj_remove_flag(s_lazy_panel_stop, LV_OBJ_FLAG_HIDDEN);
        else if (!show_stop && !hid) lv_obj_add_flag(s_lazy_panel_stop, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_lazy_panel && lv_obj_has_flag(s_lazy_panel, LV_OBJ_FLAG_HIDDEN))
        lv_obj_remove_flag(s_lazy_panel, LV_OBJ_FLAG_HIDDEN);
}

void ui_lazy_discover_tick(void)
{
    lazy_bn_tick();
    lazy_panel_tick();
    overlay_keep_up();
    char t[24];
    lazy_label(t, sizeof(t));
    if (strcmp(s_lazy_look, t) == 0) return;
    snprintf(s_lazy_look, sizeof(s_lazy_look), "%s", t);
    for (int i = 0; i < s_n_zzz_bound; ++i) {
        if (s_zzz_bound[i]) lazy_paint_btn(s_zzz_bound[i]);
    }
}

static void lazy_start_yes(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (snap.stage != CONN_ONLINE) { flash("Not connected to a radio"); return; }
    route_cache_lazy_start();
    s_lazy_holdoff_us = esp_timer_get_time() + 800000;
    s_lazy_look[0] = 0;
    s_lazy_panel_want = true; /* status card stays up; Hide does not stop the scan */
    s_lazy_panel_look[0] = 0;
    ui_lazy_discover_tick();
    flash("Lazy discover started");
}

void ui_lazy_discover_tap(void)
{
    if (route_cache_lazy_running()) {
        /* If the status card was only hidden, show it again (do not stop). */
        if (!s_lazy_panel_want) {
            s_lazy_panel_want = true;
            s_lazy_panel_look[0] = 0;
            ui_lazy_discover_tick();
            return;
        }
        /* The Start confirmation tap (or sheet-close fall-through onto zzz)
         * must not stop the run we just began. Only a later genuine tap. */
        if (esp_timer_get_time() < s_lazy_holdoff_us) return;
        route_cache_lazy_stop();
        if (s_sheet) sheet_close();
        lazy_panel_hide();
        s_lazy_look[0] = 0;
        ui_lazy_discover_tick();
        flash("Lazy discover stopped");
        return;
    }
    /* A second tap while the confirm sheet is up should close it, not reopen. */
    if (s_sheet) { sheet_close(); return; }
    sheet_item_t it[2] = {
        item("Start lazy discover", lazy_start_yes),
        item("Cancel", nullptr)
    };
    sheet_open("Lazy discover?",
               "Once a minute, for up to an hour, the radio will ask one repeater for its neighbour list. "
               "It starts with the closest, then ones that would help resolve uncertain routes. "
               "Repeaters asked in the last 6 hours are skipped. Results go only into the route cache; "
               "nothing is added to the radio's contact list. This uses airtime. "
               "A status card stays on screen: Hide leaves it running, Stop or zzz ends it.",
               it, 2);
}

static void idle_zzz_cb(lv_event_t* e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    screen_undim();
    ui_lazy_discover_tap();
}

static void idle_footer_sync(void);

/* Saver covers the whole screen and is clickable (tap-to-dismiss).
 * Live View sits in the map band between the HUD and the footer, and
 * lets taps on empty space pass through to the map and the nav bar. */
static void route_overlay_layout(bool saver)
{
    if (!s_idl_root) return;
    if (saver) {
        lv_obj_set_size(s_idl_root, LV_PCT(100), LV_PCT(100));
        lv_obj_set_pos(s_idl_root, 0, 0);
        lv_obj_add_flag(s_idl_root, LV_OBJ_FLAG_CLICKABLE);
    } else {
        int h = M_SCREEN_H - M_HUD_H - M_NAV_H;
        if (h < 120) h = 120;
        lv_obj_set_size(s_idl_root, LV_PCT(100), h);
        lv_obj_set_pos(s_idl_root, 0, M_HUD_H);
        if (!s_idl_view_lock) lv_obj_remove_flag(s_idl_root, LV_OBJ_FLAG_CLICKABLE);
        else lv_obj_add_flag(s_idl_root, LV_OBJ_FLAG_CLICKABLE);
    }
    idle_footer_sync();
}
static const mc_msg_t* idle_last_in(const app_snapshot_t* s)
{
    if (!s) return nullptr;
    for (int i = s->n_msgs - 1; i >= 0; --i) {
        const mc_msg_t* m = &s->msgs[i];
        if (is_in(m) && m->text[0]) return m;
    }
    return nullptr;
}

static int idle_sender_ci(const app_snapshot_t* s, const mc_msg_t* m)
{
    if (!s || !m) return -1;
    for (int i = 0; i < s->n_contacts; ++i) {
        if (memcmp(s->contacts[i].pubkey, m->prefix, 6) == 0) return i;
    }
    if (m->kind != MC_MSG_DM_IN && m->who[0]) {
        for (int i = 0; i < s->n_contacts; ++i)
            if (s->contacts[i].name[0] && strcmp(s->contacts[i].name, m->who) == 0)
                return i;
    }
    return -1;
}

static void idle_fab_theme(lv_obj_t* b)
{
    if (!b) return;
    /* Footer-style chip, same as the other tabs. Locked padlock is painted separately. */
    if (b == s_idl_lock && s_idl_view_lock) return;
    lv_obj_set_style_bg_color(b, lv_color_hex(C_NAV_BG), 0);
    lv_obj_t* l = lv_obj_get_child(b, 0);
    if (l && lv_obj_check_type(l, &lv_label_class))
        lv_obj_set_style_text_color(l, lv_color_hex(C_MID), 0);
}

static void idle_card_theme(void)
{
    if (!s_idl_card) return;
    lv_obj_set_style_bg_color(s_idl_card, lv_color_hex(C_SURF), 0);
    lv_obj_set_style_text_color(s_idl_from, lv_color_hex(C_INK), 0);
    lv_obj_set_style_text_color(s_idl_where, lv_color_hex(C_MID), 0);
    lv_obj_set_style_text_color(s_idl_txt, lv_color_hex(C_INK), 0);
    lv_obj_set_style_text_color(s_idl_meta, lv_color_hex(C_MID), 0);
    idle_fab_theme(s_idl_zin);
    idle_fab_theme(s_idl_zout);
    idle_fab_theme(s_idl_orig);
    idle_fab_theme(s_idl_src);
    idle_fab_theme(s_idl_uncert);
    idle_fab_theme(s_idl_lock);
    if (s_lazy_bn_live) {
        lv_obj_set_style_bg_color(s_lazy_bn_live, lv_color_hex(C_LINE), 0);
        lv_obj_t* l = lv_obj_get_child(s_lazy_bn_live, 0);
        if (l) lv_obj_set_style_text_color(l, lv_color_hex(C_INK), 0);
    }
    if (s_idl_foot) {
        lv_obj_set_style_bg_color(s_idl_foot, lv_color_hex(C_NAV_BG), 0);
        lv_obj_set_style_border_color(s_idl_foot, lv_color_hex(C_LINE), 0);
    }
}

static void idle_card_set(const app_snapshot_t* s, const mc_msg_t* m)
{
    if (!s_idl_from) return;
    if (!m) {
        set_lbl(s_idl_from, "No message yet");
        set_lbl(s_idl_where, "Waiting for a received message");
        set_lbl(s_idl_txt, "");
        set_lbl(s_idl_meta, "");
        return;
    }
    set_lbl(s_idl_from, m->who[0] ? m->who : "Unknown");
    if (m->kind == MC_MSG_DM_IN) {
        set_lbl(s_idl_where, "Direct message");
    } else {
        const char* cn = (m->chan < MC_MAX_CHANNELS && s && s->channels[m->chan].present &&
                          s->channels[m->chan].name[0]) ? s->channels[m->chan].name : "Channel";
        set_lbl(s_idl_where, cn);
    }
    set_lbl(s_idl_txt, m->text);

    char when[24], meta[96];
    fmt_time(m->ts, when, sizeof(when));
    int k = snprintf(meta, sizeof(meta), "%s", when);
    if (MC_IN_KNOWN(m->rtt_ms) && k < (int)sizeof(meta)) {
        int hops = MC_IN_HOPS(m->rtt_ms);
        if (hops == 0xFF) k += snprintf(meta + k, sizeof(meta) - k, "  ·  direct");
        else {
            if (hops < 0) hops = 0;
            if (hops > 64) hops = 64;
            k += snprintf(meta + k, sizeof(meta) - k, "  ·  %d hop%s", hops, hops == 1 ? "" : "s");
        }
    }
    if (MC_IN_HAS_SNR(m->rtt_ms) && k < (int)sizeof(meta))
        snprintf(meta + k, sizeof(meta) - k, "  ·  SNR %.1f dB", MC_IN_SNR4(m->rtt_ms) / 4.0);
    set_lbl(s_idl_meta, meta);
}

static void idle_show_msg(const app_snapshot_t* s, bool force_fit)
{
    /* Incoming traffic must not rebuild the keyboard or refit the map while
     * the user is typing a reply. */
    if (!force_fit && s_compose_overlay) return;
    const mc_msg_t* m = idle_last_in(s);
    uint32_t id = m ? m->id : 0;
    if (!force_fit && id == s_idl_msg && (s_idl == IDL_SHOW || s_live)) return;
    s_idl_msg = id;
    if (force_fit) {
        idle_card_theme();
        if (s_idl_pack) lv_obj_align(s_idl_pack, LV_ALIGN_TOP_LEFT, 16, 16);
        else if (s_idl_card) lv_obj_align(s_idl_card, LV_ALIGN_TOP_LEFT, 16, 16);
    }
    idle_card_set(s, m);
    /* Coalesce route resolve + map work to ~4 Hz so a busy channel cannot
     * starve LVGL or full-redraw the map on every packet. The card above
     * still updates immediately. */
    static int64_t s_route_us;
    int64_t now = esp_timer_get_time();
    bool refit = force_fit;
    if (!refit && now - s_route_us < 250000) return;
    s_route_us = now;
    resolved_route_t rt = {};
    int ci = -1;
    if (m) {
        resolve_msg_route_into(s, m, &rt);
        ci = idle_sender_ci(s, m);
    }
    map_saver_show(m ? &rt : nullptr, ci, 0, 0, refit);
}

static void idle_lock_paint(void);

static void idle_press_cb(lv_event_t* e)
{
    if (lv_event_get_code(e) != LV_EVENT_PRESSED) return;
    /* Footer tools are children of the root; only a press on the map itself dismisses. */
    if ((lv_obj_t*)lv_event_get_target(e) != s_idl_root) return;
    if (s_idl_view_lock) { screen_undim(); return; }
    screen_wake(false);
}

static void idle_tool_eat(lv_event_t* e)
{
    lv_event_stop_bubbling(e);
}

static lv_obj_t* lazy_bn_make(lv_obj_t* parent, int width)
{
    lv_obj_t* r = lv_obj_create(parent);
    if (width > 0) lv_obj_set_size(r, width, LV_SIZE_CONTENT);
    else lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(r, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(r, 10, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    lv_obj_set_style_pad_hor(r, 12, 0);
    lv_obj_set_style_pad_ver(r, 6, 0);
    lv_obj_set_style_min_height(r, 28, 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(r, idle_tool_eat, LV_EVENT_PRESSED, nullptr);
    lv_obj_t* l = lv_label_create(r);
    lv_obj_set_width(l, LV_PCT(100));
    lv_obj_set_style_text_font(l, FONT_SMALL, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(C_INK), 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_label_set_text(l, "");
    lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
    return r;
}

static void lazy_bn_apply(lv_obj_t* r, const char* t, bool show)
{
    if (!r) return;
    if (!show) {
        if (!lv_obj_has_flag(r, LV_OBJ_FLAG_HIDDEN))
            lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_t* l = lv_obj_get_child(r, 0);
    if (l) set_lbl(l, t);
    if (lv_obj_has_flag(r, LV_OBJ_FLAG_HIDDEN))
        lv_obj_remove_flag(r, LV_OBJ_FLAG_HIDDEN);
}

static void lazy_bn_text(char* t, size_t n, const rc_lazy_status_t* st)
{
    const char* name = st->last_name[0] ? st->last_name : "repeater";
    int total = st->asked + st->queued;
    if (total < 1) total = 1;
    if (st->asking)
        snprintf(t, n, "zzz asking %s (%d/%d, next in %ds)", name, st->asked, total, st->next_s);
    else if (st->asked == 0)
        snprintf(t, n, "zzz starting (next in %ds)", st->next_s);
    else if (st->last_n >= 0)
        snprintf(t, n, "zzz %s: %d neighbour%s (next in %ds)",
                 name, st->last_n, st->last_n == 1 ? "" : "s", st->next_s);
    else if (st->last_n == -1)
        snprintf(t, n, "zzz %s: no reply (next in %ds)", name, st->next_s);
    else
        snprintf(t, n, "zzz waiting (%d/%d, next in %ds)", st->asked, total, st->next_s);
}

static void lazy_bn_attach_chat(void)
{
    if (s_lazy_bn_chat || !s_list) return;
    lv_obj_t* scr = lv_obj_get_parent(s_list);
    if (!scr) return;
    s_lazy_bn_chat = lazy_bn_make(scr, 0);
    lv_obj_set_style_pad_hor(s_lazy_bn_chat, 16, 0);
    lv_obj_set_style_margin_left(s_lazy_bn_chat, 16, 0);
    lv_obj_set_style_margin_right(s_lazy_bn_chat, 16, 0);
    /* Sibling of the message list, not a list child (lv_obj_clean). */
    lv_obj_move_to_index(s_lazy_bn_chat, (int32_t)lv_obj_get_index(s_list) + 1);
}

static void lazy_bn_tick(void)
{
    rc_lazy_status_t st = {};
    route_cache_lazy_status(&st);
    char t[128];
    t[0] = 0;
    if (st.running) lazy_bn_text(t, sizeof(t), &st);
    bool show_live = st.running && s_idl_root && !lv_obj_has_flag(s_idl_root, LV_OBJ_FLAG_HIDDEN);
    lazy_bn_apply(s_lazy_bn_live, t, show_live);
    lazy_bn_attach_chat();
    lazy_bn_apply(s_lazy_bn_chat, t, st.running && s_view == V_CHAT);
}


static bool idle_tool_guard(lv_event_t* e)
{
    lv_event_stop_bubbling(e);
    if (s_idl_view_lock) {
        flash("Hold the padlock to unlock");
        return true;
    }
    screen_undim();
    return false;
}

static void idle_zin_cb(lv_event_t* e)
{
    if (idle_tool_guard(e)) return;
    map_saver_zoom(1);
}

static void idle_zout_cb(lv_event_t* e)
{
    if (idle_tool_guard(e)) return;
    map_saver_zoom(-1);
}

static void idle_orig_cb(lv_event_t* e)
{
    if (idle_tool_guard(e)) return;
    map_saver_centre_originator();
}

/* The source menu lives on the screen; lift it above this overlay so a tap
 * chooses a source instead of dismissing the saver. Shared tile_net setting. */
static void idle_src_raise_sheet(void) { overlay_keep_up(); }

static void idle_layers_cb(lv_event_t* e)
{
    if (idle_tool_guard(e)) return;
    tl_source_menu();
    idle_src_raise_sheet();
}

static void idle_uncert_cb(lv_event_t* e)
{
    if (idle_tool_guard(e)) return;
    map_toggle_hide_uncertain();
    if (s_idl_uncert) lv_obj_invalidate(s_idl_uncert);
}

static void idle_set_lock(bool on)
{
    s_idl_view_lock = on;
    map_set_touch_lock(on);
    /* Live View: eat map taps while locked so a pan cannot sneak through. */
    if (s_idl_root) {
        if (on || idle_up()) lv_obj_add_flag(s_idl_root, LV_OBJ_FLAG_CLICKABLE);
        else lv_obj_remove_flag(s_idl_root, LV_OBJ_FLAG_CLICKABLE);
    }
    idle_lock_paint();
    ESP_LOGI("ui", "view lock %s", on ? "on" : "off");
}

static void idle_lock_paint(void)
{
    if (s_idl_lock) {
        lv_obj_set_style_bg_color(s_idl_lock, lv_color_hex(s_idl_view_lock ? C_BLUE : C_NAV_BG), 0);
        lv_obj_invalidate(s_idl_lock);
    }
    if (s_idl_badge) {
        if (s_idl_view_lock) lv_obj_remove_flag(s_idl_badge, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_idl_badge, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_idl_badge);
    }
}

static void idle_lock_cb(lv_event_t* e)
{
    static int64_t down_us;
    static bool down, armed;
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_PRESSED) {
        lv_event_stop_bubbling(e);
        down_us = esp_timer_get_time();
        down = true;
        armed = false;
        return;
    }
    if (c == LV_EVENT_PRESSING && down && s_idl_view_lock) {
        if (!armed && (esp_timer_get_time() - down_us) / 1000 >= 500) {
            armed = true;
            if (s_idl_lock) lv_obj_set_style_bg_color(s_idl_lock, lv_color_hex(C_SURF), LV_STATE_PRESSED);
        }
        return;
    }
    if (c != LV_EVENT_RELEASED && c != LV_EVENT_PRESS_LOST) return;
    int64_t held = down ? (esp_timer_get_time() - down_us) / 1000 : 0;
    bool was_down = down;
    down = false;
    armed = false;
    if (s_idl_lock) lv_obj_set_style_bg_color(s_idl_lock, lv_color_hex(C_SURF), LV_STATE_PRESSED);
    if (!was_down || c != LV_EVENT_RELEASED) return;
    screen_undim();
    if (s_idl_view_lock) {
        if (held >= 500) idle_set_lock(false);
        else flash("Hold the padlock to unlock");
    } else {
        idle_set_lock(true);
    }
}

static void idle_footer_sync(void);

static lv_obj_t* idle_ft_btn(lv_obj_t* parent, const char* sym, lv_event_cb_t cb)
{
    lv_obj_t* b = ft_btn(parent, sym, cb, nullptr);
    lv_obj_add_event_cb(b, idle_tool_eat, LV_EVENT_PRESSED, nullptr);
    return b;
}

static void idle_footer_sync(void)
{
    if (!s_idl_foot) return;
    lv_obj_t* dest = idle_up() ? s_idl_foot : s_live_ft_slot;
    if (!dest) dest = s_idl_foot;
    lv_obj_t* btns[] = { s_idl_zin, s_idl_zout, s_idl_orig, s_idl_src, s_idl_uncert, s_idl_zzz, s_idl_lock };
    for (lv_obj_t* b : btns) {
        if (!b) continue;
        if (lv_obj_get_parent(b) != dest) lv_obj_set_parent(b, dest);
        lv_obj_set_size(b, FT_BTN_W, M_NAV_H - 10);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_set_style_radius(b, 12, 0);
        lv_obj_add_flag(b, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    }
    if (idle_up()) lv_obj_remove_flag(s_idl_foot, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_idl_foot, LV_OBJ_FLAG_HIDDEN);
    idle_lock_paint();
}


static void idle_card_cb(lv_event_t* e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    lv_event_stop_bubbling(e);
    if (s_idl_view_lock) { screen_undim(); return; }
    screen_undim();
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    const mc_msg_t* m = idle_last_in(&snap);
    if (!m) return;
    s_from_live_card = true;
    s_msg_id = m->id;
    sender_menu_msg(m);
    s_from_live_card = false; /* items already copied into the sheet */
}

static void idle_make(void)
{
    if (s_idl_root) return;
    lv_obj_t* root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_event_cb(root, idle_press_cb, LV_EVENT_PRESSED, nullptr);
    s_idl_root = root;

    int cw = M_LANDSCAPE ? 560 : (M_SCREEN_W > 48 ? M_SCREEN_W - 32 : 280);
    lv_obj_t* pack = lv_obj_create(root);
    lv_obj_remove_style_all(pack);
    lv_obj_set_size(pack, cw, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(pack, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(pack, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(pack, 8, 0);
    lv_obj_align(pack, LV_ALIGN_TOP_LEFT, 16, 16);
    lv_obj_remove_flag(pack, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(pack, LV_OBJ_FLAG_CLICKABLE);
    s_idl_pack = pack;

    lv_obj_t* card = lv_obj_create(pack);
    lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_hex(C_SURF), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_90, 0);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_pad_hor(card, 18, 0);
    lv_obj_set_style_pad_ver(card, 14, 0);
    lv_obj_set_style_shadow_width(card, 16, 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_30, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 4, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, idle_tool_eat, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(card, idle_card_cb, LV_EVENT_CLICKED, nullptr);
    s_idl_card = card;

    auto lab = [](lv_obj_t* parent, const lv_font_t* font, uint32_t col, bool wrap, int max_h) {
        lv_obj_t* l = lv_label_create(parent);
        lv_obj_set_width(l, LV_PCT(100));
        lv_obj_set_style_text_font(l, font, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
        lv_label_set_long_mode(l, wrap ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
        if (max_h > 0) lv_obj_set_style_max_height(l, max_h, 0);
        lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
        return l;
    };
    s_idl_from = lab(card, FONT_ROW, C_INK, false, 0);
    s_idl_where = lab(card, FONT_META, C_MID, false, 0);
    s_idl_txt = lab(card, FONT_BODY, C_INK, true, 4 * 28);
    s_idl_meta = lab(card, FONT_SMALL, C_MID, false, 0);
    lv_label_set_text(s_idl_from, "");
    lv_label_set_text(s_idl_where, "");
    lv_label_set_text(s_idl_txt, "");
    lv_label_set_text(s_idl_meta, "");

    s_lazy_bn_live = lazy_bn_make(pack, 0);

    /* Footer bar along the bottom: + / - / originator / source / interpolated-unknowns / lock.
     * On Live View these icons move into the main nav footer (same size, even spacing). */
    s_idl_foot = box(root, C_NAV_BG);
    lv_obj_set_size(s_idl_foot, LV_PCT(100), M_NAV_H);
    lv_obj_align(s_idl_foot, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_border_side(s_idl_foot, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(s_idl_foot, 1, 0);
    lv_obj_set_style_border_color(s_idl_foot, lv_color_hex(C_LINE), 0);
    lv_obj_set_flex_flow(s_idl_foot, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_idl_foot, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(s_idl_foot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_idl_foot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_idl_foot, idle_tool_eat, LV_EVENT_PRESSED, nullptr);

    s_idl_zin  = idle_ft_btn(s_idl_foot, LV_SYMBOL_PLUS,  idle_zin_cb);
    s_idl_zout = idle_ft_btn(s_idl_foot, LV_SYMBOL_MINUS, idle_zout_cb);
    s_idl_orig = idle_ft_btn(s_idl_foot, LV_SYMBOL_GPS,   idle_orig_cb);
    s_idl_src  = idle_ft_btn(s_idl_foot, FT_LAYERS,       idle_layers_cb);
    lv_obj_set_style_text_font(lv_obj_get_child(s_idl_src, 0), &FM_ICON_FONT_SYM, 0);
    s_idl_uncert = idle_ft_btn(s_idl_foot, "",            idle_uncert_cb);
    if (lv_obj_get_child(s_idl_uncert, 0))
        lv_obj_delete(lv_obj_get_child(s_idl_uncert, 0));
    lv_obj_add_event_cb(s_idl_uncert, map_hide_uncertain_draw, LV_EVENT_DRAW_POST, nullptr);
    s_idl_zzz = idle_ft_btn(s_idl_foot, "zzz", idle_zzz_cb);
    if (lv_obj_get_child(s_idl_zzz, 0))
        lv_obj_set_style_text_font(lv_obj_get_child(s_idl_zzz, 0), FONT_SMALL, 0);
    ui_lazy_discover_bind(s_idl_zzz);
    s_idl_lock = ft_btn(s_idl_foot, "", nullptr, nullptr);
    if (lv_obj_get_child(s_idl_lock, 0))
        lv_obj_delete(lv_obj_get_child(s_idl_lock, 0));
    lv_obj_center(lk_icon(s_idl_lock, FT_LOCK_SZ, C_MID));
    lv_obj_add_event_cb(s_idl_lock, idle_tool_eat, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(s_idl_lock, idle_lock_cb, LV_EVENT_ALL, nullptr);

    s_idl_badge = box(root, C_BLUE);
    lv_obj_set_size(s_idl_badge, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(s_idl_badge, 12, 0);
    lv_obj_set_style_pad_hor(s_idl_badge, 10, 0);
    lv_obj_set_style_pad_ver(s_idl_badge, 4, 0);
    lv_obj_align(s_idl_badge, LV_ALIGN_TOP_RIGHT, -16, 16);
    lv_obj_remove_flag(s_idl_badge, LV_OBJ_FLAG_CLICKABLE);
    label(s_idl_badge, "Locked", FONT_SMALL, 0xFFFFFF);
    lv_obj_add_flag(s_idl_badge, LV_OBJ_FLAG_HIDDEN);
}

static void idle_raise(void)
{
    if (s_idl_root) lv_obj_move_foreground(s_idl_root);
    idle_src_raise_sheet(); /* keep an open source menu above the overlay */
}

static void idle_dismiss(void)
{
    if (s_idl == IDL_OFF && !s_idl_root) return;
    s_idl = IDL_OFF;
    if (!s_live) {
        s_idl_msg = 0;
        if (s_idl_view_lock) idle_set_lock(false);
    }
    if (s_idl_root && !s_live) lv_obj_add_flag(s_idl_root, LV_OBJ_FLAG_HIDDEN);
    if (!s_live) map_saver_leave();
    if (s_live) idle_footer_sync();
    update_chrome(snapbuf());
}

static uint32_t idle_start_ms(void)
{
    uint32_t s = s_idl_start_s;
    if (!s) s = s_dim_s ? s_dim_s : 300;
    return s * 1000u;
}

static void idle_begin(const app_snapshot_t* s)
{
    idle_make();
    idle_card_theme();
    route_overlay_layout(true);
    s_idl = IDL_SHOW;
    s_idl_msg = 0;
    if (s_idl_root) {
        lv_obj_remove_flag(s_idl_root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_idl_root);
    }
    overlay_keep_up();
    update_chrome(s);
    map_saver_enter();
    idle_show_msg(s, true);
    ESP_LOGI("ui", "idle route screensaver");
}

static void live_begin(const app_snapshot_t* s)
{
    if (s_live) {
        idle_show_msg(s, false);
        return;
    }
    if (idle_up()) idle_dismiss();
    idle_make();
    idle_card_theme();
    route_overlay_layout(false);
    s_live = 1;
    s_idl_msg = 0;
    if (s_idl_root) {
        lv_obj_remove_flag(s_idl_root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_idl_root);
    }
    overlay_keep_up();
    map_saver_enter();
    idle_show_msg(s, true);
    ESP_LOGI("ui", "live view tab");
    ESP_LOGI("heap", "live begin: internal free %u KB, min %u KB, largest %u KB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
}

static void live_leave(void)
{
    if (!s_live) return;
    s_live = 0;
    s_idl_msg = 0;
    if (s_idl_view_lock) idle_set_lock(false);
    if (s_idl_root && !idle_up()) lv_obj_add_flag(s_idl_root, LV_OBJ_FLAG_HIDDEN);
    map_saver_leave();
    ESP_LOGI("heap", "live leave: internal free %u KB, min %u KB, largest %u KB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
}

static void idle_tick(const app_snapshot_t* s)
{
    if (!s) return;
    if (s_lk_blank || s_lk_on || pin_open() || s_sheet || s_compose_overlay || gf_open()) {
        if (idle_up() && (s_lk_blank || s_lk_on || pin_open())) idle_dismiss();
        if (s_sheet || s_compose_overlay || gf_open()) lv_display_trigger_activity(nullptr);
        return;
    }
    /* The Live View tab is already this same route screen; don't cover it. */
    if (s_live || s_view == V_LIVE) {
        if (s_live) idle_show_msg(s, false);
        return;
    }
    uint32_t idle = lv_display_get_inactive_time(nullptr);
    if (s_idl == IDL_OFF) {
        if (idle < idle_start_ms()) return;
        idle_begin(s);
        return;
    }
    idle_show_msg(s, false);
}

static void idle_load(void)
{
    nvs_handle_t h;
    uint16_t u16 = 0;
    bool have = false;
    if (nvs_open("mcui", NVS_READONLY, &h) == ESP_OK) {
        have = nvs_get_u16(h, "idl_st", &u16) == ESP_OK;
        nvs_close(h);
    }
    if (have && u16 >= 300) {
        s_idl_start_s = u16;
        return;
    }
    s_idl_start_s = 300;
    if (nvs_open("mcui", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u16(h, "idl_st", 300);
    nvs_commit(h);
    nvs_close(h);
    if (have) ESP_LOGI("ui", "idle start migrated %u s -> 300 s", (unsigned)u16);
}
