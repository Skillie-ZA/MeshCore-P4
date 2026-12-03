// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Parse a Find My invite DM (meshcore://channel/add or "name:" / "key:" prose).
 * No LVGL, so it can be tested on the host.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "app_state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char    name[MC_NAME_LEN];
    uint8_t secret[16];
    bool    have_name;
    bool    have_secret;
} fm_invite_t;

/* True if name and 16-byte secret were both found. */
bool fm_invite_parse(const char* text, fm_invite_t* out);

/* Cheap scan: this text looks like a Find My invite, or a (i/n) part of one. */
bool fm_invite_looks(const char* text);

/* Location-sharing invite ("share locations" / "private channel name:").
 * A bare meshcore://channel/add link is not one of these. */
bool fm_invite_location(const char* text);

/* Official channel link: meshcore://channel/add?name=&secret=
 * A leading '#' is kept. secret may be absent (hashtag). region_scope is ignored.
 * True when the name is 1..31 bytes. */
typedef struct {
    char    name[MC_NAME_LEN];
    uint8_t secret[16];
    bool    have_name;
    bool    have_secret;
} ch_link_t;

bool ch_link_parse(const char* text, ch_link_t* out);

/* If text starts with "(i/n) ", return the body and set *part / *total (1-based).
 * Otherwise return text and set *part = *total = 0. */
const char* fm_invite_strip_part(const char* text, int* part, int* total);

/* Join DM parts from the same sender in *s, in (i/n) order. If there are no
 * numbered parts, copies start->text. */
void fm_invite_gather(const app_snapshot_t* s, const mc_msg_t* start, char* out, size_t n);

#ifdef __cplusplus
}
#endif
