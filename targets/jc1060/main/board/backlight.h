// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * JC1060P470 LCD backlight level. lcd_tools.cpp sets up the backlight PWM
 * (GPIO23, LEDC low-speed channel 0, timer 0, 10-bit, 5 kHz) and turns it
 * fully on; this only changes the duty on that same channel. Same API as the
 * Tab5 backlight, so the shared dim / lock UI code is unchanged.
 */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 0..1000 per mille of full brightness, immediately (cancels a fade). */
void backlight_set_permille(uint16_t pm);
/* Ramp smoothly from the current level to pm over ms milliseconds. */
void backlight_fade_to(uint16_t pm, uint32_t ms);

#ifdef __cplusplus
}
#endif
