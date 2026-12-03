// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * "Ack (SNR / hops / route)" for a received message (bubble menu). Shared by Tab5-Meshcore and JC1060-Meshcore;
 * included by ui_pages.inc before msg_menu().
 * SNR and hop count come from the message frame (v3) and are stored with the message (MC_IN_META in rtt_ms).
 * The route (hop hashes of the repeaters it came through) comes from the radio's RX log packet matched to the
 * message in ble_transport (RAM only; '?' when unknown, e.g. messages from before a restart).
 * A preview (editable) is shown first; nothing is sent until Send is tapped.
 */
static uint32_t s_ack_id;

/* One hex group per hop ("a3>7f1c>c1"), "none" (heard directly), "direct", or "?".
 * hs is 1, 2 or 3 bytes. If the buffer is tight, only whole hops are written
 * and "+N" lists how many were left off. */
static void ack_route_text(uint32_t id, int hops, char* out, size_t n)
{
    if (!out || n == 0) return;
    out[0] = 0;
    mc_route_t r;
    if (!ble_transport_msg_route(id, &r)) { strlcpy(out, "?", n); return; }
    if (r.n == 0) { strlcpy(out, hops == 0xFF ? "direct" : "none", n); return; }
    int hs = r.hs ? r.hs : 1;
    int nhops = r.n / hs;
    if (nhops < 1) { strlcpy(out, "?", n); return; }
    int use = 0;
    while (use < nhops) {
        size_t need = 0;
        for (int i = 0; i < use + 1; ++i)
            need += (i ? 1u : 0u) + (size_t)(2 * hs);
        int drop = nhops - (use + 1);
        char suf[8];
        size_t sl = drop > 0 ? (size_t)snprintf(suf, sizeof(suf), "+%d", drop) : 0;
        if (need + sl + 1 > n) break;
        use++;
    }
    size_t k = 0;
    for (int i = 0; i < use; ++i) {
        if (i && k + 1 < n) out[k++] = '>';
        for (int j = 0; j < hs && k + 2 < n; ++j)
            k += (size_t)snprintf(out + k, n - k, "%02x", r.path[i * hs + j]);
    }
    int drop = nhops - use;
    if (drop > 0) snprintf(out + k, n - k, "+%d", drop);
}

/* Compact ack that always fits in n-1 bytes (the real send limit). */
static void ack_text(const mc_msg_t* m, char* out, size_t n)
{
    if (!out || n == 0) return;
    out[0] = 0;
    char hopsp[24] = "? hops";
    int h = -1;
    bool have_snr = false;
    char snr[16] = "";
    if (MC_IN_KNOWN(m->rtt_ms)) {
        h = MC_IN_HOPS(m->rtt_ms);
        if (h == 0xFF) strlcpy(hopsp, "direct", sizeof(hopsp));
        else snprintf(hopsp, sizeof(hopsp), "%d hop%s", h, h == 1 ? "" : "s");
        if (MC_IN_HAS_SNR(m->rtt_ms)) {
            snprintf(snr, sizeof(snr), "%.1fdB", MC_IN_SNR4(m->rtt_ms) / 4.0);
            have_snr = true;
        }
    }
    char mid[96];
    if (m->kind == MC_MSG_CHANNEL) {
        if (have_snr) snprintf(mid, sizeof(mid), "@[%.32s] ack %s, %s, ", m->who, snr, hopsp);
        else snprintf(mid, sizeof(mid), "@[%.32s] ack %s, ", m->who, hopsp);
    } else {
        if (have_snr) snprintf(mid, sizeof(mid), "ack %s, %s, ", snr, hopsp);
        else snprintf(mid, sizeof(mid), "ack %s, ", hopsp);
    }
    if (strlen(mid) + 1 >= n) {
        strlcpy(out, mid, n);
        return;
    }
    memcpy(out, mid, strlen(mid) + 1);
    ack_route_text(m->id, h, out + strlen(out), n - strlen(out));
}
static int ack_contact(const app_snapshot_t* s, const mc_msg_t* m)
{
    for (int i = 0; i < s->n_contacts; ++i)
        if (memcmp(s->contacts[i].pubkey, m->prefix, 6) == 0) return i;
    return -1;
}

/* Send button of the preview: the only place an ack is sent */
static void ack_send(void)
{
    mc_msg_t m;
    if (!app_state_get_msg(s_ack_id, &m)) { gf_msg("That message is gone."); return; }
    const char* t = gf_val(0);
    if (!t || !t[0]) { gf_msg("The text is empty."); return; }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (snap.stage != CONN_ONLINE && snap.stage != CONN_SYNCING) { gf_msg("Not connected to a radio."); return; }
    if (m.kind == MC_MSG_CHANNEL) {
        ble_transport_send_channel(m.chan, t);
    } else {
        int ci = ack_contact(&snap, &m);
        if (ci < 0 && m.who[0]) ci = sender_ci(&snap, m.prefix, 6, m.who);
        if (ci < 0) {
            gf_msg("The sender is not in your contacts. Open their menu and tap Add to contacts (needs their advert), then send the ack.");
            return;
        }
        ble_transport_send_dm(snap.contacts[ci].pubkey, t);
    }
    ESP_LOGI("ui", "ack sent (%s)", m.kind == MC_MSG_CHANNEL ? "channel" : "direct message");
    gf_close();
    flash("Ack sent");
    mark();
}

static void ack_open(uint32_t id)
{
    mc_msg_t m;
    if (!app_state_get_msg(id, &m) || !is_in(&m)) return;
    s_ack_id = id;
    static char text[MC_TEXT_LEN], title[64], info[160];
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int maxlen = MC_MAX_TEXT;
    if (m.kind == MC_MSG_CHANNEL) {
        const char* cn = m.chan < MC_MAX_CHANNELS && snap.channels[m.chan].name[0] ? snap.channels[m.chan].name : "the channel";
        snprintf(title, sizeof(title), "Ack on %.40s", cn);
        /* The radio prefixes "name: ", so the body must fit in 160 minus that. */
        maxlen = MC_MAX_TEXT - (int)strlen(snap.self.name) - 2;
        if (maxlen < 1) maxlen = 1;
        if (maxlen + 1 > (int)sizeof(text)) maxlen = (int)sizeof(text) - 1;
    } else {
        int ci = ack_contact(&snap, &m);
        snprintf(title, sizeof(title), "Ack to %.40s", ci >= 0 ? snap.contacts[ci].name : m.who);
    }
    ack_text(&m, text, (size_t)maxlen + 1);
    snprintf(info, sizeof(info), "How your radio received this message. Edit if you like; it is only sent when you tap Send. Named hops and a map are under Route on the message menu.");
    static const char* labels[1] = { "Text" };
    const char* vals[1] = { text };
    gf_show(title, info, 1, labels, vals, ack_send);
    gf_wide(0, maxlen);
    gf_button("Send");
}
static void msg_ack(int) { ack_open(s_msg_id); }

/* ---------- "Heard by N" for our own posts / DMs (repeaters heard relaying them; see ble_transport) ---------- */
static int heard_count(uint32_t id, mc_heard_t* h)
{
    if (!ble_transport_msg_heard(id, h)) return -1;
    return h->n + h->more;
}
/* changes when the heard line of a bubble must be redrawn */
static uint16_t heard_sig(uint32_t id)
{
    mc_heard_t h;
    if (!ble_transport_msg_heard(id, &h)) return 0;
    return (uint16_t)(0x100 | ((h.n + h.more) & 0x3F) | (h.expired ? 0x40 : 0) | (h.unconfirmed ? 0x80 : 0));
}

static void heard_sheet(uint32_t id)
{
    mc_msg_t m;
    if (!app_state_get_msg(id, &m) || is_in(&m)) return;
    mc_heard_t h;
    if (!ble_transport_msg_heard(id, &h)) {
        toast("Heard by", "Not tracked. Repeaters relaying a message are listened for during the 30 s after it is sent, "
                          "and the list is kept until the board restarts.");
        return;
    }
    static char b[640], title[48];
    int k = 0, tot = h.n + h.more;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (!tot) k += snprintf(b + k, sizeof(b) - k, "%s\n", h.expired ? "No repeater was heard relaying it in the 30 s after sending."
                                                                    : "Listening for repeaters relaying it (30 s)...");
    for (int i = 0; i < h.n && k < (int)sizeof(b) - 80; ++i) {
        const mc_heard_rep_t* r = &h.rep[i];
        char hx[12] = "", nm[MC_NAME_LEN] = "";
        if (r->hs) {
            for (int j = 0; j < r->hs; ++j) snprintf(hx + 2 * j, sizeof(hx) - 2 * j, "%02x", r->hash[j]);
            int best = -1;
            for (int c = 0; c < snap.n_contacts; ++c) {
                if (memcmp(snap.contacts[c].pubkey, r->hash, r->hs) != 0) continue;
                if (best < 0 || snap.contacts[c].type == MC_ADV_REPEATER) best = c;
            }
            if (best >= 0) strlcpy(nm, snap.contacts[best].name, sizeof(nm));
        } else snprintf(hx, sizeof(hx), "hop?");
        k += snprintf(b + k, sizeof(b) - k, "%s  %s%sSNR %.1f dB\n", hx, nm, nm[0] ? "  -  " : "", r->snr4 / 4.0);
    }
    if (h.more) k += snprintf(b + k, sizeof(b) - k, "+%d more\n", h.more);
    if (h.unconfirmed && k < (int)sizeof(b)) k += snprintf(b + k, sizeof(b) - k, "The radio did not confirm the send.\n");
    if (k < (int)sizeof(b)) snprintf(b + k, sizeof(b) - k, "Repeaters your radio heard passing it on. Ones out of your radio's range are not counted.");
    snprintf(title, sizeof(title), "Heard by %d repeater%s", tot, tot == 1 ? "" : "s");
    toast(title, b);
}
static void heard_cb(lv_event_t* e) { heard_sheet((uint32_t)(uintptr_t)lv_event_get_user_data(e)); }
static void msg_heard(int) { heard_sheet(s_msg_id); }


/* ---------- Message route: named hops of a received message, plus "Show on map" ---------- */
static uint32_t          s_route_msg_id;
static resolved_route_t  s_resolved;
static char              s_route_start_name[MC_NAME_LEN];
static uint8_t           s_route_src; /* MC_ROUTE_FROM_* or 0xFF = none */

static void route_ends_from_msg(const app_snapshot_t* s, const mc_msg_t* m,
                                route_end_t* start, route_end_t* end)
{
    memset(start, 0, sizeof(*start));
    memset(end, 0, sizeof(*end));
    int ci = -1;
    for (int i = 0; i < s->n_contacts; ++i)
        if (memcmp(s->contacts[i].pubkey, m->prefix, 6) == 0) { ci = i; break; }
    if (ci >= 0) {
        start->name = s->contacts[ci].name;
        start->pubkey = s->contacts[ci].pubkey;
        start->has_pos = s->contacts[ci].lat_e6 || s->contacts[ci].lon_e6;
        start->lat_e6 = s->contacts[ci].lat_e6;
        start->lon_e6 = s->contacts[ci].lon_e6;
    } else {
        snprintf(s_route_start_name, sizeof(s_route_start_name), "%s", m->who[0] ? m->who : "Sender");
        start->name = s_route_start_name;
    }
    end->name = "You";
    end->pubkey = s->self.have_key ? s->self.pubkey : nullptr;
    int32_t la = s->self.tel_gps ? s->self.tel_lat_e6 : s->self.lat_e6;
    int32_t lo = s->self.tel_gps ? s->self.tel_lon_e6 : s->self.lon_e6;
    end->has_pos = la || lo;
    end->lat_e6 = la;
    end->lon_e6 = lo;
}

static const contact_t* route_contact(const app_snapshot_t* s, const mc_msg_t* m)
{
    if (!s || !m) return nullptr;
    if (m->kind == MC_MSG_DM_IN) {
        for (int i = 0; i < s->n_contacts; ++i)
            if (memcmp(s->contacts[i].pubkey, m->prefix, 6) == 0) return &s->contacts[i];
        return nullptr;
    }
    if (m->who[0]) {
        for (int i = 0; i < s->n_contacts; ++i)
            if (s->contacts[i].name[0] && strcmp(s->contacts[i].name, m->who) == 0)
                return &s->contacts[i];
    }
    return nullptr;
}

/* The radio's stored path to a contact is outbound (us -> them). Reverse it to
 * approximate the inbound route of a message from them. */
static bool contact_path_as_route(const contact_t* c, mc_route_t* rt)
{
    if (!c || !rt || c->path_len <= 0) return false;
    int hs = c->hash_sz ? c->hash_sz : 1;
    int hops = c->path_len;
    if (hs < 1) hs = 1;
    if (hops * hs > MC_ROUTE_MAX) hops = MC_ROUTE_MAX / hs;
    if (hops <= 0) return false;
    memset(rt, 0, sizeof(*rt));
    rt->hs = (uint8_t)hs;
    rt->n = (uint8_t)(hops * hs);
    rt->hops = (uint8_t)hops;
    rt->source = MC_ROUTE_FROM_CONTACT;
    for (int h = 0; h < hops; ++h)
        memcpy(rt->path + h * hs, c->path + (hops - 1 - h) * hs, (size_t)hs);
    return true;
}

static void resolve_msg_route(const app_snapshot_t* s, const mc_msg_t* m)
{
    route_end_t start, end;
    route_ends_from_msg(s, m, &start, &end);
    mc_route_t rt = {};
    mc_route_t* pr = nullptr;
    s_route_src = 0xFF;
    bool have = MC_IN_KNOWN(m->rtt_ms);
    int hops = have ? MC_IN_HOPS(m->rtt_ms) : 0;
    bool direct = have && hops == 0xFF;
    bool dm = m->kind == MC_MSG_DM_IN;
    if (ble_transport_msg_route_fill(m->id, dm, m->prefix[0], have, (uint8_t)(have ? hops : 0),
                                     MC_IN_SNR4(m->rtt_ms), MC_IN_HAS_SNR(m->rtt_ms), &rt)) {
        pr = &rt;
        s_route_src = rt.source;
    }
    /* A direct message has no repeater path; do not invent one from other sources. */
    if ((!pr || pr->n == 0) && !direct) {
        pkt_tr_path_t tp = {};
        const uint8_t* id = m->prefix;
        int idn = 6;
        if (id[0] && pkt_tracer_path_from(id, idn, &tp) && tp.found && !tp.direct && tp.hops) {
            memset(&rt, 0, sizeof(rt));
            rt.hs = tp.hs ? tp.hs : 1;
            rt.hops = tp.hops;
            rt.n = (uint8_t)(tp.hops * rt.hs);
            if (rt.n > MC_ROUTE_MAX) {
                rt.hops = (uint8_t)(MC_ROUTE_MAX / rt.hs);
                rt.n = (uint8_t)(rt.hops * rt.hs);
            }
            memcpy(rt.path, tp.path, rt.n);
            rt.source = MC_ROUTE_FROM_TRACER;
            rt.id = m->id;
            pr = &rt;
            s_route_src = MC_ROUTE_FROM_TRACER;
            ble_transport_msg_route_put(m->id, &rt);
        }
    }
    if ((!pr || pr->n == 0) && !direct) {
        const contact_t* c = route_contact(s, m);
        if (contact_path_as_route(c, &rt)) {
            rt.id = m->id;
            pr = &rt;
            s_route_src = MC_ROUTE_FROM_CONTACT;
            ble_transport_msg_route_put(m->id, &rt);
        }
    }
    route_resolve(pr, have, hops, &start, &end, s, &s_resolved);
}

/* Copy of the resolve above, without clobbering the hop-list page's state. */
static void resolve_msg_route_into(const app_snapshot_t* s, const mc_msg_t* m, resolved_route_t* out)
{
    if (!out) { resolve_msg_route(s, m); return; }
    resolved_route_t keep = s_resolved;
    uint8_t src = s_route_src;
    char nm[MC_NAME_LEN];
    memcpy(nm, s_route_start_name, sizeof(nm));
    resolve_msg_route(s, m);
    *out = s_resolved;
    s_resolved = keep;
    s_route_src = src;
    memcpy(s_route_start_name, nm, sizeof(nm));
}

static void open_msg_route(uint32_t id)
{
    s_route_msg_id = id;
    if (s_view != V_PAGE && s_view != V_MAP) {
        s_page_from = s_view == V_CHAT ? V_CHAT : s_view == V_DEVICE ? V_DEVICE :
                      s_view == V_SETTINGS ? V_SETTINGS : s_tab;
    }
    s_page = P_MSG_ROUTE;
    s_page_sub = false;
    go(V_PAGE);
}

static void route_list_from_map(void) { open_msg_route(s_route_msg_id); }

static void route_show_map_cb(lv_event_t*)
{
    if (s_resolved.placed <= 0 && !(s_resolved.count >= 2 &&
        (s_resolved.points[0].has_pos || s_resolved.points[s_resolved.count - 1].has_pos))) {
        flash("No position known on this route");
        return;
    }
    /* Endpoints with a position are enough to draw something, even if no hop is placed. */
    int placed = s_resolved.placed;
    for (int i = 0; i < s_resolved.count; ++i)
        if (s_resolved.points[i].state == ROUTE_HOP_ENDPOINT && s_resolved.points[i].has_pos) placed++;
    if (placed <= 0) { flash("No position known on this route"); return; }
    map_set_route_list_cb(route_list_from_map);
    map_set_route(&s_resolved);
    go(V_MAP);
}

static void view_msg_route(const app_snapshot_t* s)
{
    mc_msg_t m;
    if (!app_state_get_msg(s_route_msg_id, &m) || !is_in(&m)) {
        wrap_note("That message is gone, or it is not a received message. Route is kept for incoming messages only.");
        return;
    }
    resolve_msg_route(s, &m);

    char sum[96];
    bool direct = s_resolved.direct || (MC_IN_KNOWN(m.rtt_ms) && MC_IN_HOPS(m.rtt_ms) == 0xFF);
    if (direct) {
        section("DIRECT");
        wrap_note("This message was received directly, with no repeaters.");
    } else if (!s_resolved.have_route && s_route_src == 0xFF && s_resolved.held == 0) {
        section("ROUTE");
        wrap_note("No hop list was captured for this message. Routes are kept for at least 20 minutes (and longer while there is room). Messages already waiting on the radio when you connected may not have a packet log.");
    } else {
        snprintf(sum, sizeof(sum), "HOPS  %d placed of %d", s_resolved.placed, s_resolved.hops ? s_resolved.hops : s_resolved.held);
        section(sum);
        if (s_route_src == MC_ROUTE_FROM_TRACER)
            wrap_note("No hop list was captured with this message; this path is from Activity (last 20 minutes).");
        else if (s_route_src == MC_ROUTE_FROM_CONTACT)
            wrap_note("No hop list was captured with this message; showing your radio's known path to this contact (the path used to reach them, reversed).");
    }

    for (int row = 0, n = s_resolved.count + (s_resolved.not_held ? 1 : 0); row < n; ++row) {
        const route_point_t* p = nullptr;
        int idx = row;
        if (s_resolved.not_held) {
            int last = s_resolved.count - 1; /* destination */
            if (row == last) {
                snprintf(sum, sizeof(sum), "+%d hop%s missing from the packet log", s_resolved.not_held, s_resolved.not_held == 1 ? "" : "s");
                kv(sum, "", C_MID);
                continue;
            }
            if (row > last) idx = last;
        }
        p = &s_resolved.points[idx];
        char left[64], right[32];
        uint32_t col = C_INK;
        if (p->state == ROUTE_HOP_ENDPOINT) {
            snprintf(left, sizeof(left), "%s", p->name[0] ? p->name : "?");
            snprintf(right, sizeof(right), "%s", p->has_pos ? "" : "no position");
            if (!p->has_pos) col = C_MID;
        } else if (p->state == ROUTE_HOP_UNKNOWN) {
            snprintf(left, sizeof(left), "%d  %s", idx, p->name[0] ? p->name : "?");
            snprintf(right, sizeof(right), "?");
            col = C_MID;
        } else if (p->state == ROUTE_HOP_AMBIGUOUS) {
            snprintf(left, sizeof(left), "%d  %s", idx, p->name[0] ? p->name : "?");
            snprintf(right, sizeof(right), "uncertain %u%%", p->conf);
            col = 0xF59E0Bu;
        } else {
            snprintf(left, sizeof(left), "%d  %s", idx, p->name[0] ? p->name : "?");
            if (p->conf && p->conf < 100)
                snprintf(right, sizeof(right), "%s %u%%", p->has_pos ? "ok" : "no pos", p->conf);
            else
                snprintf(right, sizeof(right), "%s", p->has_pos ? "ok" : "no position");
            if (!p->has_pos || p->conf < 70) col = C_MID;
        }
        kv(left, right, col);
    }

    if (direct) {
        const contact_t* c = route_contact(s, &m);
        mc_route_t cr = {};
        if (contact_path_as_route(c, &cr)) {
            section("KNOWN PATH TO THEM");
            wrap_note("Your radio has a stored path used when you write to this contact. It is not the path of this message.");
            resolved_route_t saved = s_resolved;
            route_end_t start, end;
            route_ends_from_msg(s, &m, &start, &end);
            route_resolve(&cr, true, cr.hops, &start, &end, s, &s_resolved);
            for (int i = 1; i < s_resolved.count - 1; ++i) {
                const route_point_t* p = &s_resolved.points[i];
                char left[64], right[32];
                snprintf(left, sizeof(left), "%d  %s", i, p->name[0] ? p->name : "?");
                snprintf(right, sizeof(right), "%s", p->state == ROUTE_HOP_AMBIGUOUS ? "uncertain" :
                         (p->has_pos ? "ok" : (p->state == ROUTE_HOP_UNKNOWN ? "?" : "no position")));
                kv(left, right, p->state == ROUTE_HOP_AMBIGUOUS ? 0xF59E0Bu : C_INK);
            }
            s_resolved = saved;
        }
    }

    if (s_resolved.unknown)
        wrap_note("A '?' hop is not in your contacts or the route cache.");
    if (s_resolved.ambiguous)
        wrap_note("An uncertain hop matches more than one repeater; the one that fits the route best is shown, in orange on the map.");
    if (!s_resolved.direct && s_resolved.have_route)
        wrap_note("Show on map draws this path. A dashed line means a hop has no known position.");

    lv_obj_t* row = btn_row();
    bool can_map = false;
    for (int i = 0; i < s_resolved.count; ++i)
        if (s_resolved.points[i].has_pos) { can_map = true; break; }
    pill_btn(row, LV_SYMBOL_GPS "  Show on map", route_show_map_cb, 0, can_map, 0xFFFFFF, 280);
    if (!can_map) wrap_note("No one on this route has a known position yet, so there is nothing to draw on the map.");
}

static void msg_route(int) { open_msg_route(s_msg_id); }
