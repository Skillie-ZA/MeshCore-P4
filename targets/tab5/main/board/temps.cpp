// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * Tab5 temperatures: ESP32-P4 die (IDF temperature_sensor) and BMI270 IMU
 * on the existing SYS I2C bus (G31/G32). Does not create a second bus.
 */

#include "temps.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/temperature_sensor.h"
#include "i2c_bus.h"
#include "bmi270_config.h"

static const char* TAG = "temps";

namespace m5 { namespace tab5 {
i2c_bus_handle_t m5tab5_get_sys_i2c_bus();
}}

#define BMI270_CHIP_ID_REG      0x00
#define BMI270_CHIP_ID          0x24
#define BMI270_INTERNAL_STATUS  0x21
#define BMI270_TEMP0_REG        0x22
#define BMI270_ACC_CONF         0x40
#define BMI270_ACC_RANGE        0x41
#define BMI270_INIT_CTRL        0x59
#define BMI270_INIT_ADDR_0      0x5B
#define BMI270_INIT_ADDR_1      0x5C
#define BMI270_INIT_DATA        0x5E
#define BMI270_PWR_CONF_REG     0x7C
#define BMI270_PWR_CTRL_REG     0x7D
#define BMI270_CMD_REG          0x7E
#define BMI270_CMD_SOFTRESET    0xB6
#define BMI270_INIT_OK          0x01
#define BMI270_INVALID_TEMP     0x8000
#define BMI270_ADDR             0x68
#define BMI270_ADDR_ALT         0x69
#define BMI270_I2C_HZ           400000

static temperature_sensor_handle_t s_die;
static bool s_die_ready;

static i2c_bus_device_handle_t s_imu;
static uint8_t s_imu_addr;
static bool s_imu_ready;

static bool s_have_die;
static bool s_have_imu;
static float s_die_c;
static float s_imu_c;
static bool s_logged_die;
static bool s_logged_imu;
static bool s_logged_imu_fail;

static void fmt(char* out, size_t n, bool ok, float c)
{
    if (!out || n == 0) return;
    if (!ok) snprintf(out, n, "--");
    else snprintf(out, n, "%.1f °C", (double)c);
}

static void die_install(void)
{
    if (s_die_ready) return;
    temperature_sensor_config_t cfg = {};
    cfg.range_min = -10;
    cfg.range_max = 80;
    cfg.clk_src = TEMPERATURE_SENSOR_CLK_SRC_DEFAULT;
    esp_err_t e = temperature_sensor_install(&cfg, &s_die);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "die sensor install: %s", esp_err_to_name(e));
        return;
    }
    e = temperature_sensor_enable(s_die);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "die sensor enable: %s", esp_err_to_name(e));
        return;
    }
    s_die_ready = true;
}

static bool imu_wr(i2c_bus_device_handle_t dev, uint8_t reg, uint8_t val)
{
    return i2c_bus_write_bytes(dev, reg, 1, &val) == ESP_OK;
}

static bool imu_rd(i2c_bus_device_handle_t dev, uint8_t reg, uint8_t* val)
{
    return i2c_bus_read_bytes(dev, reg, 1, val) == ESP_OK;
}

static bool imu_read_id(i2c_bus_device_handle_t dev, uint8_t* id)
{
    uint8_t dummy = 0;
    (void)i2c_bus_read_bytes(dev, BMI270_CHIP_ID_REG, 1, &dummy);
    return imu_rd(dev, BMI270_CHIP_ID_REG, id);
}

/* Load the official 8 KB Bosch config so temperature (and accel) become valid. */
static bool imu_upload_config(i2c_bus_device_handle_t dev)
{
    if (!imu_wr(dev, BMI270_INIT_CTRL, 0x00)) return false;

    const size_t chunk = 32;
    for (size_t off = 0; off < sizeof(bmi270_config_file); ) {
        size_t n = sizeof(bmi270_config_file) - off;
        if (n > chunk) n = chunk;
        uint16_t word = (uint16_t)(off / 2);
        if (!imu_wr(dev, BMI270_INIT_ADDR_0, (uint8_t)(word & 0x0F))) return false;
        if (!imu_wr(dev, BMI270_INIT_ADDR_1, (uint8_t)(word >> 4))) return false;
        if (i2c_bus_write_bytes(dev, BMI270_INIT_DATA, n, bmi270_config_file + off) != ESP_OK) return false;
        off += n;
    }

    if (!imu_wr(dev, BMI270_INIT_CTRL, 0x01)) return false;
    vTaskDelay(pdMS_TO_TICKS(50));
    for (int i = 0; i < 10; ++i) {
        uint8_t st = 0;
        if (imu_rd(dev, BMI270_INTERNAL_STATUS, &st) && (st & 0x0F) == BMI270_INIT_OK) return true;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    uint8_t st = 0;
    (void)imu_rd(dev, BMI270_INTERNAL_STATUS, &st);
    ESP_LOGW(TAG, "BMI270 config upload failed, status=0x%02x", st);
    return false;
}

static bool imu_full_init(i2c_bus_device_handle_t dev)
{
    if (!imu_wr(dev, BMI270_CMD_REG, BMI270_CMD_SOFTRESET)) return false;
    vTaskDelay(pdMS_TO_TICKS(50));
    uint8_t id = 0;
    if (!imu_read_id(dev, &id) || id != BMI270_CHIP_ID) {
        ESP_LOGW(TAG, "BMI270 not answering after soft reset (id=0x%02x)", id);
        return false;
    }
    if (!imu_wr(dev, BMI270_PWR_CONF_REG, 0x00)) return false;
    vTaskDelay(pdMS_TO_TICKS(2));
    if (!imu_upload_config(dev)) return false;
    /* 50 Hz, normal bandwidth, high-performance filter; +/-2 g. */
    if (!imu_wr(dev, BMI270_ACC_CONF, 0x07 | 0x20 | 0x80)) return false;
    if (!imu_wr(dev, BMI270_ACC_RANGE, 0x00)) return false;
    if (!imu_wr(dev, BMI270_PWR_CTRL_REG, 0x04)) return false; /* acc_en */
    vTaskDelay(pdMS_TO_TICKS(50));
    return true;
}

static bool imu_probe_addr(i2c_bus_handle_t bus, uint8_t addr)
{
    i2c_bus_device_handle_t dev = i2c_bus_device_create(bus, addr, BMI270_I2C_HZ);
    if (!dev) return false;
    uint8_t id = 0;
    if (!imu_read_id(dev, &id) || id != BMI270_CHIP_ID) {
        ESP_LOGD(TAG, "no BMI270 at 0x%02x (id=0x%02x)", addr, id);
        i2c_bus_device_delete(&dev);
        return false;
    }
    ESP_LOGI(TAG, "BMI270 chip id 0x24 at 0x%02x", addr);
    if (!imu_full_init(dev)) {
        ESP_LOGW(TAG, "BMI270 0x%02x: init failed", addr);
        i2c_bus_device_delete(&dev);
        return false;
    }
    s_imu = dev;
    s_imu_addr = addr;
    s_imu_ready = true;
    return true;
}

static void imu_install(void)
{
    if (s_imu_ready) return;
    i2c_bus_handle_t bus = m5::tab5::m5tab5_get_sys_i2c_bus();
    if (!bus) {
        ESP_LOGW(TAG, "SYS I2C bus not available; IMU temperature disabled");
        return;
    }
    if (imu_probe_addr(bus, BMI270_ADDR)) return;
    if (imu_probe_addr(bus, BMI270_ADDR_ALT)) return;
    ESP_LOGW(TAG, "BMI270 not found on SYS I2C (tried 0x68 and 0x69)");
}

static void die_poll(void)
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

static bool imu_read_raw(int16_t* raw)
{
    if (!s_imu_ready || !s_imu) return false;
    uint8_t buf[2] = {0, 0};
    if (i2c_bus_read_bytes(s_imu, BMI270_TEMP0_REG, 2, buf) != ESP_OK) return false;
    *raw = (int16_t)((uint16_t)buf[1] << 8 | buf[0]);
    return true;
}

static void imu_poll(void)
{
    if (!s_imu_ready) {
        s_have_imu = false;
        return;
    }
    int16_t raw = 0;
    if (!imu_read_raw(&raw) || (uint16_t)raw == BMI270_INVALID_TEMP) {
        s_have_imu = false;
        if (!s_logged_imu_fail) {
            ESP_LOGW(TAG, "BMI270 temperature invalid or unreadable (raw 0x%04x)", (unsigned)(uint16_t)raw);
            s_logged_imu_fail = true;
        }
        return;
    }
    s_imu_c = 23.0f + ((float)raw / 512.0f);
    s_have_imu = true;
    if (!s_logged_imu) {
        ESP_LOGI(TAG, "BMI270 IMU %.1f C (raw %d)", (double)s_imu_c, (int)raw);
        s_logged_imu = true;
    }
}

void temps_init(void)
{
    die_install();
    imu_install();
    temps_poll();
}

void temps_poll(void)
{
    die_poll();
    imu_poll();
}

bool temps_die_c(float* out)
{
    if (!s_have_die || !out) return false;
    *out = s_die_c;
    return true;
}

bool temps_imu_c(float* out)
{
    if (!s_have_imu || !out) return false;
    *out = s_imu_c;
    return true;
}

void temps_fmt_die(char* out, size_t n) { fmt(out, n, s_have_die, s_die_c); }
void temps_fmt_imu(char* out, size_t n) { fmt(out, n, s_have_imu, s_imu_c); }
