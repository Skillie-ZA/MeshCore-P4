// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "gpx_writer.h"
#include <string.h>
#include <time.h>

static int put_esc(FILE* f, const char* s)
{
    for (; s && *s; ++s) {
        int r;
        switch (*s) {
        case '&': r = fputs("&amp;", f); break;
        case '<': r = fputs("&lt;", f); break;
        case '>': r = fputs("&gt;", f); break;
        case '"': r = fputs("&quot;", f); break;
        case '\'': r = fputs("&apos;", f); break;
        default:
            if ((unsigned char)*s < 0x20 && *s != '\t') r = fputc(' ', f); /* control chars are not allowed in XML 1.0 */
            else r = fputc(*s, f);
        }
        if (r == EOF) return -1;
    }
    return 0;
}

static void iso_time(uint32_t ts, char* out, size_t n)
{
    time_t t = (time_t)ts;
    struct tm g;
    gmtime_r(&t, &g);
    strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &g);
}

/* "-1.234567" from micro-degrees, no float rounding */
static void deg6(int32_t v, char* out, size_t n)
{
    long long a = v < 0 ? -(long long)v : v;
    snprintf(out, n, "%s%lld.%06lld", v < 0 ? "-" : "", a / 1000000, a % 1000000);
}

int gpx_write(FILE* f, const char* title, uint32_t now, const gpx_trk_t* trk, int n_trk)
{
    if (!f) return -1;
    char tb[32];
    int e = 0;
    e |= fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<gpx version=\"1.1\" creator=\"Tab5 MeshCore Find My\" xmlns=\"http://www.topografix.com/GPX/1/1\"\n"
               " xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\"\n"
               " xmlns:gpx_style=\"http://www.topografix.com/GPX/gpx_style/0/2\"\n"
               " xsi:schemaLocation=\"http://www.topografix.com/GPX/1/1 http://www.topografix.com/GPX/1/1/gpx.xsd\">\n"
               "  <metadata>\n    <name>", f) == EOF;
    e |= put_esc(f, title) != 0;
    e |= fputs("</name>\n", f) == EOF;
    if (now) { iso_time(now, tb, sizeof(tb)); e |= fprintf(f, "    <time>%s</time>\n", tb) < 0; }
    e |= fputs("  </metadata>\n", f) == EOF;
    for (int t = 0; t < n_trk && !e; ++t) {
        const gpx_trk_t* k = &trk[t];
        if (!k->pts || k->n <= 0) continue;
        e |= fputs("  <trk>\n    <name>", f) == EOF;
        e |= put_esc(f, k->name ? k->name : "?") != 0;
        e |= fprintf(f, "</name>\n    <extensions><gpx_style:line><gpx_style:color>%06lX</gpx_style:color></gpx_style:line></extensions>\n"
                        "    <trkseg>\n", (unsigned long)(k->color & 0xFFFFFF)) < 0;
        for (int i = 0; i < k->n && !e; ++i) {
            const gpx_pt_t* p = &k->pts[i];
            char la[24], lo[24];
            deg6(p->lat_e6, la, sizeof(la));
            deg6(p->lon_e6, lo, sizeof(lo));
            e |= fprintf(f, "      <trkpt lat=\"%s\" lon=\"%s\">", la, lo) < 0;
            if (p->has_ele) {
                long a = p->ele_cm < 0 ? -(long)p->ele_cm : p->ele_cm;
                e |= fprintf(f, "<ele>%s%ld.%02ld</ele>", p->ele_cm < 0 ? "-" : "", a / 100, a % 100) < 0;
            }
            if (p->ts) { iso_time(p->ts, tb, sizeof(tb)); e |= fprintf(f, "<time>%s</time>", tb) < 0; }
            e |= fputs("</trkpt>\n", f) == EOF;
        }
        e |= fputs("    </trkseg>\n  </trk>\n", f) == EOF;
    }
    e |= fputs("</gpx>\n", f) == EOF;
    return e ? -1 : 0;
}

int gpx_sanitize(const char* in, char* out, size_t n)
{
    if (!out || n == 0) return 0;
    size_t k = 0, cap = n - 1 < 48 ? n - 1 : 48;
    for (; in && *in && k < cap; ++in) {
        char c = *in;
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) c = '-';
        if (k == 0 && (c == '.' || c == '-')) continue;
        if (c == '-' && k > 0 && out[k - 1] == '-') continue; /* no runs of dashes */
        out[k++] = c;
    }
    while (k > 0 && (out[k - 1] == '-' || out[k - 1] == '.')) k--;
    out[k] = 0;
    if (k >= 4 && strcasecmp(out + k - 4, ".gpx") == 0) { k -= 4; out[k] = 0; } /* the extension is added */
    return (int)k;
}
