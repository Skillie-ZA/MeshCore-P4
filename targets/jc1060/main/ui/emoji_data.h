// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once
#include <stdint.h>
#define EMOJI_PX 20
#define EMOJI_COUNT 815
#define EMOJI_CATS 9
#define EMOJI_BYTES (EMOJI_PX * EMOJI_PX * 3)
/* key: codepoint, or for flags (first regional indicator << 8) | second letter index */
typedef struct { uint32_t key; uint32_t off; const char* utf8; } emoji_ent_t;
typedef struct { const char* name; const uint16_t* idx; uint16_t n; uint16_t icon; } emoji_cat_t;
#ifdef __cplusplus
extern "C" {
#endif
extern const uint8_t* const emoji_pool;
extern const emoji_ent_t emoji_table[EMOJI_COUNT];
extern const emoji_cat_t emoji_cats[EMOJI_CATS];
#ifdef __cplusplus
}
#endif
