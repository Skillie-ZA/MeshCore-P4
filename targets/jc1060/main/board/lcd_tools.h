// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
/*
 * JC1060-Meshcore: board bring-up for the Guition JC1060P470
 * (ESP32-P4, 7" 1024x600 JD9165 MIPI-DSI, GT911 touch). Native landscape,
 * no rotation.
 */
#pragma once
#include <esp_err.h>

/* Powers the DSI PHY, starts the panel, backlight and touch, then LVGL. */
esp_err_t app_lcd_lvgl_init(void);

/* Backlight PWM, 10-bit duty: 0 off, 1024 full. */
#include <stdint.h>
void board_backlight_set(uint32_t duty);

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
/* Taken by DMA2D users outside LVGL (the JPEG tile decoder). */
SemaphoreHandle_t lcd_dma2d_lock(void);

/* DSI refresh count since boot; *max_gap_ms = longest refresh gap since the last call (then reset). */
uint32_t lcd_vsync_stats(uint32_t* max_gap_ms);
