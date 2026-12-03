// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
/*
 * Tab5-Meshtastic v2 — display bring-up.
 *
 * Landscape 1280x720 via PPA hardware rotation (LV_DISPLAY_ROTATION_90 +
 * use_ppa). 90 puts the Tab5 Keyboard accessory along the bottom edge.
 * 270 is that view turned 180 degrees. Do NOT switch to runtime LVGL
 * rotation — it corrupts the render.
 */

#include "lcd_tools.h"
#include "theme.h"
#include "nvs.h"

#include "m5_tab5_component.h"
#include "lvgl_port.h"
#include "lvgl_port_disp.h"
#include "lvgl_port_touch.h"

#include <esp_log.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "src/display/lv_display_private.h"

/* DMA2D is shared by the PPA rotation, the DSI copy and the JPEG decoder.
 * The map tile decoder try-locks this; flush never starts a present without
 * it, so a dropped frame keeps the last good image on screen. */
static SemaphoreHandle_t s_dma2d;
static lv_display_flush_cb_t s_port_flush;
static uint32_t s_flush_timeouts;
static uint32_t s_flush_drops;

SemaphoreHandle_t lcd_dma2d_lock(void) { return s_dma2d; }
static uint32_t s_presents;
uint32_t lcd_present_count(void) { return s_presents; }
uint32_t lcd_drop_count(void) { return s_flush_drops; }

/* ---- orientation (Settings > Display), read once before the display starts ---- */
int     g_scr_w = 1280, g_scr_h = 720;
uint8_t g_orient = ORIENT_LANDSCAPE;
static uint8_t orient_load(void)
{
    uint8_t o = ORIENT_LANDSCAPE;
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(h, "orient", &v) == ESP_OK && v <= 3) o = v;
        nvs_close(h);
    }
    return o;
}
extern "C" void orient_save(uint8_t o)
{
    if (o > 3) return;
    nvs_handle_t h;
    if (nvs_open("mcui", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "orient", o);
    nvs_commit(h);
    nvs_close(h);
}

/* Wait until the port has cleared `flushing`. Does not call flush_ready:
 * that would let LVGL reuse a buffer still being read by PPA/DSI. */
static bool wait_idle(lv_display_t* d, int64_t timeout_us)
{
    int64_t t0 = esp_timer_get_time();
    while (d->flushing) {
        int64_t el = esp_timer_get_time() - t0;
        if (el > timeout_us) return false;
        if (el > 2000) vTaskDelay(1);
    }
    return true;
}

static void guarded_flush(lv_display_t* d, const lv_area_t* a, uint8_t* px)
{
    /* Prefer the display over JPEG: retry briefly, then drop this frame
     * (previous complete frame stays on the panel). Never start a present
     * without the lock. */
    if (!s_dma2d || xSemaphoreTake(s_dma2d, pdMS_TO_TICKS(200)) != pdTRUE) {
        s_flush_drops++;
        if ((s_flush_drops % 16u) == 1u)
            ESP_LOGW("lcd", "flush dropped, DMA2D busy (%lu drops)", (unsigned long)s_flush_drops);
        lv_display_flush_ready(d);
        return;
    }
    if (lv_display_flush_is_last(d)) s_presents++;
    s_port_flush(d, a, px);
    /* The port already flush_ready after vsync. If vsync never arrives,
     * wait up to 2 s; last resort unsticks LVGL without starting another
     * present. */
    if (!wait_idle(d, 2000000)) {
        s_flush_timeouts++;
        ESP_LOGE("lcd", "display flush still busy after 2s (%lu) - unsticking, not starting a new present",
                 (unsigned long)s_flush_timeouts);
        if (d->flushing) lv_display_flush_ready(d);
    }
    xSemaphoreGive(s_dma2d);
}

static void flush_wait(lv_display_t* d)
{
    wait_idle(d, 2000000);
}

namespace {

const char* TAG = "lcd_tools";

lv_display_t* s_lvgl_disp      = nullptr;
lv_indev_t* s_lvgl_touch_indev = nullptr;

// Native panel is portrait 720x1280; PPA rotates it to landscape for LVGL.
constexpr uint32_t LCD_H_RES = 720;
constexpr uint32_t LCD_V_RES = 1280;

lv_display_rotation_t lcd_rotation_for_variant(const m5::tab5::m5tab5_variant_descriptor_t* variant)
{
    if (variant == nullptr) {
        return LV_DISPLAY_ROTATION_90;
    }
    switch (variant->variant_id) {
        case m5::tab5::M5TAB5_VARIANT_TAB5_LCD_ST7123_TOUCH_ST7123:
        case m5::tab5::M5TAB5_VARIANT_TAB5_LCD_ST7121_TOUCH_ST7121:
        case m5::tab5::M5TAB5_VARIANT_TAB5_LCD_ILI9881_TOUCH_GT911:
        default:
            return LV_DISPLAY_ROTATION_90;
    }
}

}  // namespace

esp_err_t app_lcd_lvgl_init(m5::tab5::m5tab5_component& board)
{
    if (s_lvgl_disp != nullptr) {
        ESP_LOGW(TAG, "LVGL already initialized, skipping duplicate init");
        return ESP_OK;
    }

    esp_lcd_panel_handle_t panel_handle = board.lcd_panel();
    if (panel_handle == nullptr) {
        ESP_LOGE(TAG, "LCD panel handle unavailable, call board.begin() first");
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "Initializing LVGL port...");
    lvgl_port_cfg_t lvgl_cfg   = {};
    lvgl_cfg.task_priority     = 6;
    /* app_snapshot_t (contacts + message ring) is copied on this task. */
    lvgl_cfg.task_stack        = 32768;
    lvgl_cfg.task_affinity     = 1;
    lvgl_cfg.task_max_sleep_ms = 500;
    lvgl_cfg.timer_period_ms   = 5;
    esp_err_t ret              = lvgl_port_init(&lvgl_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize LVGL port: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "Adding LVGL display...");
    lvgl_disp_cfg_t disp_cfg    = {};
    disp_cfg.panel_handle       = panel_handle;
    disp_cfg.hres               = LCD_H_RES;
    disp_cfg.vres               = LCD_V_RES;
    disp_cfg.buffer_size        = LCD_H_RES * LCD_V_RES;
    disp_cfg.color_format       = LV_COLOR_FORMAT_RGB565;
    disp_cfg.flags.full_refresh = 0;
    disp_cfg.flags.direct_mode  = 1;
    disp_cfg.flags.buff_spiram  = 1;

    const m5::tab5::m5tab5_variant_descriptor_t* variant = board.variant();
    (void)lcd_rotation_for_variant(variant);
    /* Panel is portrait 720x1280. Landscape = PPA rot 90 (keyboard along the
     * bottom), flipped landscape 270, portrait 0, flipped portrait 180. */
    g_orient = orient_load();
    static const lv_display_rotation_t k_rot[4] = { LV_DISPLAY_ROTATION_90, LV_DISPLAY_ROTATION_0,
                                                    LV_DISPLAY_ROTATION_270, LV_DISPLAY_ROTATION_180 };
    lv_display_rotation_t rotation = k_rot[g_orient];
    disp_cfg.flags.sw_rotate                             = (rotation != LV_DISPLAY_ROTATION_0);

    lvgl_disp_dsi_cfg_t dsi_cfg = {};
    dsi_cfg.sw_rotation         = rotation;
    dsi_cfg.flags.avoid_tearing = 1;
    dsi_cfg.flags.use_ppa       = (rotation != LV_DISPLAY_ROTATION_0);

    s_lvgl_disp = lvgl_port_add_disp_dsi(&disp_cfg, &dsi_cfg);
    if (s_lvgl_disp == nullptr) {
        ESP_LOGE(TAG, "Failed to add LVGL display");
        return ESP_FAIL;
    }

    if (s_dma2d == nullptr) s_dma2d = xSemaphoreCreateMutex();
    s_port_flush = s_lvgl_disp->flush_cb;
    lv_display_set_flush_cb(s_lvgl_disp, guarded_flush);
    lv_display_set_flush_wait_cb(s_lvgl_disp, flush_wait);
    g_scr_w = (int)lv_display_get_horizontal_resolution(s_lvgl_disp);
    g_scr_h = (int)lv_display_get_vertical_resolution(s_lvgl_disp);
    ESP_LOGI(TAG, "display %dx%d, orientation %u (rot %d)", g_scr_w, g_scr_h, (unsigned)g_orient, (int)rotation * 90);

    esp_lcd_touch_handle_t touch_handle = board.touch_panel();
    if (touch_handle != nullptr) {
        ESP_LOGI(TAG, "Adding LVGL touch input...");
        lvgl_touch_cfg_t touch_cfg = {};
        touch_cfg.disp             = s_lvgl_disp;
        touch_cfg.handle           = touch_handle;

        s_lvgl_touch_indev = lvgl_port_add_touch(&touch_cfg);
        if (s_lvgl_touch_indev == nullptr) {
            ESP_LOGW(TAG, "Failed to add LVGL touch input");
        } else if (dsi_cfg.sw_rotation != LV_DISPLAY_ROTATION_0) {
            lvgl_port_set_touch_rotation(s_lvgl_touch_indev, dsi_cfg.sw_rotation);
        }
    }

    ESP_LOGI(TAG, "LVGL initialized successfully");
    return ESP_OK;
}
