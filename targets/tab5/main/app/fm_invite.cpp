// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Parse a Find My invite DM. Shared by Tab5-Meshcore and JC1060-Meshcore.
 */
#include "fm_invite.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static const char* find_ci(const char* hay, const char* needle)
{
    if (!hay || !needle || !*needle) return hay;
    size_t n = strlen(needle);
    for (const char* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < n && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == n) return p;
    }
    return NULL;
}

const char* fm_invite_strip_part(const char* text, int* part, int* total)
{
    if (part) *part = 0;
    if (total) *total = 0;
    if (!text) return "";
    const char* p = text;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != '(') return text;
    const char* q = p + 1;
    while (*q && isspace((unsigned char)*q)) q++;
    if (!isdigit((unsigned char)*q)) return text;
    int a = 0, b = 0;
    while (isdigit((unsigned char)*q)) a = a * 10 + (*q++ - '0');
    while (*q && isspace((unsigned char)*q)) q++;
    if (*q != '/') return text;
    q++;
    while (*q && isspace((unsigned char)*q)) q++;
    if (!isdigit((unsigned char)*q)) return text;
    while (isdigit((unsigned char)*q)) b = b * 10 + (*q++ - '0');
    while (*q && isspace((unsigned char)*q)) q++;
    if (*q != ')') return text;
    q++;
    while (*q && isspace((unsigned char)*q)) q++;
    if (a < 1 || b < 1 || a > 9 || b > 9) return text;
    if (part) *part = a;
    if (total) *total = b;
    return q;
}

static bool parse_hex16(const char* s, uint8_t out[16], const char** end)
{
    int j = 0;
    const char* p = s;
    while (*p && j < 32) {
        unsigned char c = (unsigned char)*p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ':' || c == '-') {
            p++;
            continue;
        }
        int v = hexval(c);
        if (v < 0) break;
        if (j & 1) out[j / 2] |= (uint8_t)v;
        else out[j / 2] = (uint8_t)(v << 4);
        j++;
        p++;
    }
    if (end) *end = p;
    return j == 32;
}

static size_t urldec(const char* in, size_t inlen, char* out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < inlen && o + 1 < cap; ++i) {
        unsigned char c = (unsigned char)in[i];
        if (c == '%' && i + 2 < inlen) {
            int hi = hexval(in[i + 1]), lo = hexval(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out[o++] = (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        out[o++] = (c == '+') ? ' ' : (char)c;
    }
    out[o] = 0;
    return o;
}

static void trim_copy(const char* a, const char* b, char* out, size_t cap)
{
    while (a < b && isspace((unsigned char)*a)) a++;
    while (b > a && isspace((unsigned char)b[-1])) b--;
    size_t n = (size_t)(b - a);
    if (n >= cap) n = cap - 1;
    memcpy(out, a, n);
    out[n] = 0;
}

static void apply_param(fm_invite_t* out, const char* key, size_t kn, const char* val, size_t vn)
{
    char k[16];
    if (kn >= sizeof(k)) kn = sizeof(k) - 1;
    for (size_t i = 0; i < kn; ++i) k[i] = (char)tolower((unsigned char)key[i]);
    k[kn] = 0;
    if (strcmp(k, "name") == 0) {
        urldec(val, vn, out->name, sizeof(out->name));
        /* trim */
        char tmp[MC_NAME_LEN];
        trim_copy(out->name, out->name + strlen(out->name), tmp, sizeof(tmp));
        snprintf(out->name, sizeof(out->name), "%s", tmp);
        out->have_name = out->name[0] != 0;
    } else if (strcmp(k, "secret") == 0 || strcmp(k, "key") == 0) {
        char hex[80];
        urldec(val, vn, hex, sizeof(hex));
        const char* e = NULL;
        if (parse_hex16(hex, out->secret, &e)) out->have_secret = true;
    }
}

static void parse_query(const char* q, const char* qend, fm_invite_t* out)
{
    const char* p = q;
    while (p < qend) {
        const char* amp = p;
        while (amp < qend && *amp != '&') amp++;
        const char* eq = p;
        while (eq < amp && *eq != '=') eq++;
        if (eq < amp) apply_param(out, p, (size_t)(eq - p), eq + 1, (size_t)(amp - (eq + 1)));
        p = (amp < qend) ? amp + 1 : qend;
    }
}

static void parse_url(const char* text, fm_invite_t* out)
{
    const char* u = find_ci(text, "meshcore://");
    if (!u) u = find_ci(text, "meshcore:");
    if (!u) {
        /* bare import path, still with name= and secret= */
        const char* add = find_ci(text, "channel/add?");
        if (add) u = add;
    }
    if (!u) return;
    const char* q = strchr(u, '?');
    if (!q) return;
    q++;
    const char* end = q;
    while (*end && *end != ' ' && *end != '\t' && *end != '\n' && *end != '\r' && *end != '<' && *end != '"')
        end++;
    parse_query(q, end, out);
}

static void parse_prose(const char* text, fm_invite_t* out)
{
    const char* lab = find_ci(text, "channel name:");
    if (!lab) lab = find_ci(text, "channel:");
    if (lab) {
        const char* colon = strchr(lab, ':');
        if (colon) {
            const char* start = colon + 1;
            const char* keyw = find_ci(start, " key:");
            const char* end = keyw ? keyw : start + strcspn(start, "\n\r");
            if (!out->have_name) {
                trim_copy(start, end, out->name, sizeof(out->name));
                out->have_name = out->name[0] != 0;
            }
        }
    }
    const char* key = find_ci(text, "key:");
    /* Avoid the "key:" inside "name=...&key=" URL if already parsed; still useful for prose. */
    if (key && !out->have_secret) {
        const char* p = strchr(key, ':');
        if (p) {
            p++;
            while (*p && isspace((unsigned char)*p)) p++;
            if (parse_hex16(p, out->secret, NULL)) out->have_secret = true;
        }
    }
}

bool fm_invite_looks(const char* text)
{
    if (!text || !text[0]) return false;
    int part = 0, total = 0;
    fm_invite_strip_part(text, &part, &total);
    if (total >= 2) return true;
    if (find_ci(text, "meshcore://") || find_ci(text, "channel/add?")) return true;
    if (find_ci(text, "private channel name:") && find_ci(text, "key:")) return true;
    if (find_ci(text, "share locations") && find_ci(text, "key:")) return true;
    return false;
}

bool fm_invite_location(const char* text)
{
    if (!text || !text[0]) return false;
    return find_ci(text, "share locations") || find_ci(text, "private channel name:");
}

bool ch_link_parse(const char* text, ch_link_t* out)
{
    if (out) memset(out, 0, sizeof(*out));
    if (!text || !out) return false;
    const char* add = find_ci(text, "channel/add");
    if (!add) return false;
    const char* q = strchr(add, '?');
    if (!q || q[1] == 0) return false;
    q++;
    const char* end = q;
    while (*end && *end != ' ' && *end != '\t' && *end != '\n' && *end != '\r' && *end != '<' && *end != '"')
        end++;
    char namebig[96];
    namebig[0] = 0;
    bool got_name = false;
    const char* p = q;
    while (p < end) {
        const char* amp = p;
        while (amp < end && *amp != '&') amp++;
        const char* eq = p;
        while (eq < amp && *eq != '=') eq++;
        if (eq < amp) {
            char k[16];
            size_t kn = (size_t)(eq - p);
            if (kn >= sizeof(k)) kn = sizeof(k) - 1;
            for (size_t i = 0; i < kn; ++i) k[i] = (char)tolower((unsigned char)p[i]);
            k[kn] = 0;
            const char* val = eq + 1;
            size_t vn = (size_t)(amp - val);
            if (strcmp(k, "name") == 0) {
                urldec(val, vn, namebig, sizeof(namebig));
                got_name = true;
            } else if ((strcmp(k, "secret") == 0 || strcmp(k, "key") == 0) && !out->have_secret) {
                char hex[80];
                urldec(val, vn, hex, sizeof(hex));
                if (parse_hex16(hex, out->secret, NULL)) out->have_secret = true;
            }
        }
        p = (amp < end) ? amp + 1 : end;
    }
    if (!got_name) return false;
    char* a = namebig;
    while (*a && isspace((unsigned char)*a)) a++;
    size_t n = strlen(a);
    while (n && isspace((unsigned char)a[n - 1])) a[--n] = 0;
    if (n == 0 || n > 31) return false;
    memcpy(out->name, a, n + 1);
    out->have_name = true;
    return true;
}

bool fm_invite_parse(const char* text, fm_invite_t* out)
{
    if (out) memset(out, 0, sizeof(*out));
    if (!text || !out) return false;
    parse_url(text, out);
    parse_prose(text, out);
    if (out->have_name) {
        /* drop a leading '#' for display consistency; Join accepts either */
        char* n = out->name;
        while (*n == '#' || *n == ' ') n++;
        if (n != out->name) memmove(out->name, n, strlen(n) + 1);
    }
    return out->have_name && out->have_secret;
}

void fm_invite_gather(const app_snapshot_t* s, const mc_msg_t* start, char* out, size_t n)
{
    if (!out || !n) return;
    out[0] = 0;
    if (!start) return;
    int part = 0, total = 0;
    const char* body0 = fm_invite_strip_part(start->text, &part, &total);
    if (!s || start->kind != MC_MSG_DM_IN || total < 2) {
        snprintf(out, n, "%s", start->text);
        (void)body0;
        return;
    }
    const char* slot[10] = {};
    for (int i = 0; i < s->n_msgs && i < MC_MAX_MSGS; ++i) {
        const mc_msg_t* m = &s->msgs[i];
        if (m->kind != MC_MSG_DM_IN) continue;
        if (memcmp(m->prefix, start->prefix, 6) != 0) continue;
        int p = 0, t = 0;
        const char* body = fm_invite_strip_part(m->text, &p, &t);
        if (t == total && p >= 1 && p <= total && p < 10) slot[p] = body;
    }
    int o = 0;
    for (int p = 1; p <= total && p < 10; ++p) {
        if (!slot[p]) continue;
        if (o && o + 1 < (int)n) out[o++] = ' ';
        int k = snprintf(out + o, n - o, "%s", slot[p]);
        if (k < 0) break;
        o += k;
        if (o >= (int)n) { out[n - 1] = 0; return; }
    }
    if (!out[0]) snprintf(out, n, "%s", start->text);
}
