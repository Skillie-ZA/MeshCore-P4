// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Publish a channel to one companion, and join a received meshcore://channel/add link.
 * Join writes the name and secret into a free radio slot. It does not share location.
 * Slot 0 is left alone (the built-in Public channel). A secret already on the radio
 * is reused instead of written again.
 */
static char    s_ch_url[MC_MAX_TEXT + 1];
static char    s_ch_name[MC_NAME_LEN];
static uint8_t s_ch_secret[16];
static bool    s_ch_have_secret;
static uint8_t s_ch_kind;
static uint8_t s_ch_to[32];
static char    s_ch_to_name[MC_NAME_LEN];
static uint8_t s_ch_keys[MC_MAX_CONTACTS][32];
static int     s_ch_ord[MC_MAX_CONTACTS];
static int     s_ch_n;
static int     s_ch_page;
static uint8_t s_ch_pick[11][32];

static int ch_url_put(char* out, size_t cap, const char* name, const uint8_t secret[16])
{
    if (!out || cap < 8 || !name || !name[0] || !secret) return 0;
    int k = snprintf(out, cap, "meshcore://channel/add?name=");
    if (k < 0 || (size_t)k >= cap) { out[0] = 0; return 0; }
    for (const char* p = name; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        bool raw = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '-' || c == '_' || c == '.';
        int need = raw ? 1 : 3;
        if ((size_t)k + (size_t)need >= cap) { out[0] = 0; return 0; }
        if (raw) out[k++] = (char)c;
        else {
            static const char* hx = "0123456789ABCDEF";
            out[k++] = '%';
            out[k++] = hx[c >> 4];
            out[k++] = hx[c & 15];
        }
    }
    if ((size_t)k + 40 >= cap) { out[0] = 0; return 0; }
    char hex[33];
    to_hex(secret, 16, hex);
    int a = snprintf(out + k, cap - (size_t)k, "&secret=%s", hex);
    if (a != 40) { out[0] = 0; return 0; }
    k += a;
    if (k > MC_MAX_TEXT) { out[0] = 0; return 0; }
    return k;
}

/* Fills the link from a channel we already have. Hashtag and Public can be
 * published before the radio has echoed the secret: the key is the one this
 * firmware would have written. */
static bool ch_pub_fill(const channel_t* ch)
{
    s_ch_url[0] = 0;
    s_ch_have_secret = false;
    if (!ch || !ch->present || !ch->name[0] || strlen(ch->name) > 31) return false;
    uint8_t secret[16];
    bool have = false;
    if (ch->have_secret) {
        memcpy(secret, ch->secret, 16);
        have = true;
    } else if (ch->kind == MC_CHAN_PUBLIC) {
        memcpy(secret, k_public_key, 16);
        have = true;
    } else if (ch->kind == MC_CHAN_HASHTAG) {
        uint8_t h[32];
        if (mbedtls_sha256((const unsigned char*)ch->name, strlen(ch->name), h, 0) == 0) {
            memcpy(secret, h, 16);
            have = true;
        }
    }
    if (!have) return false;
    if (!ch_url_put(s_ch_url, sizeof(s_ch_url), ch->name, secret)) return false;
    snprintf(s_ch_name, sizeof(s_ch_name), "%s", ch->name);
    memcpy(s_ch_secret, secret, 16);
    s_ch_have_secret = true;
    s_ch_kind = ch->kind;
    return true;
}

static bool ch_companion(const contact_t* c)
{
    return c && c->name[0] && (c->type == MC_ADV_CHAT || c->type == 0);
}

static void ch_pub_send(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (!online(&snap)) { toast("Not connected", "Connect your radio first."); return; }
    if (find_contact(&snap, s_ch_to) < 0) { toast("Not a contact", "They are no longer on your contacts."); return; }
    if (!s_ch_url[0]) { toast("Nothing to send", "Open the channel and try again."); return; }
    ble_transport_send_dm(s_ch_to, s_ch_url);
    ESP_LOGI("chan", "published \"%s\" to %s (%u bytes)", s_ch_name, s_ch_to_name, (unsigned)strlen(s_ch_url));
    flash("Channel link sent");
}

static void ch_pub_ask(int slot)
{
    if (slot < 0 || slot >= 11) return;
    memcpy(s_ch_to, s_ch_pick[slot], 32);
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    int ci = find_contact(&snap, s_ch_to);
    if (ci < 0) { toast("Not a contact", "They are no longer on your contacts."); return; }
    snprintf(s_ch_to_name, sizeof(s_ch_to_name), "%s", snap.contacts[ci].name);
    static char title[48];
    static char body[520];
    snprintf(title, sizeof(title), "Send to %.28s?", s_ch_to_name);
    int o = snprintf(body, sizeof(body),
                     "Sends one direct message to %.31s. It is the MeshCore link for %.31s. "
                     "Anyone with the key can read and post in that channel. Location is not shared.\n\n%.160s",
                     s_ch_to_name, s_ch_name, s_ch_url);
    if (o < 0 || o >= (int)sizeof(body)) body[sizeof(body) - 1] = 0;
    uint32_t col = s_ch_kind == MC_CHAN_PRIVATE ? C_RED : C_BLUE;
    sheet_item_t it[2] = { item(LV_SYMBOL_UPLOAD "   Send", ch_pub_send, 0, col), item("Cancel", nullptr) };
    sheet_open(title, body, it, 2);
}

static void ch_pub_page(int page)
{
    const int page_n = 11;
    if (page < 0) page = 0;
    int pages = s_ch_n > 0 ? (s_ch_n + page_n - 1) / page_n : 1;
    if (page >= pages) page = pages - 1;
    s_ch_page = page;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    sheet_item_t it[14];
    int n = 0;
    int shown = 0;
    if (page > 0) it[n++] = item(LV_SYMBOL_LEFT "   Previous", ch_pub_page, page - 1);
    for (int i = page * page_n; i < s_ch_n && shown < page_n && n < 13; ++i) {
        int ci = find_contact(&snap, s_ch_keys[i]);
        if (ci < 0) continue;
        memcpy(s_ch_pick[shown], s_ch_keys[i], 32);
        it[n++] = item(snap.contacts[ci].name, ch_pub_ask, shown);
        shown++;
    }
    if ((page + 1) * page_n < s_ch_n && n < 13)
        it[n++] = item(LV_SYMBOL_RIGHT "   More contacts", ch_pub_page, page + 1);
    it[n++] = item("Cancel", nullptr);
    static char title[48];
    snprintf(title, sizeof(title), "Publish %.24s", s_ch_name);
    sheet_open(title, "Pick the other radio. One direct message carries the MeshCore add link.", it, n);
}

static void ch_publish(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (s_menu_chan >= MC_MAX_CHANNELS || !snap.channels[s_menu_chan].present) {
        toast("No channel", "This slot is empty.");
        return;
    }
    if (!ch_pub_fill(&snap.channels[s_menu_chan])) {
        toast("Key not loaded", "The radio has not sent this channel's key yet. Wait until channels finish loading, then try again.");
        return;
    }
    s_ch_n = 0;
    for (int i = 0; i < snap.n_contacts && i < MC_MAX_CONTACTS; ++i) {
        if (!ch_companion(&snap.contacts[i])) continue;
        s_ch_ord[s_ch_n++] = i;
    }
    for (int i = 1; i < s_ch_n; ++i) {
        int id = s_ch_ord[i];
        int j = i;
        while (j > 0 && strcasecmp(snap.contacts[s_ch_ord[j - 1]].name, snap.contacts[id].name) > 0) {
            s_ch_ord[j] = s_ch_ord[j - 1];
            j--;
        }
        s_ch_ord[j] = id;
    }
    for (int i = 0; i < s_ch_n; ++i) memcpy(s_ch_keys[i], snap.contacts[s_ch_ord[i]].pubkey, 32);
    if (!s_ch_n) {
        toast("No companion", "The other radio has to be in Contacts first.");
        return;
    }
    ch_pub_page(0);
}

/* ---------- receive: Join channel ---------- */

static bool ch_link_fill(const mc_msg_t* m, ch_link_t* out)
{
    if (!m || !out) return false;
    if (m->kind != MC_MSG_DM_IN && m->kind != MC_MSG_DM_OUT && m->kind != MC_MSG_CHANNEL) return false;
    if (ch_link_parse(m->text, out)) return true;
    if (m->kind != MC_MSG_DM_IN) return false;
    if (!fm_invite_looks(m->text)) return false;
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    char buf[512];
    fm_invite_gather(&snap, m, buf, sizeof(buf));
    return ch_link_parse(buf, out);
}

static bool ch_link_is(const mc_msg_t* m)
{
    ch_link_t lk;
    return ch_link_fill(m, &lk);
}

static uint8_t ch_kind_of(const char* name, const uint8_t secret[16])
{
    static const uint8_t z[16] = {};
    if (memcmp(secret, k_public_key, 16) == 0) return MC_CHAN_PUBLIC;
    if (memcmp(secret, z, 16) == 0) return MC_CHAN_OPEN;
    if (name && name[0] == '#') return MC_CHAN_HASHTAG;
    return MC_CHAN_PRIVATE;
}

static int ch_secret_slot(const app_snapshot_t* s, const uint8_t secret[16])
{
    for (int i = 0; i < MC_MAX_CHANNELS; ++i) {
        const channel_t* c = &s->channels[i];
        if (c->present && c->have_secret && memcmp(c->secret, secret, 16) == 0) return i;
    }
    return -1;
}

static int ch_name_slot(const app_snapshot_t* s, const char* name)
{
    char want[40];
    norm_chan(name, want, sizeof(want));
    if (!want[0]) return -1;
    for (int i = 0; i < MC_MAX_CHANNELS; ++i) {
        const channel_t* c = &s->channels[i];
        if (!c->present) continue;
        char have[40];
        norm_chan(c->name, have, sizeof(have));
        if (strcmp(have, want) == 0) return i;
    }
    return -1;
}

static void ch_join_yes(int)
{
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (!online(&snap)) { toast("Not connected", "Connect your radio, then tap the link again."); return; }
    if (!ble_transport_channels_ready()) {
        toast("Still reading channels", "Wait until the channel list has loaded, then tap the link again.");
        return;
    }
    if (s_ch_have_secret) {
        int have = ch_secret_slot(&snap, s_ch_secret);
        if (have >= 0) {
            flash("Already on this radio");
            open_channel((uint8_t)have);
            return;
        }
    }
    int named = ch_name_slot(&snap, s_ch_name);
    if (named >= 0) {
        toast("Name already used", "This radio already has a channel of that name. It was left as it is.");
        return;
    }
    uint8_t idx = 0;
    if (!s_ch_have_secret) {
        if (s_ch_name[0] != '#') {
            toast("No channel key", "This link has a name but no secret. A hashtag link can omit the key; a private channel cannot.");
            return;
        }
        int rc = ble_transport_add_channel(s_ch_name, &idx);
        if (rc == 1) { flash("Already on this radio"); open_channel(idx); return; }
        if (rc != 0) { toast("Could not add channel", chan_err(rc)); return; }
        ESP_LOGI("chan", "joined hashtag \"%s\" slot %u (key from the name)", s_ch_name, idx);
        flash("Channel added");
        open_channel(idx);
        return;
    }
    uint8_t lim = ble_transport_channel_slots();
    if (lim < 1) lim = 8;
    if (lim > MC_MAX_CHANNELS) lim = MC_MAX_CHANNELS;
    int slot = -1;
    for (uint8_t i = 1; i < lim; ++i)
        if (!snap.channels[i].present) { slot = (int)i; break; }
    if (slot < 0) { toast("Could not add channel", chan_err(2)); return; }
    uint8_t kind = ch_kind_of(s_ch_name, s_ch_secret);
    int rc = ble_transport_set_channel(slot, s_ch_name, s_ch_secret, kind, &idx);
    if (rc != 0) { toast("Could not add channel", chan_err(rc)); return; }
    ESP_LOGI("chan", "joined \"%s\" slot %u kind %u", s_ch_name, idx, kind);
    flash("Channel added");
    open_channel(idx);
}

static void ch_join_open(uint32_t id)
{
    mc_msg_t m;
    if (!app_state_get_msg(id, &m)) return;
    ch_link_t lk;
    if (!ch_link_fill(&m, &lk)) {
        toast("Not a channel link", "This message does not contain a MeshCore channel link.");
        return;
    }
    app_snapshot_t& snap = *snapbuf();
    app_state_snapshot(&snap);
    if (!online(&snap)) { toast("Not connected", "Connect your radio, then tap the link again."); return; }
    if (!ble_transport_channels_ready()) {
        toast("Still reading channels", "Wait until the channel list has loaded, then tap the link again.");
        return;
    }
    snprintf(s_ch_name, sizeof(s_ch_name), "%s", lk.name);
    s_ch_have_secret = lk.have_secret;
    if (lk.have_secret) memcpy(s_ch_secret, lk.secret, 16);
    else memset(s_ch_secret, 0, sizeof(s_ch_secret));
    s_ch_kind = lk.have_secret ? ch_kind_of(lk.name, lk.secret) : (lk.name[0] == '#' ? MC_CHAN_HASHTAG : MC_CHAN_PRIVATE);

    if (lk.have_secret) {
        int have = ch_secret_slot(&snap, lk.secret);
        if (have >= 0) {
            char body[120];
            snprintf(body, sizeof(body), "You already have %.40s.", snap.channels[have].name[0] ? snap.channels[have].name : lk.name);
            toast("Already on this radio", body);
            return;
        }
    }
    int named = ch_name_slot(&snap, lk.name);
    if (named >= 0) {
        toast("Name already used", "This radio already has a channel of that name.");
        return;
    }
    const char* note = "Anyone with the key can read and post in it.";
    if (!lk.have_secret && lk.name[0] == '#') note = "Hashtag channel: the key is worked out from the name, the MeshCore way. Anyone who knows the name can read and post.";
    else if (s_ch_kind == MC_CHAN_HASHTAG) note = "Hashtag channel. Anyone who knows the name can read and post.";
    else if (s_ch_kind == MC_CHAN_PUBLIC) note = "This is the public channel.";
    static char title[48];
    static char body[400];
    snprintf(title, sizeof(title), "Join %.24s?", lk.name);
    int o = snprintf(body, sizeof(body),
                     "Adds %.31s to this radio. Your location is not shared.\n%.220s",
                     lk.name, note);
    if (o < 0 || o >= (int)sizeof(body)) body[sizeof(body) - 1] = 0;
    sheet_item_t it[2] = { item(LV_SYMBOL_OK "   Join channel", ch_join_yes, 0, C_BLUE), item("Cancel", nullptr) };
    sheet_open(title, body, it, 2);
}

static void ch_join_btn_cb(lv_event_t* e)
{
    lv_event_stop_bubbling(e);
    ch_join_open((uint32_t)(uintptr_t)lv_event_get_user_data(e));
}
