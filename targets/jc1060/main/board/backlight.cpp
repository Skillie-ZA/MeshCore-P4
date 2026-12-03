// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "backlight.h"

#include "driver/ledc.h"
#include "esp_timer.h"

/* GPIO23 is also reported as the JD9165 reset on this board, but it is driven
 * as a dimmable PWM backlight (ESPHome's JC1060P470 config does the same) and
 * the UI already blanks it with duty 0. Full on is duty 1024 (2^10, truly
 * 100%, no low glitch), as in lcd_tools.cpp. */
static constexpr ledc_channel_t BL_CH = LEDC_CHANNEL_0; /* as in lcd_tools.cpp backlight_init() */
static constexpr uint32_t BL_MAX = 1U << 10;            /* 10-bit timer */
static constexpr uint32_t STEP_MS = 15;

static uint16_t s_cur = 1000;          /* lcd_tools starts the backlight fully on */
static int32_t s_from, s_to;
static uint32_t s_steps, s_step;
static esp_timer_handle_t s_tm;

static void apply(uint16_t pm)
{
    s_cur = pm;
    /* Perceived brightness is roughly quadratic in duty: square it so a fade looks even. */
    uint32_t duty = (uint32_t)((uint64_t)BL_MAX * pm * pm / 1000000u);
    if (pm && !duty) duty = 1;
    if (ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_CH, duty) == ESP_OK) ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_CH);
}

static void step_cb(void*)
{
    if (++s_step >= s_steps) {
        esp_timer_stop(s_tm);
        apply((uint16_t)s_to);
        return;
    }
    apply((uint16_t)(s_from + (s_to - s_from) * (int32_t)s_step / (int32_t)s_steps));
}

void backlight_set_permille(uint16_t pm)
{
    if (pm > 1000) pm = 1000;
    if (s_tm) esp_timer_stop(s_tm);
    apply(pm);
}

void backlight_fade_to(uint16_t pm, uint32_t ms)
{
    if (pm > 1000) pm = 1000;
    if (!s_tm) {
        esp_timer_create_args_t a = {};
        a.callback = step_cb;
        a.name = "bl_fade";
        if (esp_timer_create(&a, &s_tm) != ESP_OK) { apply(pm); return; }
    }
    esp_timer_stop(s_tm);
    if (ms < STEP_MS * 2 || pm == s_cur) { apply(pm); return; }
    s_from = s_cur;
    s_to = pm;
    s_steps = ms / STEP_MS;
    s_step = 0;
    esp_timer_start_periodic(s_tm, STEP_MS * 1000);
}
