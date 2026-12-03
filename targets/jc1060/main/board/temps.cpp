// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * JC1060 temperatures: ESP32-P4 die only. There is no BMI270 on this board.
 */

#include "temps.h"

#include <stdio.h>

#include "esp_log.h"
#include "driver/temperature_sensor.h"

static const char* TAG = "temps";

static temperature_sensor_handle_t s_die;
static bool s_die_ready;
static bool s_have_die;
static float s_die_c;
static bool s_logged_die;

static void fmt(char* out, size_t n, bool ok, float c)
{
    if (!out || n == 0) return;
    if (!ok) snprintf(out, n, "--");
    else snprintf(out, n, "%.1f °C", (double)c);
}

void temps_init(void)
{
    if (!s_die_ready) {
        temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        esp_err_t e = temperature_sensor_install(&cfg, &s_die);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "die sensor install: %s", esp_err_to_name(e));
        } else {
            e = temperature_sensor_enable(s_die);
            if (e != ESP_OK) ESP_LOGW(TAG, "die sensor enable: %s", esp_err_to_name(e));
            else s_die_ready = true;
        }
    }
    temps_poll();
}

void temps_poll(void)
{
    if (!s_die_ready) {
        s_have_die = false;
        return;
    }
    float c = 0;
    if (temperature_sensor_get_celsius(s_die, &c) != ESP_OK) {
        s_have_die = false;
        return;
    }
    s_die_c = c;
    s_have_die = true;
    if (!s_logged_die) {
        ESP_LOGI(TAG, "P4 die %.1f C", (double)c);
        s_logged_die = true;
    }
}

bool temps_die_c(float* out)
{
    if (!s_have_die || !out) return false;
    *out = s_die_c;
    return true;
}

bool temps_imu_c(float* out)
{
    (void)out;
    return false;
}

void temps_fmt_die(char* out, size_t n) { fmt(out, n, s_have_die, s_die_c); }
void temps_fmt_imu(char* out, size_t n) { fmt(out, n, false, 0); }
