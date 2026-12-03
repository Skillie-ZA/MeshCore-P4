// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
#include "esp_system.h"
/*
 * JC1060-Meshcore (port of Tab5-Meshcore to the Guition JC1060P470) — companion client for a Meshcore radio.
 *
 * Boot order matches the Meshtastic client: board and C6 power, display,
 * then esp-hosted, then NimBLE. The companion link is BLE Nordic UART.
 */

#include "esp_log.h"
#include "esp_sleep.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_hosted.h"
#include "nimble/nimble_port.h"

#include "lcd_tools.h"
#include "ui_shell.h"
#include "keyboard.h"
#include "app_state.h"
#include "settings.h"
#include "ble_transport.h"
#include "c6_fw.h"
#include "wifi_mgr.h"
#include "tile_net.h"
#include "temps.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "esp_heap_caps.h"

static const char* TAG = "jc1060-meshcore";

/* The JC1060P470 has no RTC chip and no Tab5 PMIC/IO expander; the C6 is
 * powered from the main rail and held in reset by esp-hosted (GPIO54). */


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

/* Settings / power menu "Shut down": this board has no PMIC. Backlight off,
 * then deep sleep with no wake source (the touch INT is not wired and BOOT is
 * not an LP GPIO); RST or re-plugging power starts it again. */
extern "C" void board_power_off(void)
{
    ESP_LOGI(TAG, "shutdown requested from the UI: backlight off, deep sleep");
    board_backlight_set(0);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_deep_sleep_start();
}

extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "JC1060-Meshcore companion client");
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
    temps_init();

    ESP_ERROR_CHECK(app_lcd_lvgl_init());
    kbd_detect();
    ui_start();
    kbd_start();

    ESP_LOGI(TAG, "esp_hosted_init()");
    tile_net_init();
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
    ble_transport_start();
    wifi_mgr_boot();
    xTaskCreatePinnedToCore(console_task, "console", 3072, nullptr, 1, nullptr, 0);
}
