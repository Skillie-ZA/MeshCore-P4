// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Layout self-test (compile flag UI_SELFTEST, off in release builds).
 * USB console "selftest" steps through every screen, overlay and popup that can
 * be opened without side effects, waits for the layout to settle and walks the
 * object tree of the screen and the top layer. It logs, per step:
 *   overflow-x / overflow-y : child sticks out of a parent that cannot scroll that way
 *   offscreen               : top-level part outside the display (not inside a scroll area)
 *   zero                    : zero-size object that has children or text
 *   clipped                 : wrapped label taller than its box
 * Display only: it never sends, requests, scans, writes radio settings,
 * restarts or shuts down. Label text is logged (truncated); text areas are not.
 * "rot N" (console) stores an orientation for the next start (NVS only).
 */
#ifdef UI_SELFTEST
static volatile bool s_st_req;
extern "C" void ui_selftest_request(void) { s_st_req = true; }

static int         s_st_step = -1;
static int         s_st_total, s_st_objs, s_st_issues, s_st_logged;
static const char* s_st_name;
static char        s_st_pin_save[LK_PIN_MAX + 1];
static lv_timer_t* s_st_tm;

static bool st_is(lv_obj_t* o, const lv_obj_class_t* c) { return lv_obj_check_type(o, c); }

static void st_text(lv_obj_t* o, char* out, size_t n, int depth)
{
    out[0] = 0;
    if (st_is(o, &lv_textarea_class)) { strlcpy(out, "<textarea>", n); return; }
    if (st_is(o, &lv_label_class)) {
        const char* t = lv_label_get_text(o);
        if (t) {
            size_t j = 0;
            for (const char* p = t; *p && j + 1 < n && j < 28; ++p) out[j++] = (*p == '\n') ? ' ' : *p;
            out[j] = 0;
        }
        return;
    }
    if (depth <= 0) return;
    uint32_t cn = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < cn && !out[0]; ++i) st_text(lv_obj_get_child(o, (int32_t)i), out, n, depth - 1);
}

static void st_desc(lv_obj_t* o, char* out, size_t n)
{
    char t[40];
    st_text(o, t, sizeof(t), 3);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    const char* k = st_is(o, &lv_label_class) ? "label" : st_is(o, &lv_button_class) ? "button" : st_is(o, &lv_textarea_class) ? "textarea"
                  : st_is(o, &lv_image_class) ? "image" : st_is(o, &lv_arc_class) ? "arc" : st_is(o, &lv_line_class) ? "line" : "obj";
    snprintf(out, n, "%s'%s'[%d,%d %dx%d]", k, t, (int)a.x1, (int)a.y1,
             (int)lv_area_get_width(&a), (int)lv_area_get_height(&a));
}

static void st_issue(const char* what, lv_obj_t* o, lv_obj_t* p)
{
    s_st_issues++;
    if (s_st_logged >= 10) return;
    s_st_logged++;
    char a[96], b[96] = "";
    st_desc(o, a, sizeof(a));
    if (p) st_desc(p, b, sizeof(b));
    ESP_LOGW("selftest", "  %s %s %s%s", what, a, p ? "in " : "", b);
}

static bool st_scrolls(lv_obj_t* p, lv_dir_t d)
{
    return lv_obj_has_flag(p, LV_OBJ_FLAG_SCROLLABLE) && (lv_obj_get_scroll_dir(p) & d);
}

static void st_walk(lv_obj_t* o, bool in_scroll, bool flagged)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) || lv_obj_has_flag(o, LV_OBJ_FLAG_USER_1)) return;
    s_st_objs++;
    lv_area_t c;
    lv_obj_get_coords(o, &c);
    int w = lv_area_get_width(&c), h = lv_area_get_height(&c);
    uint32_t cn = lv_obj_get_child_count(o);
    bool lbl = st_is(o, &lv_label_class);
    bool txt = false;
    if (lbl && lv_label_get_text(o))
        for (const char* q = lv_label_get_text(o); *q; ++q) if (*q != ' ') { txt = true; break; }
    if ((w <= 0 || h <= 0) && (cn > 0 || txt)) st_issue("zero", o, lv_obj_get_parent(o));
    lv_obj_t* p = lv_obj_get_parent(o);
    if (p && p != lv_screen_active() && p != lv_layer_top() && !lv_obj_has_flag(p, LV_OBJ_FLAG_OVERFLOW_VISIBLE) &&
        !lv_obj_has_flag(o, LV_OBJ_FLAG_FLOATING) && w > 0 && h > 0) {
        lv_area_t pc;
        lv_obj_get_coords(p, &pc);
        bool row_flow = lv_obj_get_style_flex_flow(p, LV_PART_MAIN) == LV_FLEX_FLOW_ROW;
        /* sideways overflow only counts as scrolling when the parent is a row or scrolls sideways on purpose */
        bool hscroll = st_scrolls(p, LV_DIR_HOR) && (row_flow || lv_obj_get_scroll_dir(p) != LV_DIR_ALL);
        if ((c.x1 < pc.x1 - 1 || c.x2 > pc.x2 + 1) && !hscroll)
            st_issue("overflow-x", o, p);
        else if ((c.y1 < pc.y1 - 1 || c.y2 > pc.y2 + 1) && !st_scrolls(p, LV_DIR_VER))
            st_issue("overflow-y", o, p);
    }
    if (!in_scroll && !flagged && w > 0 && h > 0 && (c.x1 < -1 || c.y1 < -1 || c.x2 > M_SCREEN_W || c.y2 > M_SCREEN_H)) {
        st_issue("offscreen", o, nullptr);
        flagged = true; /* one line per subtree */
    }
    if (lbl && w > 0 && lv_label_get_long_mode(o) == LV_LABEL_LONG_MODE_WRAP) {
        const char* t = lv_label_get_text(o);
        if (t && t[0]) {
            lv_point_t sz;
            lv_text_get_size(&sz, t, lv_obj_get_style_text_font(o, LV_PART_MAIN), lv_obj_get_style_text_letter_space(o, LV_PART_MAIN),
                             lv_obj_get_style_text_line_space(o, LV_PART_MAIN), lv_obj_get_content_width(o), LV_TEXT_FLAG_NONE);
            if (sz.y > lv_obj_get_content_height(o) + 2) st_issue("clipped", o, p);
        }
    }
    bool sc = in_scroll || (lv_obj_has_flag(o, LV_OBJ_FLAG_SCROLLABLE) &&
                            (lv_obj_get_scroll_top(o) > 0 || lv_obj_get_scroll_bottom(o) > 0 ||
                             lv_obj_get_scroll_left(o) > 0 || lv_obj_get_scroll_right(o) > 0));
    for (uint32_t i = 0; i < cn; ++i) st_walk(lv_obj_get_child(o, (int32_t)i), sc, flagged);
}

static void st_check(void)
{
    if (!s_st_name) return;
    lv_obj_update_layout(lv_screen_active());
    lv_obj_update_layout(lv_layer_top());
    s_st_objs = s_st_issues = s_st_logged = 0;
    st_walk(lv_screen_active(), false, false);
    uint32_t n = lv_obj_get_child_count(lv_layer_top());
    for (uint32_t i = 0; i < n; ++i) st_walk(lv_obj_get_child(lv_layer_top(), (int32_t)i), false, false);
    s_st_total += s_st_issues;
    ESP_LOGI("selftest", "RESULT %dx%d o%u %-22s objs=%d issues=%d %s", M_SCREEN_W, M_SCREEN_H, (unsigned)g_orient, s_st_name,
             s_st_objs, s_st_issues, s_st_issues ? "CHECK" : "ok");
    if (s_view == V_CHAT || s_kbd_target) { /* chat input bar / keyboard geometry */
        bool kb = !lv_obj_has_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        int iw = lv_obj_get_width(s_input), cw = lv_obj_get_width(s_compose), kh = kb ? lv_obj_get_height(s_kb) : 0;
        bool bad = (s_view == V_CHAT && iw < M_SCREEN_W - 2) || (kb && M_LANDSCAPE && kh > M_SCREEN_H * 42 / 100);
        if (bad) s_st_total++;
        ESP_LOGI("selftest", "CHATKB %dx%d %-22s keyboard=%s kb_h=%d input_w=%d compose_w=%d screen_w=%d %s", M_SCREEN_W, M_SCREEN_H,
                 s_st_name, kb ? "shown" : "hidden", kh, iw, cw, M_SCREEN_W, bad ? "CHECK" : "ok");
    }
}

static bool s_st_fake_trk;
static void st_clean(void)
{
    if (s_st_fake_trk) { s_st_fake_trk = false; gf_close(); fm_trk_clear(); }
    if (s_lk_on) lk_unlock("self-test");
    sheet_close();
    gf_close();
    show_add(false);
    show_pin(false, false);
    s_kbd_target = nullptr;
    s_dirty = true;
}

static int st_contact(bool tools)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    for (int i = 0; i < snap.n_contacts; ++i) {
        uint8_t t = snap.contacts[i].type;
        bool is_tools = t == MC_ADV_REPEATER || t == MC_ADV_SENSOR;
        if (is_tools == tools) return i;
    }
    return -1;
}

static bool st_page(int page)
{
    int ci = st_contact(true);
    if (ci < 0) return false;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    memcpy(s_menu_key, snap.contacts[ci].pubkey, 32);
    open_page(page, s_menu_key, false); /* open only: run_page() would send the request */
    s_page_req = 0;
    s_auto_ask = false;
    return true;
}

/* newest received message (prefers one whose route was captured); 0 = none */
static uint32_t st_in_msg(void)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    uint32_t any = 0;
    for (int i = snap.n_msgs - 1; i >= 0; --i) {
        const mc_msg_t* m = &snap.msgs[i];
        if (!is_in(m)) continue;
        if (ble_transport_msg_route(m->id, nullptr)) return m->id;
        if (!any) any = m->id;
    }
    return any;
}

/* Returns the step name, or nullptr when the step does not apply here. */
static const char* st_do(int k)
{
    switch (k) {
    case 0: go(V_CONTACTS); return "contacts";
    case 1: go(V_CONTACTS); show_kb(s_search); return "contacts+keyboard";
    case 2: go(V_CHANNELS); return "channels";
    case 3: open_channel(0); return "chat channel";
    case 4: open_channel(0); show_kb(s_compose); return "chat+keyboard";
    case 5: { int i = st_contact(false); if (i < 0) return nullptr; open_dm(i); return "chat dm"; }
    case 6: return st_page(P_HUB) ? "page hub" : nullptr;
    case 7: return st_page(P_STATUS) ? "page status" : nullptr;
    case 8: return st_page(P_TELEM) ? "page telemetry" : nullptr;
    case 9: return st_page(P_HIST) ? "page history" : nullptr;
    case 10: s_page_chan = 0; open_page(P_CHAN, nullptr, false); return "page channel info";
    case 11: go(V_MAP); return "map";
    case 12: go(V_MAP); map_more(-1); return "map self menu";
    case 13: go(V_FIND); return "find my";
    case 14: go(V_FIND); fm_details_panel(); return "find my details";
    case 15: go(V_FIND); fm_members_panel(); return "find my members";
    case 16: go(V_FIND); fm_help(0); return "find my help";
    case 17: go(V_DEVICE); return "device";
    case 18: go(V_SETTINGS); return "settings";
    case 19: { int i = st_contact(false); if (i < 0) i = st_contact(true); if (i < 0) return nullptr; go(V_CONTACTS); contact_menu(i); return "contact menu"; }
    case 20: go(V_CHANNELS); channel_menu(0); return "channel menu";
    case 21: go(V_CONTACTS); lk_menu(0); return "lock/power menu";
    case 22: go(V_CONTACTS); lk_rotate_menu(0); return "rotate menu";
    case 23: go(V_SETTINGS); lk_restart_ask(0); return "restart confirm";
    case 24: go(V_SETTINGS); lk_pin_form(0); return "lock pin form";
    case 25: go(V_CHANNELS); show_add(true); return "add channel form";
    case 26: show_pin(true, false); return "pairing pin box";
    case 27: go(V_MAP); wifi_update_maps(0); return "update maps sheet";
    case 28: go(V_CONTACTS); lk_lock(); return "locked (travel)";
    case 29: /* keypad needs a PIN: a RAM-only test value, restored afterwards, never saved */
        go(V_CONTACTS);
        strlcpy(s_st_pin_save, s_lk_pin, sizeof(s_st_pin_save));
        if (!s_lk_pin[0]) strlcpy(s_lk_pin, "0000", sizeof(s_lk_pin));
        lk_lock();
        lk_pad_show(true);
        return "locked + keypad";
    case 30:
        strlcpy(s_lk_pin, s_st_pin_save, sizeof(s_lk_pin));
        memset(s_st_pin_save, 0, sizeof(s_st_pin_save));
        go(V_FIND); fm_members_panel(); lk_lock(); return "locked over popup";
    case 31: go(V_MAP); lk_lock(); return "locked on map";
    case 34: open_channel(0); return "chat open (kb must be hidden)";
    case 35: { /* keyboard up, then a tap on a received bubble: the keyboard must go away (menu opens, nothing sent) */
        open_channel(0);
        show_kb(s_compose);
        lv_obj_update_layout(lv_screen_active());
        for (int i = s_n_shown - 1; i >= 0; --i) {
            mc_msg_t m;
            if (app_state_get_msg(s_shown[i].id, &m) && is_in(&m)) { lv_obj_send_event(s_shown[i].row, LV_EVENT_SHORT_CLICKED, nullptr); return "bubble tap (kb must hide)"; }
        }
        return nullptr;
    }
    case 36: { /* GPX dialog after a stop; Save / Don't save are never pressed. Uses a sample trail only if none exist. */
        go(V_FIND);
        if (!fm_trk_points(nullptr)) {
            s_st_fake_trk = true;
            for (int i = 0; i < 5; ++i) fm_trk_put(&s_fm_trk[FM_TRK_ME], 50820000 + i * 400, -1120000 + i * 300, 1500, 0);
            s_fm_trk[FM_TRK_ME].used = true;
            strlcpy(s_fm_trk[FM_TRK_ME].name, "self-test sample", sizeof(s_fm_trk[0].name));
        }
        fm_gpx_ask(true);
        s_fm_gpx_stop = false; /* closing it must not clear real trails */
        return "gpx save dialog";
    }
    case 37: { /* GPX writer on the real SD card: write, read back, check, delete again */
        go(V_FIND);
        if (!map_sd_mounted()) { ESP_LOGI("selftest", "GPXTEST no SD card"); return nullptr; }
        bool fake = !fm_trk_points(nullptr);
        if (fake) {
            for (int i = 0; i < 5; ++i) fm_trk_put(&s_fm_trk[FM_TRK_ME], 50820000 + i * 400, -1120000 + i * 300, 1500, 1794500000u + i * 60);
            s_fm_trk[FM_TRK_ME].used = true;
            strlcpy(s_fm_trk[FM_TRK_ME].name, "self-test <sample> & co", sizeof(s_fm_trk[0].name));
        }
        static char path[128];
        const char* err = "";
        int nt, np;
        int rc = fm_gpx_write("selftest-gpx", path, sizeof(path), &nt, &np, &err);
        long sz = -1;
        bool head = false, tail = false;
        if (rc == 0) {
            FILE* f = fopen(path, "r");
            if (f) {
                char b[64] = "";
                head = fgets(b, sizeof(b), f) && strncmp(b, "<?xml", 5) == 0;
                fseek(f, 0, SEEK_END);
                sz = ftell(f);
                fseek(f, sz > 8 ? sz - 8 : 0, SEEK_SET);
                memset(b, 0, sizeof(b));
                fread(b, 1, 8, f);
                tail = strstr(b, "</gpx>") != nullptr;
                fclose(f);
            }
            unlink(path);
        }
        ESP_LOGI("selftest", "GPXTEST %s rc=%d %s trails=%d points=%d size=%ld head=%d tail=%d %s", path, rc, rc ? err : "", nt, np, sz, head, tail,
                 rc == 0 && head && tail ? "ok" : "CHECK");
        if (!(rc == 0 && head && tail)) s_st_total++;
        if (fake) s_st_fake_trk = true;
        return "gpx write test";
    }
    case 32: { uint32_t id = st_in_msg(); if (!id) return nullptr; go(V_CHANNELS); msg_menu(id); return "message menu (received)"; }
    case 33: { /* preview only: Send is never pressed by the self-test */
        uint32_t id = st_in_msg();
        mc_msg_t m;
        if (!id || !app_state_get_msg(id, &m)) return nullptr;
        char t[MC_TEXT_LEN];
        ack_text(&m, t, sizeof(t));
        ESP_LOGI("selftest", "ack preview text: %s", t);
        go(V_CHANNELS); ack_open(id); return "ack preview (not sent)";
    }
    /* Settings tabs and their sheets (display only: no row is pressed, nothing is written) */
    case 38: go(V_SETTINGS); st_tab_set(STT_MAIN); return "settings: Main";
    case 39: go(V_SETTINGS); st_tab_set(STT_FIND); return "settings: Find My";
    case 40: go(V_SETTINGS); st_tab_set(STT_MAPS); return "settings: Maps & Wi-Fi";
    case 41: go(V_SETTINGS); st_tab_set(STT_DISPLAY); return "settings: Display";
#ifdef UI_HAS_MBUS
    case 42: go(V_SETTINGS); st_tab_set(STT_MAIN); st_gps_src(0); return "settings: GPS source sheet";
#else
    case 42: return nullptr;
#endif
    case 43: go(V_FIND); s_fm_share_dry = true; fm_share_check(); return "find my: share permission check (dry)";
    case 44: go(V_SETTINGS); st_tab_set(STT_MAIN); return "settings: back to Main";
    default: return "";
    }
}

static void st_tick(lv_timer_t*)
{
    st_check();
    st_clean();
    for (;;) {
        ++s_st_step;
        const char* n = st_do(s_st_step);
        if (n && !n[0]) {
            lv_timer_delete(s_st_tm);
            s_st_tm = nullptr;
            s_st_name = nullptr;
            s_st_step = -1;
            s_st_osk = false;
            go(V_CONTACTS);
            ESP_LOGI("selftest", "DONE %dx%d orientation %u: %d issue(s)", M_SCREEN_W, M_SCREEN_H, (unsigned)g_orient, s_st_total);
            return;
        }
        if (n) { s_st_name = n; s_dirty = true; return; }
        ESP_LOGI("selftest", "SKIP step %d (needs a contact of that type)", s_st_step);
    }
}

static void st_poll(void)
{
    if (!s_st_req) return;
    s_st_req = false;
    if (s_st_tm) return;
    ESP_LOGI("selftest", "START %dx%d orientation %u", M_SCREEN_W, M_SCREEN_H, (unsigned)g_orient);
    s_st_total = 0;
    s_st_step = -1;
    s_st_name = nullptr;
    s_auto_device = false;
    s_st_osk = true;
    s_st_tm = lv_timer_create(st_tick, 1500, nullptr);
}
#endif
