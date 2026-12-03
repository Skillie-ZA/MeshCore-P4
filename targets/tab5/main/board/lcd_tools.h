// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
/*
 * Tab5-Meshtastic v2 — display bring-up.
 *
 * Initializes LVGL on the Tab5 panel in landscape 1280x720 using PPA HARDWARE
 * rotation (90 degrees) in the display init. 90 is the keyboard-dock landscape;
 * 270 is that same view turned 180 degrees. Runtime LVGL rotation corrupts the
 * render and must not be used.
 */
#ifndef LCD_TOOLS_H
#define LCD_TOOLS_H

#include <esp_err.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace m5 {
namespace tab5 {
class m5tab5_component;
}
}  // namespace m5

// Initialize LVGL using the native LCD/touch handles from m5_tab5_component.
// Call after board.begin() has populated the panel handle.
esp_err_t app_lcd_lvgl_init(m5::tab5::m5tab5_component& board);

/* Taken by DMA2D users outside LVGL (the JPEG tile decoder). */
SemaphoreHandle_t lcd_dma2d_lock(void);
uint32_t lcd_present_count(void); /* full-frame presents so far */
uint32_t lcd_drop_count(void);    /* flushes dropped on DMA2D contention */

#endif  // LCD_TOOLS_H
