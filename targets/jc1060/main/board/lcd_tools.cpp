// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
/*
 * JC1060-Meshcore: display + touch for the Guition JC1060P470.
 *
 * Pins (Guition JC1060P470C_I_W_Y V1.0 schematic as published by LCD Wizard,
 * cross-checked with a community copy of the Guition Arduino demo and the
 * ESPHome community configs):
 *   DSI PHY power  : on-chip LDO channel 3 @ 2500 mV
 *   DSI            : 2 lanes, JD9165 1024x600, Guition vendor init sequence
 *   Panel reset    : not driven (GPIO0 on newer boards, GPIO5 on older ones;
 *                    the Guition demo runs with it NC and soft-resets)
 *   Backlight      : GPIO23, active high, LEDC PWM. Also the panel reset
 *                    on this board, so it is never dimmed to 0 after init.
 *   Touch GT911    : I2C SDA GPIO7, SCL GPIO8, addr 0x5D (0x14 fallback);
 *                    RST/INT not driven (reports disagree on the RST pin)
 */
#include "lcd_tools.h"
#include "theme.h"
#include "nvs.h"

#include "esp_lvgl_port.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "esp_ldo_regulator.h"
#include "esp_lcd_touch_gt911.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"

#include "esp_lcd_jd9165.h"
#include "freertos/semphr.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "src/display/lv_display_private.h"

/* DMA2D is shared by the PPA rotation, the DSI copy and the JPEG decoder.
 * The map tile decoder and LVGL's flush take turns on it, and a flush that
 * never completes is timed out instead of hanging LVGL forever. */
static SemaphoreHandle_t s_dma2d;
static lv_display_flush_cb_t s_port_flush;
static bool s_flush_held;
static uint32_t s_flush_timeouts;
static uint32_t s_flush_drops;

SemaphoreHandle_t lcd_dma2d_lock(void) { return s_dma2d; }

/* Wait until the port has cleared `flushing`. Does not call flush_ready:
 * that would let LVGL reuse a buffer still in flight. */
static bool wait_idle(lv_display_t* d, int64_t timeout_us)
{
    int64_t t0 = esp_timer_get_time();
    while (d->flushing) {
        int64_t el = esp_timer_get_time() - t0;
        if (el > timeout_us) return false;
        if (el > 2000) vTaskDelay(1); /* let IDLE run so the watchdog stays fed */
    }
    return true;
}

/* Each chunk: take DMA2D, rotate + copy, wait for the copy, release.
 * Never start a present without the lock: drop the frame instead so the
 * last complete image stays on screen. */
/* ---- IRAM-safe DSI callbacks (CONFIG_LCD_DSI_ISR_IRAM_SAFE) ----
 * esp_lvgl_port registers its DPI "colour transfer done" callback from flash
 * with the lv_display_t (PSRAM) as context and calls lv_disp_flush_ready() in
 * the ISR, which IRAM-safe mode rejects. Those callbacks are replaced here by
 * IRAM ones on an internal-RAM context that only give a semaphore and count
 * refreshes; guarded_flush() then calls lv_display_flush_ready() on the LVGL
 * task. With the DW-GDMA ISR IRAM-safe the DPI refresh keeps running through
 * flash writes (contact / message saves), which was the flicker. */
typedef struct {
    StaticSemaphore_t done_buf;
    SemaphoreHandle_t done;
    volatile uint32_t vsync_n;
    volatile int64_t vsync_last_us;
    volatile int64_t vsync_maxgap_us;
} jc_dsi_ctx_t;
static jc_dsi_ctx_t* s_dsi;

static bool IRAM_ATTR jc_dsi_trans_done(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t*, void* user_ctx)
{
    jc_dsi_ctx_t* c = (jc_dsi_ctx_t*)user_ctx;
    BaseType_t hp = pdFALSE;
    if (xPortInIsrContext()) xSemaphoreGiveFromISR(c->done, &hp);
    else xSemaphoreGive(c->done); /* CPU-copy path runs on the caller's task */
    return hp == pdTRUE;
}

static bool IRAM_ATTR jc_dsi_refresh_done(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t*, void* user_ctx)
{
    jc_dsi_ctx_t* c = (jc_dsi_ctx_t*)user_ctx;
    int64_t now = esp_timer_get_time();
    if (c->vsync_last_us) {
        int64_t g = now - c->vsync_last_us;
        if (g > c->vsync_maxgap_us) c->vsync_maxgap_us = g;
    }
    c->vsync_last_us = now;
    c->vsync_n++;
    return false;
}

uint32_t lcd_vsync_stats(uint32_t* max_gap_ms)
{
    if (!s_dsi) { if (max_gap_ms) *max_gap_ms = 0; return 0; }
    if (max_gap_ms) *max_gap_ms = (uint32_t)(s_dsi->vsync_maxgap_us / 1000);
    s_dsi->vsync_maxgap_us = 0;
    return s_dsi->vsync_n;
}

/* Every 5 s on the LVGL timer (no drawing): warn on a refresh gap over 25 ms
 * (a 60 Hz frame is 16.7 ms), plus a summary once a minute. */
static void vsync_watch_cb(lv_timer_t*)
{
    static uint32_t last_n, ticks;
    uint32_t gap = 0, n = lcd_vsync_stats(&gap);
    ++ticks;
    if (gap > 25 || ticks % 12 == 0)
        ESP_LOGW("lcd", "DSI refresh: %lu frames in 5 s, max gap %lu ms%s", (unsigned long)(n - last_n),
                 (unsigned long)gap, gap > 25 ? "  (GAP)" : "");
    last_n = n;
}

static esp_err_t jc_dsi_callbacks_install(esp_lcd_panel_handle_t panel)
{
    s_dsi = (jc_dsi_ctx_t*)heap_caps_calloc(1, sizeof(jc_dsi_ctx_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(s_dsi, ESP_ERR_NO_MEM, "lcd", "dsi ctx");
    s_dsi->done = xSemaphoreCreateBinaryStatic(&s_dsi->done_buf);
    esp_lcd_dpi_panel_event_callbacks_t cbs = {};
    cbs.on_color_trans_done = jc_dsi_trans_done;
    cbs.on_refresh_done = jc_dsi_refresh_done;
    esp_err_t e = esp_lcd_dpi_panel_register_event_callbacks(panel, &cbs, s_dsi);
    if (e != ESP_OK) ESP_LOGE("lcd", "DSI IRAM callbacks NOT registered: %s", esp_err_to_name(e));
    else ESP_LOGI("lcd", "DSI callbacks IRAM-safe (ctx internal %d)", (int)esp_ptr_internal(s_dsi));
    return e;
}

static void guarded_flush(lv_display_t* d, const lv_area_t* a, uint8_t* px)
{
    if (!s_dma2d || xSemaphoreTake(s_dma2d, pdMS_TO_TICKS(200)) != pdTRUE) {
        s_flush_drops++;
        if ((s_flush_drops % 16u) == 1u)
            ESP_LOGW("lcd", "flush dropped, DMA2D busy (%lu drops)", (unsigned long)s_flush_drops);
        lv_display_flush_ready(d);
        return;
    }
    xSemaphoreTake(s_dsi->done, 0); /* drop a stale completion */
    s_port_flush(d, a, px);
    /* Partial mode: the port leaves flush_ready to the transfer-done callback,
     * which now only gives s_dsi->done. */
    if (xSemaphoreTake(s_dsi->done, pdMS_TO_TICKS(2000)) == pdTRUE) lv_display_flush_ready(d);
    if (!wait_idle(d, 0)) {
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

static void flush_done_ev(lv_event_t*)
{
    if (s_flush_held) { s_flush_held = false; xSemaphoreGive(s_dma2d); }
}


/* ---- orientation (Settings > Display), read once before the display starts ---- */
int     g_scr_w = 600, g_scr_h = 1024;
uint8_t g_orient = ORIENT_PORTRAIT;
static uint8_t orient_load(void)
{
    uint8_t o = ORIENT_PORTRAIT;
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

namespace {
const char* TAG = "jc1060_lcd";

constexpr uint32_t LCD_H_RES = 1024;
constexpr uint32_t LCD_V_RES = 600;
constexpr int PIN_BL      = 23;

/* Portrait: 90 or 270. Flip this one value to turn the UI upside down. */
#define JC1060_PORTRAIT_ROT 90
constexpr int PIN_TP_SDA  = 7;
constexpr int PIN_TP_SCL  = 8;
constexpr int PIN_LCD_RST = 0; /* hardware reset + 120 ms before the init table */

lv_display_t* s_disp = nullptr;
esp_lcd_touch_handle_t s_tp = nullptr;
uint16_t s_gt_xmax = 0, s_gt_ymax = 0;
uint8_t s_gt_sw1 = 0;

esp_err_t backlight_init(void)
{
    ledc_timer_config_t t = {};
    t.speed_mode      = LEDC_LOW_SPEED_MODE;
    t.duty_resolution = LEDC_TIMER_10_BIT;
    t.timer_num       = LEDC_TIMER_0;
    t.freq_hz         = 5000;
    t.clk_cfg         = LEDC_AUTO_CLK;
    ESP_RETURN_ON_ERROR(ledc_timer_config(&t), TAG, "ledc timer");
    ledc_channel_config_t c = {};
    c.gpio_num   = PIN_BL;
    c.speed_mode = LEDC_LOW_SPEED_MODE;
    c.channel    = LEDC_CHANNEL_0;
    c.timer_sel  = LEDC_TIMER_0;
    c.duty       = 0;
    return ledc_channel_config(&c);
}

void backlight_set(uint32_t duty)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

/* The GT911 on this board ships configured for 800x480 (its own config
 * 0x8048..0x804B) and reports in that range; the panel is 1024x600. Scale. */
void touch_scale(esp_lcd_touch_handle_t, uint16_t* x, uint16_t* y, uint16_t*, uint8_t* n, uint8_t)
{
    uint16_t gx = s_gt_xmax ? s_gt_xmax : LCD_H_RES;
    uint16_t gy = s_gt_ymax ? s_gt_ymax : LCD_V_RES;
    for (uint8_t i = 0; i < *n; ++i) {
        uint32_t mx = (uint32_t)x[i] * LCD_H_RES / gx;
        uint32_t my = (uint32_t)y[i] * LCD_V_RES / gy;
        if (mx >= LCD_H_RES) mx = LCD_H_RES - 1;
        if (my >= LCD_V_RES) my = LCD_V_RES - 1;
        /* Stay in native 1024x600 panel coordinates: LVGL 9.6's
         * indev_pointer_proc() rotates the point itself with
         * lv_display_rotate_point() (rot 90: x = 599 - y, y = x), which is
         * the mapping the corner tests confirmed. Rotating here as well
         * applied it twice. */
#ifdef JC1060_TOUCH_MARK
        if (i == 0) ESP_LOGI(TAG, "TOUCH raw=(%u,%u) mapped=(%u,%u)", x[i], y[i], (unsigned)mx, (unsigned)my);
#endif
        x[i] = (uint16_t)mx;
        y[i] = (uint16_t)my;
    }
}

#ifdef JC1060_TOUCH_MARK
lv_obj_t* s_mark = nullptr;
lv_indev_t* s_mark_indev = nullptr;
void mark_timer_cb(lv_timer_t* t)
{
    lv_indev_t* ind = (lv_indev_t*)lv_timer_get_user_data(t);
    if (lv_indev_get_state(ind) == LV_INDEV_STATE_PRESSED) {
        lv_point_t p;
        lv_indev_get_point(ind, &p);
        lv_obj_set_pos(s_mark, p.x - 7, p.y - 7);
        lv_obj_move_foreground(s_mark);
        lv_obj_remove_flag(s_mark, LV_OBJ_FLAG_HIDDEN);
    }
}
#endif

esp_lcd_touch_handle_t touch_init(void)
{
    i2c_master_bus_config_t bus_cfg = {};
    bus_cfg.i2c_port          = I2C_NUM_0;
    bus_cfg.sda_io_num        = (gpio_num_t)PIN_TP_SDA;
    bus_cfg.scl_io_num        = (gpio_num_t)PIN_TP_SCL;
    bus_cfg.clk_source        = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    bus_cfg.flags.enable_internal_pullup = 1;
    i2c_master_bus_handle_t bus = nullptr;
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK) {
        ESP_LOGW(TAG, "touch I2C bus failed");
        return nullptr;
    }
    uint8_t addr = 0;
    if (i2c_master_probe(bus, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, 50) == ESP_OK)
        addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS;
    else if (i2c_master_probe(bus, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP, 50) == ESP_OK)
        addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP;
    if (!addr) {
        ESP_LOGW(TAG, "GT911 not found on 0x5D/0x14");
        return nullptr;
    }
    ESP_LOGI(TAG, "GT911 at 0x%02x", addr);

    /* Same fields as ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG(); that macro's
     * designator order does not compile as C++. */
    esp_lcd_panel_io_i2c_config_t io_cfg = {};
    io_cfg.dev_addr            = addr;
    io_cfg.scl_speed_hz        = 400000;
    io_cfg.control_phase_bytes = 1;
    io_cfg.dc_bit_offset       = 0;
    io_cfg.lcd_cmd_bits        = 16;
    io_cfg.flags.disable_control_phase = 1;
    esp_lcd_panel_io_handle_t io = nullptr;
    if (esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io) != ESP_OK) return nullptr;

    /* Read-only: GT911 config 0x8047..0x804D (version, X max, Y max, touch
     * count, module switch 1). Nothing is written to the chip. */
    {
        uint8_t c[7] = {};
        if (esp_lcd_panel_io_rx_param(io, 0x8047, c, sizeof(c)) == ESP_OK) {
            s_gt_xmax = c[1] | (c[2] << 8);
            s_gt_ymax = c[3] | (c[4] << 8);
            s_gt_sw1  = c[6];
            ESP_LOGI(TAG, "GT911 cfg ver=0x%02x xmax=%u ymax=%u touches=%u sw1=0x%02x (X2Y=%d)",
                     c[0], s_gt_xmax, s_gt_ymax, c[5], c[6], (c[6] >> 3) & 1);
        } else {
            ESP_LOGW(TAG, "GT911 cfg read failed");
        }
    }
    esp_lcd_touch_io_gt911_config_t gt_cfg = { .dev_addr = addr };
    esp_lcd_touch_config_t tp_cfg = {};
    tp_cfg.x_max        = LCD_H_RES;
    tp_cfg.y_max        = LCD_V_RES;
    tp_cfg.rst_gpio_num = GPIO_NUM_NC;
    tp_cfg.int_gpio_num = GPIO_NUM_NC;
    tp_cfg.driver_data  = &gt_cfg;
    tp_cfg.process_coordinates = touch_scale;
    esp_lcd_touch_handle_t tp = nullptr;
    if (esp_lcd_touch_new_i2c_gt911(io, &tp_cfg, &tp) != ESP_OK) {
        ESP_LOGW(TAG, "GT911 init failed");
        return nullptr;
    }
    return tp;
}
#ifdef JC1060_TOUCH_DIAG
void touch_diag_task(void*)
{
    for (int n = 0; n < 600; ++n) {
        esp_lcd_touch_point_data_t pts[5] = {};
        uint8_t cnt = 0;
        if (lvgl_port_lock(50)) {
            esp_err_t r = esp_lcd_touch_read_data(s_tp);
            esp_lcd_touch_get_data(s_tp, pts, &cnt, 5);
            lvgl_port_unlock();
            if (r != ESP_OK) ESP_LOGW(TAG, "diag read err %s", esp_err_to_name(r));
        }
        if (cnt) ESP_LOGI(TAG, "diag touch cnt=%u x=%u y=%u", cnt, pts[0].x, pts[0].y);
        else if (n % 25 == 0) ESP_LOGI(TAG, "diag tick %d no touch", n);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    vTaskDelete(nullptr);
}
#endif
}  // namespace

/* for the UI (lock / blank) and shutdown: 10-bit duty, 1024 = full */
void board_backlight_set(uint32_t duty) { backlight_set(duty); }

esp_err_t app_lcd_lvgl_init(void)
{
    if (s_disp) return ESP_OK;

    esp_ldo_channel_handle_t ldo = nullptr;
    esp_ldo_channel_config_t ldo_cfg = {};
    ldo_cfg.chan_id    = 3;
    ldo_cfg.voltage_mv = 2500;
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &ldo), TAG, "DSI PHY LDO");

    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "backlight");

    /* On this board GPIO23 is both backlight enable and the panel's reset
     * line (HA forum JC1060P470 thread). Holding it low (LEDC duty 0) keeps
     * the JD9165 in reset and every DSI command stalls. Pulse it low, then
     * keep it high (full duty) for the life of the app. */
    backlight_set(1024); /* 2^10 = truly 100%, no low glitch on the shared reset line */
    vTaskDelay(pdMS_TO_TICKS(150));
    ESP_LOGI(TAG, "panel out of reset (GPIO23 high)");

    s_tp = touch_init(); /* before DSI: also proves the I2C/touch wiring */

    esp_lcd_dsi_bus_handle_t dsi_bus = nullptr;
    esp_lcd_dsi_bus_config_t bus_cfg = JD9165_PANEL_BUS_DSI_2CH_CONFIG();
    bus_cfg.lane_bit_rate_mbps = 750; /* ESPHome JC1060P470 model, known good */
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &dsi_bus), TAG, "dsi bus");

    esp_lcd_panel_io_handle_t io = nullptr;
    esp_lcd_dbi_io_config_t dbi_cfg = JD9165_PANEL_IO_DBI_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(dsi_bus, &dbi_cfg, &io), TAG, "dbi io");

    esp_lcd_dpi_panel_config_t dpi_cfg = JD9165_1024_600_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB565);
    dpi_cfg.num_fbs = 1;
    /* Timings from ESPHome's mipi_dsi JC1060P470 model (known-good on this hardware). */
    dpi_cfg.dpi_clock_freq_mhz          = 54;
    dpi_cfg.video_timing.hsync_pulse_width = 40;
    dpi_cfg.video_timing.hsync_back_porch  = 160;
    dpi_cfg.video_timing.hsync_front_porch = 160;
    dpi_cfg.video_timing.vsync_pulse_width = 10;
    dpi_cfg.video_timing.vsync_back_porch  = 23;
    dpi_cfg.video_timing.vsync_front_porch = 12;
    jd9165_vendor_config_t vendor = {};
    vendor.mipi_config.dsi_bus    = dsi_bus;
    vendor.mipi_config.dpi_config = &dpi_cfg;
    esp_lcd_panel_dev_config_t panel_cfg = {};
    panel_cfg.reset_gpio_num = PIN_LCD_RST;
    panel_cfg.rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_cfg.bits_per_pixel = 16;
    panel_cfg.vendor_config  = &vendor;
    esp_lcd_panel_handle_t panel = nullptr;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_jd9165(io, &panel_cfg, &panel), TAG, "jd9165");
    ESP_LOGI(TAG, "jd9165 created, hardware reset on GPIO0");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "panel reset");
    ESP_LOGI(TAG, "panel init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "panel init");

    lvgl_port_cfg_t lvgl_cfg   = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_priority     = 6;
    /* app_snapshot_t (contacts + message ring) is copied on this task. */
    lvgl_cfg.task_stack        = 32768;
    lvgl_cfg.task_affinity     = 1;
    lvgl_cfg.task_max_sleep_ms = 500;
    lvgl_cfg.timer_period_ms   = 5;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&lvgl_cfg), TAG, "lvgl port");

    lvgl_port_display_cfg_t disp_cfg = {};
    disp_cfg.io_handle     = io;
    disp_cfg.panel_handle  = panel;
    disp_cfg.buffer_size   = LCD_H_RES * 100;
    disp_cfg.double_buffer = true;
    disp_cfg.hres          = LCD_H_RES;
    disp_cfg.vres          = LCD_V_RES;
    disp_cfg.color_format  = LV_COLOR_FORMAT_RGB565;
    disp_cfg.flags.buff_spiram = 1;
    disp_cfg.flags.sw_rotate   = 1; /* PPA rotation (CONFIG_LVGL_PORT_ENABLE_PPA) */
    lvgl_port_display_dsi_cfg_t dsi_cfg = {};
    dsi_cfg.flags.avoid_tearing = 0;
    /* The port's own (flash, PSRAM-context) DPI callback registration is
     * rejected in IRAM-safe mode; jc_dsi_callbacks_install() replaces it.
     * Quiet that one expected error line. */
    esp_log_level_set("lcd.dsi.dpi", ESP_LOG_NONE);
    s_disp = lvgl_port_add_disp_dsi(&disp_cfg, &dsi_cfg);
    esp_log_level_set("lcd.dsi.dpi", ESP_LOG_INFO);
    if (!s_disp) {
        ESP_LOGE(TAG, "lvgl_port_add_disp_dsi failed");
        return ESP_FAIL;
    }
    ESP_RETURN_ON_ERROR(jc_dsi_callbacks_install(panel), TAG, "dsi callbacks");
    lv_timer_create(vsync_watch_cb, 5000, nullptr);
    s_dma2d = xSemaphoreCreateMutex();
    s_port_flush = s_disp->flush_cb;
    lv_display_set_flush_cb(s_disp, guarded_flush);
    lv_display_set_flush_wait_cb(s_disp, flush_wait);

    esp_lcd_touch_handle_t tp = s_tp;
    if (tp) {
        lvgl_port_touch_cfg_t tcfg = {};
        tcfg.disp   = s_disp;
        tcfg.handle = tp;
        lv_indev_t* ind = lvgl_port_add_touch(&tcfg);
        ESP_LOGI(TAG, "LVGL touch indev %p", ind);
#ifdef JC1060_TOUCH_MARK
        s_mark_indev = ind;
#endif
#ifdef JC1060_TOUCH_DIAG
        xTaskCreate(touch_diag_task, "tdiag", 4096, nullptr, 3, nullptr);
#endif
    } else {
        ESP_LOGW(TAG, "no touch handle");
    }
    if (lvgl_port_lock(1000)) {
        /* Panel is landscape 1024x600. Portrait = rot 90 (as before), flipped
         * portrait 270, landscape 0, flipped landscape 180. */
        g_orient = orient_load();
        static const lv_display_rotation_t k_rot[4] = { LV_DISPLAY_ROTATION_0, LV_DISPLAY_ROTATION_90,
                                                        LV_DISPLAY_ROTATION_180, LV_DISPLAY_ROTATION_270 };
        lv_display_set_rotation(s_disp, k_rot[g_orient]);
        g_scr_w = (int)lv_display_get_horizontal_resolution(s_disp);
        g_scr_h = (int)lv_display_get_vertical_resolution(s_disp);
#ifdef JC1060_TOUCH_MARK
        /* Debug dot lives on the (rotated) active screen, created after the
         * rotation so it uses logical 600x1024 coordinates. */
        if (s_mark_indev) {
            s_mark = lv_obj_create(lv_screen_active());
            lv_obj_add_flag(s_mark, LV_OBJ_FLAG_FLOATING);
            lv_obj_set_size(s_mark, 14, 14);
            lv_obj_set_style_radius(s_mark, 7, 0);
            lv_obj_set_style_bg_color(s_mark, lv_color_hex(0xFF0000), 0);
            lv_obj_set_style_bg_opa(s_mark, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(s_mark, 0, 0);
            lv_obj_remove_flag(s_mark, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(s_mark, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_flag(s_mark, LV_OBJ_FLAG_HIDDEN);
            lv_timer_create(mark_timer_cb, 20, s_mark_indev);
        }
#endif
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "display %dx%d, orientation %u", g_scr_w, g_scr_h, (unsigned)g_orient);
    return ESP_OK;
}
