// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
#include "esp_system.h"
/*
 * Tab5-Meshcore — companion client for a Meshcore radio.
 *
 * Boot order matches the Meshtastic client: board and C6 power, display,
 * then esp-hosted, then NimBLE. The companion link is BLE Nordic UART.
 */

#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "m5_tab5_component.h"
#include "m5tab5_rtc.h"
#include "esp_hosted.h"
#include "nimble/nimble_port.h"

#include "lcd_tools.h"
#include "ui_shell.h"
#include "keyboard.h"
#include "app_state.h"
#include "settings.h"
#include "ext_power.h"
#include "ble_transport.h"
#include "c6_fw.h"
#include "wifi_mgr.h"
#include "tile_net.h"
#include "temps.h"
#include "m5_gps.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"

static const char* TAG = "tab5-meshcore";
static m5::tab5::m5tab5_component s_board;

/* Settings / power menu "Shut down": the board's PMIC power-off pulse
 * (PI4IOE5V6408 0x44 P4), then deep sleep with no wake source as fallback. */
extern "C" void board_power_off(void)
{
    ESP_LOGI(TAG, "power off requested from the UI");
    vTaskDelay(pdMS_TO_TICKS(50));
    s_board.power_off();
}

extern "C" esp_err_t board_ext5v_enable(bool on)
{
    esp_err_t e = s_board.ext5v_enable(on);
    ESP_LOGI(TAG, "External 5V (Port A / M5-Bus) %s: %s", on ? "enabled" : "disabled", esp_err_to_name(e));
    return e;
}

/* INA226 on the SYS I2C bus (G31/G32, address 0x41) measures the NP-F550-style
 * 2S pack (about 6.0–8.4 V). Current into the pack is positive (the Tab5 shunt
 * reports charge as a negative current). Readings outside 5.5–9.0 V are treated
 * as "no battery" (no pack, or a 5 V rail). */
static bool s_ina_ok;
static bool s_ina_have;     /* last sample was a believable pack voltage */
static int  s_ina_pack_mv;  /* smoothed pack millivolts */
static int  s_ina_ma;       /* milliamps into the pack */
static int64_t s_ina_us;

static int pack_pct(int pack_mv)
{
    if (pack_mv < 5500) return -1;
    int p = (pack_mv - 6000) * 100 / (8400 - 6000);
    return p < 0 ? 0 : p > 100 ? 100 : p;
}

static void ina_sample(void)
{
    if (!s_ina_ok) return;
    int64_t now = esp_timer_get_time();
    if (s_ina_us && now - s_ina_us < 2000000) return;
    m5::tab5::m5tab5_component::ina226_reading_t r{};
    if (s_board.ina226_read(&r) != ESP_OK) {
        s_ina_have = false;
        s_ina_pack_mv = 0;
        s_ina_ma = 0;
        s_ina_us = now;
        return;
    }
    int pack_mv = (int)(r.bus_voltage_v * 1000.f + 0.5f);
    int ma = (int)(-r.current_a * 1000.f);
    bool ok = pack_mv >= 5500 && pack_mv <= 9000;
    if (ok) {
        if (!s_ina_have) s_ina_pack_mv = pack_mv;
        else s_ina_pack_mv = (s_ina_pack_mv * 7 + pack_mv * 3 + 5) / 10; /* light EMA */
        s_ina_ma = ma;
        s_ina_have = true;
    } else {
        s_ina_have = false;
        s_ina_pack_mv = 0;
        s_ina_ma = 0;
    }
    s_ina_us = now;
    static bool logged;
    if (!logged) {
        logged = true;
        ESP_LOGI(TAG, "battery: %d mV (%d%%) %+d mA%s", s_ina_pack_mv, pack_pct(s_ina_pack_mv),
                 s_ina_ma, s_ina_have ? (s_ina_ma > 50 ? " charging" : "") : " (no pack)");
    }
}

extern "C" int board_batt_mv(void)
{
    if (!s_ina_ok) return 0;
    ina_sample();
    return s_ina_have ? s_ina_pack_mv : 0;
}

extern "C" int board_batt_pct(void)
{
    if (!s_ina_ok) return -1;
    ina_sample();
    return s_ina_have ? pack_pct(s_ina_pack_mv) : -1;
}

extern "C" int board_charge_ma(void)
{
    if (!s_ina_ok) return 0;
    ina_sample();
    return s_ina_have ? s_ina_ma : 0;
}

/* MeshCore telemetry / advert hook (pack millivolts). */
extern "C" uint16_t native_board_batt_mv(void)
{
    int mv = board_batt_mv();
    return mv > 0 ? (uint16_t)mv : 0;
}

static void sync_clock_from_rtc(void)
{
    if (m5::tab5::m5tab5_rtc_init() != ESP_OK) return;
    m5::tab5::m5tab5_rtc_datetime_t dt;
    if (m5::tab5::m5tab5_rtc_get_datetime(&dt) != ESP_OK) return;
    if (dt.date.year < 2024) return;
    struct tm t = dt.to_tm();
    time_t secs = mktime(&t);
    if (secs < 0) return;
    struct timeval tv = {};
    tv.tv_sec = secs;
    settimeofday(&tv, nullptr);
    ESP_LOGI(TAG, "clock set from RTC year %d", dt.date.year);
}


/* USB console: "wifiprobe" starts Wi-Fi and scans once (logs only the count and
 * best RSSI; never connects). For checking the C6 Wi-Fi path from a PC. */
#ifdef UI_SELFTEST
extern "C" void ui_selftest_request(void);
extern "C" void orient_save(uint8_t o);
#endif
static void console_task(void*)
{
    char line[32];
    int n = 0;
    for (;;) {
        int c = fgetc(stdin);
        if (c == EOF) { clearerr(stdin); vTaskDelay(pdMS_TO_TICKS(200)); continue; }
        if (c == '\r' || c == '\n') {
            line[n] = 0;
            if (strcmp(line, "wifiprobe") == 0) { ESP_LOGI(TAG, "console: wifi probe"); wifi_mgr_probe(); }
#ifdef UI_SELFTEST
            /* layout self-test build only: "selftest" steps through the screens; "rot N" stores the
             * orientation used at the next start (0 landscape, 1 portrait, 2/3 upside down) */
            else if (strcmp(line, "selftest") == 0) ui_selftest_request();
            else if (strncmp(line, "rot ", 4) == 0 && line[4] >= '0' && line[4] <= '3') {
                orient_save((uint8_t)(line[4] - '0'));
                ESP_LOGI(TAG, "console: orientation %c saved for the next start", line[4]);
            }
#endif
            n = 0;
        } else if (n < (int)sizeof(line) - 1) line[n++] = (char)c;
    }
}

static void rtc_from_sntp(time_t now)
{
    struct tm t;
    gmtime_r(&now, &t); /* the RTC is read back with mktime under no TZ yet = UTC */
    m5::tab5::m5tab5_rtc_datetime_t dt(t);
    esp_err_t e = m5::tab5::m5tab5_rtc_set_datetime(&dt);
    ESP_LOGI(TAG, "RTC set from internet time: %s", esp_err_to_name(e));
}

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "Tab5-Meshcore companion client");
    {
        static const char* const why[] = { "unknown", "power-on", "ext", "software", "PANIC", "int-WDT", "task-WDT",
                                           "WDT", "deep-sleep", "BROWNOUT", "SDIO", "USB", "JTAG", "efuse", "pwr-glitch", "cpu-lockup" };
        esp_reset_reason_t r = esp_reset_reason();
        ESP_LOGW(TAG, "reset reason: %s (%d)%s", (unsigned)r < sizeof(why) / sizeof(why[0]) ? why[r] : "?", (int)r,
                 (r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT) ?
                 "  - crash core dump saved; read it with idf.py coredump-info" : "");
    }
    app_state_init();

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    settings_init();

    m5::tab5::m5tab5_component_config_t board_cfg = {};
    ESP_ERROR_CHECK(s_board.begin(board_cfg));
    {
        esp_err_t ib = s_board.ina226_init();
        s_ina_ok = (ib == ESP_OK);
        if (!s_ina_ok) ESP_LOGW(TAG, "battery gauge: %s", esp_err_to_name(ib));
        else {
            /* AVG 16 × (bus 1.1 ms + shunt 1.1 ms) ≈ 35 ms per complete reading. */
            vTaskDelay(pdMS_TO_TICKS(80));
            ina_sample();
            if (!s_ina_have) {
                vTaskDelay(pdMS_TO_TICKS(80));
                s_ina_us = 0;
                ina_sample();
            }
        }
    }
    temps_init();
    ESP_ERROR_CHECK(s_board.wlan_power(true));
    ESP_ERROR_CHECK(s_board.usb5v_enable(true));
    {
        bool ext = settings_get_ext5v() || radio_if_is_serial(settings_get_radio_if());
        if (radio_if_is_serial(settings_get_radio_if()) && !settings_get_ext5v())
            settings_set_ext5v(true);
        esp_err_t e5 = board_ext5v_enable(ext);
        if (e5 != ESP_OK) ESP_LOGW(TAG, "ext5v_enable failed: %s", esp_err_to_name(e5));
    }
    {
        /* Re-assert after the other expander writes. 1 A covers the screen;
         * the 500 mA step can still let the pack fall while USB is plugged in. */
        esp_err_t ce = s_board.charge_enable(true);
        esp_err_t cf = s_board.set_charge_fast(true);
        if (ce != ESP_OK || cf != ESP_OK)
            ESP_LOGW(TAG, "battery charge: enable %s, 1A %s", esp_err_to_name(ce), esp_err_to_name(cf));
        else
            ESP_LOGI(TAG, "battery charge enabled, 1 A step");
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    sync_clock_from_rtc();
    m5_gps_start(); /* UART2 on G7/G6, does not block */

    ESP_ERROR_CHECK(app_lcd_lvgl_init(s_board));
    tile_net_init(); /* before the UI: Settings reads the tile source under its mutex */
    kbd_detect();
    ui_start();
    /* Keyboard setup talks I2C with no timeout in the driver; on its own task it can never hold up
     * the radio start (a stuck write here left app_main parked and Settings crashed). */
    xTaskCreate([](void*) { kbd_start(); vTaskDelete(nullptr); }, "kbd_init", 4096, nullptr, 3, nullptr);
    ble_transport_start_early(); /* serial companion straight away; Bluetooth waits for the C6 below */

    ESP_LOGI(TAG, "esp_hosted_init()");
    tile_net_png_selftest();
    ESP_LOGI(TAG, "internal heap free %u KB, PSRAM free %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    ret = esp_hosted_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_init: %s", esp_err_to_name(ret));
        app_state_set_conn(CONN_ERROR, "RADIO LINK DOWN");
        return;
    }
    ret = nimble_port_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init: %s", esp_err_to_name(ret));
        return;
    }
    if (c6_fw_ensure_ble()) return;
    wifi_mgr_set_time_cb(rtc_from_sntp);
    ble_transport_start();
    wifi_mgr_boot();
    xTaskCreatePinnedToCore(console_task, "console", 3072, nullptr, 1, nullptr, 0);
}
