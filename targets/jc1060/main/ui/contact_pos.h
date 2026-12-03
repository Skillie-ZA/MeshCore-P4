// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once
#include "app_state.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Shared "best known position" for a contact: the newest of the radio's
 * advert lat/lon, the telemetry overlay (telpos), and a Find My fix
 * (beacon, telemetry reply, relay or team). */

enum {
    CP_NONE = 0,
    CP_ADVERT,
    CP_TELEM,
    CP_FINDMY
};

typedef struct {
    bool     has;
    int32_t  lat_e6, lon_e6;
    uint8_t  src;      /* CP_* */
    uint8_t  fm_kind;  /* Find My FS_* when src is CP_FINDMY (or a more specific telem/advert kind) */
    uint32_t advert_ts; /* unix last-heard, 0 if unknown */
    int32_t  fix_up;    /* board up-time (s) of this fix; may be < 0 for an advert older than boot */
    int      age_s;     /* seconds, -1 if unknown */
} contact_pos_t;

bool contact_best_pos(const app_snapshot_t* s, const uint8_t pubkey[32], contact_pos_t* out);
const char* contact_pos_source(const contact_pos_t* p);
void contact_pos_fmt_age(const contact_pos_t* p, char* out, size_t n);
uint32_t contact_pos_gen(void);
void contact_pos_bump(void);

/* Open the compass, or start follow-the-leader and go to the main map. */
void ui_compass_open(const uint8_t key[32]);
bool ui_follow_leader_open(const uint8_t key[32]);

#ifdef __cplusplus
}
#endif
