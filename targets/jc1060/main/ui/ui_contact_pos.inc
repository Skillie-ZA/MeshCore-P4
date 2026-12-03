// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/* contact_best_pos(): newest of advert, telpos, and Find My. Included from
 * ui_shell.cpp after ui_charts.inc and ui_findmy.inc. */

static uint32_t s_cpos_gen;

uint32_t contact_pos_gen(void) { return s_cpos_gen; }
void contact_pos_bump(void) { s_cpos_gen++; }

static int cpos_age_advert(uint32_t last_advert)
{
    time_t now = time(nullptr);
    if (now > 1700000000 && last_advert > 1600000000u && (uint32_t)now >= last_advert)
        return (int)((uint32_t)now - last_advert);
    return -1;
}

static int cpos_age_up(int32_t t)
{
    return (int)((int32_t)up_s() - t);
}

const char* contact_pos_source(const contact_pos_t* p)
{
    if (!p || !p->has) return "none";
    if (p->src == CP_ADVERT) return "advert";
    if (p->src == CP_TELEM) return "telemetry";
    switch (p->fm_kind) {
    case FS_BEACON: return "Find My beacon";
    case FS_RELAY:  return "Find My relay";
    case FS_TEAM:   return "Find My team";
    case FS_TELEM:  return "Find My telemetry";
    case FS_ADVERT: return "advert";
    default:        return "Find My";
    }
}

void contact_pos_fmt_age(const contact_pos_t* p, char* out, size_t n)
{
    if (!out || !n) return;
    if (!p || !p->has) { snprintf(out, n, "age unknown"); return; }
    int a = p->age_s;
    if (a < 0 && p->advert_ts) a = cpos_age_advert(p->advert_ts);
    if (a < 0 && p->fix_up) a = cpos_age_up(p->fix_up);
    if (a < 0) { snprintf(out, n, "age unknown"); return; }
    if (a < 10) snprintf(out, n, "just now");
    else if (a < 60) snprintf(out, n, "%d s ago", a);
    else if (a < 3600) snprintf(out, n, "%d min ago", a / 60);
    else if (a < 86400) snprintf(out, n, "%d h ago", a / 3600);
    else snprintf(out, n, "%d d ago", a / 86400);
}

bool contact_best_pos(const app_snapshot_t* s, const uint8_t pubkey[32], contact_pos_t* out)
{
    if (out) memset(out, 0, sizeof(*out));
    if (!pubkey || !out) return false;
    out->age_s = -1;

    contact_pos_t best = {};
    best.age_s = -1;
    int best_age = 0x7fffffff;

    auto consider = [&](int32_t la, int32_t lo, uint8_t src, uint8_t fm_kind, uint32_t adv_ts, int32_t fix_up, int age) {
        if (!(la || lo)) return;
        int rank = (age >= 0) ? age : 0x70000000; /* unknown age still usable, but loses to a dated fix */
        if (best.has && rank >= best_age) return;
        best.has = true;
        best.lat_e6 = la;
        best.lon_e6 = lo;
        best.src = src;
        best.fm_kind = fm_kind;
        best.advert_ts = adv_ts;
        best.fix_up = fix_up;
        best.age_s = age;
        best_age = rank;
    };

    /* Advert from the radio's contact store, not from a snapshot that may
     * already have telpos overlaid on lat/lon. */
    contact_t raw;
    memset(&raw, 0, sizeof(raw));
    bool have_raw = app_state_get_contact(pubkey, &raw);
    if (!have_raw && s) {
        int ci = find_contact(s, pubkey);
        if (ci >= 0) { raw = s->contacts[ci]; have_raw = true; }
    }
    if (have_raw && (raw.lat_e6 || raw.lon_e6))
        consider(raw.lat_e6, raw.lon_e6, CP_ADVERT, FS_ADVERT, raw.last_advert, 0, cpos_age_advert(raw.last_advert));

    const telpos_t* tp = telpos_find(pubkey);
    if (tp && (tp->la || tp->lo))
        consider(tp->la, tp->lo, CP_TELEM, FS_TELEM, 0, (int32_t)tp->t, cpos_age_up((int32_t)tp->t));

    /* Find My member: 6-byte pubkey prefix, then a name-only member bound to this contact. */
    if (s_fm) {
        fm_member_t* m = fm_find(pubkey);
        if ((!m || !m->used) && have_raw && raw.name[0]) {
            for (int i = 0; i < FM_MAX; ++i) {
                fm_member_t* cand = &s_fm[i];
                if (!cand->used || cand->src == FS_NONE) continue;
                if (cand->how == FH_NAME && fm_name_eq(cand->name, raw.name)) { m = cand; break; }
            }
        }
        if (m && m->used && m->src != FS_NONE && (m->la || m->lo)) {
            uint8_t src = CP_FINDMY, kind = m->src;
            if (m->src == FS_ADVERT) src = CP_ADVERT;
            else if (m->src == FS_TELEM) src = CP_TELEM;
            consider(m->la, m->lo, src, kind, m->adv_ts, m->t, cpos_age_up(m->t));
        }
    }

    if (!best.has) return false;
    *out = best;
    return true;
}
