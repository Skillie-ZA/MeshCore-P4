// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
/*
 * Tab5-Meshtastic v2 — physical keyboard driver glue. See keyboard.h.
 *
 * The M5Tab5Keyboard driver's poll task calls key_cb() off the UI thread, so we
 * hand events to a queue and let kbd_task() forward them to ui_kbd_feed(), which
 * takes the LVGL lock. The accessory is the A164 Tab5 Keyboard on Ext.Port1
 * (SDA=G0, SCL=G1, INT=G50, addr 0x6D). We poll INT_STA instead of taking the
 * GPIO interrupt: a GPIO ISR service here has disturbed the esp-hosted SDIO
 * link on cold boot. A 20 ms poll is imperceptible for typing.
 */

#include "keyboard.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "m5_tab5_keyboard.h"
#include "ui_shell.h"

static const char* TAG = "kbd";

static m5::M5Tab5Keyboard s_kb;
static QueueHandle_t s_queue = nullptr;
static bool s_present;

/* Driver poll-task context. Keep it short: just enqueue the decoded string. */
static void key_cb(m5_tab5_key_event_t ev, void* /*arg*/)
{
    if (ev.type != M5_TAB5_KB_MODE_STRING || ev.str_len == 0) return;
    if (s_queue) xQueueSend(s_queue, &ev, 0);
}

static void kbd_task(void* /*arg*/)
{
    m5_tab5_key_event_t ev;
    for (;;) {
        if (xQueueReceive(s_queue, &ev, portMAX_DELAY) == pdTRUE) {
            ui_kbd_feed(ev.str_data, ev.str_len, ev.str_modifier);
        }
    }
}

static m5_tab5_kb_err_t probe_keyboard(void)
{
    /* Ext.Port1 is its own master bus (I2C_NUM_1), independent of system I2C.
     * Retry: the accessory can miss the first probe on a cold boot. */
    m5_tab5_kb_err_t err = M5_TAB5_KB_FAIL;
    for (int attempt = 0; attempt < 5 && err != M5_TAB5_KB_OK; ++attempt) {
        if (attempt) vTaskDelay(pdMS_TO_TICKS(100));
        err = s_kb.begin(I2C_NUM_1, M5_TAB5_KB_DEFAULT_ADDR, M5_TAB5_KB_DEFAULT_SDA, M5_TAB5_KB_DEFAULT_SCL,
                         M5_TAB5_KB_I2C_FREQ_400K, M5_TAB5_KB_DEFAULT_INT, M5_TAB5_KB_INT_MODE_POLLING);
    }
    return err;
}

bool kbd_detect(void)
{
    if (s_present) return true;
    m5_tab5_kb_err_t err = probe_keyboard();
    s_present = err == M5_TAB5_KB_OK;
    if (!s_present)
        ESP_LOGW(TAG, "keyboard not detected (err=%d); using on-screen input only", err);
    return s_present;
}

bool kbd_present(void)
{
    return s_present;
}

void kbd_start(void)
{
    if (!s_present && !kbd_detect()) return;

    s_queue = xQueueCreate(16, sizeof(m5_tab5_key_event_t));
    if (!s_queue) {
        ESP_LOGE(TAG, "event queue alloc failed; physical keyboard disabled");
        s_present = false;
        return;
    }

    /* INT_CFG default is 0x07 (normal + HID + character). Write it so a
     * keyboard left with the character-mode status bit masked still reports. */
    s_kb.setInterruptConfig(0x07);
    s_kb.setInterruptMode(M5_TAB5_KB_INT_MODE_POLLING, 20);  /* 20 ms poll */
    s_kb.enableStringMode(key_cb, nullptr);                  /* chars + modifier, no keymap */

    uint8_t ver = 0;
    s_kb.getVersion(&ver);
    /* A164 has no per-key backlight — only caps and RGB indicator LEDs.
     * Keep Binding mode and leave brightness at 15% whenever they are on. */
    s_kb.setRGBMode(M5_TAB5_KB_RGB_MODE_BINDING);
    s_kb.setBrightness(15);
    ESP_LOGI(TAG, "physical keyboard ready (FW 0x%02X), LED brightness 15%%", ver);

    xTaskCreate(kbd_task, "kbd_ui", 4096, nullptr, 5, nullptr);
}

void kbd_backlight(bool on)
{
    (void)on;
    /* Brightness is set once in kbd_start() and left at 15%. The A164 has
     * no key backlight to toggle with the composer. */
}
