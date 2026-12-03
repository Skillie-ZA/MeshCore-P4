// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once
#include "lvgl.h"
/* Colour emoji (Twemoji, CC-BY 4.0) as an LVGL image-font fallback. */
void emoji_init(void);
const lv_image_dsc_t* emoji_image(int idx); /* by table index */
