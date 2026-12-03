// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "m5_gps.h"

#include "app_state.h"
#include "ext_power.h"
#include "settings.h"

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "m5tab5_pinmap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Use UART2 on the Port C / M5-Bus pin 15/16 GPIOs. UART1 is already the
 * companion serial link (Port A G53/G54, or M5-Bus G37/G38). UART0 stays
 * off G37/G38 (console / strapping). G35 and the SX1261 pins are unused. */
static const uart_port_t k_uart = UART_NUM_2;
static const gpio_num_t  k_rx   = m5::tab5::M5TAB5_MBUS_UART1_RX; /* G7 */
static const gpio_num_t  k_tx   = m5::tab5::M5TAB5_MBUS_UART1_TX; /* G6 */

static const char* TAG = "m5-gps";

static portMUX_TYPE s_mu = portMUX_INITIALIZER_UNLOCKED;
static m5_gps_info_t s_info;
static int64_t s_fix_us;
static int64_t s_nmea_us;
static int64_t s_push_us;
static char s_talker_seen[8][3];
static int  s_n_talker;
static int  s_src = M5_GPS_SRC_AUTO;

static void source_load(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open("meshcore", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_u8(h, "gps_src", &v) == ESP_OK && v <= M5_GPS_SRC_COMPANION)
        s_src = (int)v;
    nvs_close(h);
}

int m5_gps_source(void) { return s_src; }

const char* m5_gps_source_name(int src)
{
    if (src == M5_GPS_SRC_LOCAL) return "Local";
    if (src == M5_GPS_SRC_COMPANION) return "Companion";
    return "Auto";
}

void m5_gps_set_source(int src)
{
    if (src < M5_GPS_SRC_AUTO || src > M5_GPS_SRC_COMPANION) src = M5_GPS_SRC_AUTO;
    if (src == s_src) return;
    s_src = src;
    nvs_handle_t h;
    if (nvs_open("meshcore", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "gps_src", (uint8_t)src);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "source %s", m5_gps_source_name(src));
}

int m5_gps_active_source(void)
{
    if (s_src == M5_GPS_SRC_COMPANION) return M5_GPS_SRC_COMPANION;
    if (s_src == M5_GPS_SRC_LOCAL) return M5_GPS_SRC_LOCAL;
    m5_gps_info_t st;
    if (m5_gps_get(&st) && st.fix) return M5_GPS_SRC_LOCAL;
    return M5_GPS_SRC_COMPANION;
}

static int hex_nib(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool nmea_checksum(const char* s)
{
    if (!s || s[0] != '$') return false;
    const char* star = strchr(s, '*');
    if (!star || !star[1] || !star[2]) return false;
    int hi = hex_nib(star[1]), lo = hex_nib(star[2]);
    if (hi < 0 || lo < 0) return false;
    uint8_t got = (uint8_t)((hi << 4) | lo);
    uint8_t cs = 0;
    for (const char* p = s + 1; p < star; ++p) cs ^= (uint8_t)*p;
    return cs == got;
}

/* $xxRMC or $xxGGA / $xxGSA — talker is two letters. */
static bool nmea_kind(const char* s, const char* kind)
{
    if (!s || s[0] != '$' || !kind) return false;
    if (s[1] < 'A' || s[2] < 'A') return false;
    return memcmp(s + 3, kind, 3) == 0;
}

static void note_talker(const char* s)
{
    char t[3] = { s[1], s[2], 0 };
    for (int i = 0; i < s_n_talker; ++i)
        if (memcmp(s_talker_seen[i], t, 2) == 0) return;
    if (s_n_talker >= 8) return;
    memcpy(s_talker_seen[s_n_talker], t, 3);
    s_n_talker++;
    char all[16] = "";
    int n = 0;
    for (int i = 0; i < s_n_talker && n < (int)sizeof(all) - 4; ++i) {
        if (i) all[n++] = ',';
        all[n++] = s_talker_seen[i][0];
        all[n++] = s_talker_seen[i][1];
        all[n] = 0;
    }
    portENTER_CRITICAL(&s_mu);
    snprintf(s_info.talkers, sizeof(s_info.talkers), "%s", all);
    portEXIT_CRITICAL(&s_mu);
}

/* NMEA ddmm.mmmm / dddmm.mmmm + hemisphere -> microdegrees. */
static int32_t nmea_e6(const char* f, char hemi, bool lon)
{
    if (!f || !f[0] || !hemi) return 0;
    double v = atof(f);
    if (v == 0.0 && f[0] != '0') return 0;
    int d = (int)(v / 100.0);
    if (lon) {
        if (d < 0 || d > 180) return 0;
    } else if (d < 0 || d > 90) return 0;
    double dec = (double)d + (v - (double)d * 100.0) / 60.0;
    if (hemi == 'S' || hemi == 'W') dec = -dec;
    if (dec > 180.0 || dec < -180.0) return 0;
    return (int32_t)(dec * 1e6 + (dec >= 0 ? 0.5 : -0.5));
}

/* Split in place. Returns field count. */
static int split_csv(char* s, char* f[], int max)
{
    int n = 0;
    char* p = s;
    while (n < max) {
        f[n++] = p;
        char* c = strchr(p, ',');
        if (!c) break;
        *c = 0;
        p = c + 1;
    }
    return n;
}

static void push_state(bool force)
{
    int64_t now = esp_timer_get_time();
    if (!force && s_push_us && now - s_push_us < 1000000) return;
    s_push_us = now;

    m5_gps_info_t st;
    portENTER_CRITICAL(&s_mu);
    st = s_info;
    /* A fix older than 5 s is stale. */
    if (st.fix && s_fix_us && now - s_fix_us > 5000000) st.fix = false;
    portEXIT_CRITICAL(&s_mu);

    app_state_set_local_gps(st.present && st.fix, st.lat_e6, st.lon_e6, st.alt_cm);
}

static void parse_line(char* line)
{
    /* Strip CR and anything after the checksum. */
    char* cr = strchr(line, '\r');
    if (cr) *cr = 0;
    char* lf = strchr(line, '\n');
    if (lf) *lf = 0;
    if (!nmea_checksum(line)) return;
    if (line[1] < 'A' || line[2] < 'A') return;

    bool rmc = nmea_kind(line, "RMC");
    bool gga = nmea_kind(line, "GGA");
    bool gsa = nmea_kind(line, "GSA");
    if (!rmc && !gga && !gsa) return;

    note_talker(line);
    int64_t now = esp_timer_get_time();

    char buf[128];
    snprintf(buf, sizeof(buf), "%s", line);
    char* star = strchr(buf, '*');
    if (star) *star = 0;
    char* f[20];
    int nf = split_csv(buf, f, 20);

    bool rmc_ok = false, rmc_void = false;
    int32_t la = 0, lo = 0, alt_cm = 0;
    int q = -1, sats = -1, dim = -1;
    float hdop = -1;
    if (rmc && nf >= 7) {
        /* 0:$xxRMC 1:time 2:status 3:lat 4:N/S 5:lon 6:E/W */
        if (f[2] && f[2][0] == 'A') {
            la = nmea_e6(f[3], f[4] && f[4][0] ? f[4][0] : 0, false);
            lo = nmea_e6(f[5], f[6] && f[6][0] ? f[6][0] : 0, true);
            if (la || lo) rmc_ok = true;
        } else {
            rmc_void = true;
        }
    }
    if (gga && nf >= 10) {
        /* 0:$xxGGA 1:time 2:lat 3:N 4:lon 5:E 6:qual 7:sats 8:hdop 9:alt */
        q = f[6] && f[6][0] ? atoi(f[6]) : 0;
        if (f[7] && f[7][0]) sats = atoi(f[7]);
        if (f[8] && f[8][0]) hdop = (float)atof(f[8]);
        if (f[9] && f[9][0]) {
            double a = atof(f[9]);
            alt_cm = (int32_t)(a * 100.0 + (a >= 0 ? 0.5 : -0.5));
        }
        if (q >= 1) {
            int32_t gla = nmea_e6(f[2], f[3] && f[3][0] ? f[3][0] : 0, false);
            int32_t glo = nmea_e6(f[4], f[5] && f[5][0] ? f[5][0] : 0, true);
            if (gla || glo) { la = gla; lo = glo; rmc_ok = true; }
        }
    }
    if (gsa && nf >= 3 && f[2] && f[2][0]) {
        int m = atoi(f[2]);
        if (m == 2 || m == 3) dim = m;
    }

    portENTER_CRITICAL(&s_mu);
    s_info.present = true;
    s_nmea_us = now;
    if (rmc_void) s_info.fix = false;
    if (rmc_ok) {
        s_info.lat_e6 = la;
        s_info.lon_e6 = lo;
        s_info.fix = true;
        s_fix_us = now;
    }
    if (q >= 0) s_info.quality = q;
    if (sats >= 0) s_info.sats = sats;
    if (hdop >= 0) s_info.hdop = hdop;
    if (gga && nf >= 10) s_info.alt_cm = alt_cm;
    if (dim > 0) s_info.dim = dim;
    else if (rmc_ok && s_info.dim == 0) s_info.dim = 3;
    portEXIT_CRITICAL(&s_mu);

    push_state(false);
}

static bool uart_open(int baud)
{
    uart_config_t cfg = {};
    cfg.baud_rate = baud;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity    = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;
    esp_err_t e = uart_param_config(k_uart, &cfg);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "uart_param_config %d: %s", baud, esp_err_to_name(e));
        return false;
    }
    e = uart_set_pin(k_uart, k_tx, k_rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "uart_set_pin G6/G7: %s", esp_err_to_name(e));
        return false;
    }
    uart_flush(k_uart);
    portENTER_CRITICAL(&s_mu);
    s_info.baud = baud;
    portEXIT_CRITICAL(&s_mu);
    return true;
}

/* Read and parse for wait_ms. Returns true if a valid RMC/GGA arrived. */
static bool listen(int wait_ms)
{
    char line[128];
    int filled = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    uint8_t chunk[128];
    bool got = false;
    while (esp_timer_get_time() < deadline) {
        int n = uart_read_bytes(k_uart, chunk, sizeof(chunk), pdMS_TO_TICKS(50));
        for (int i = 0; i < n; ++i) {
            char c = (char)chunk[i];
            if (c == '\n' || c == '\r') {
                if (filled > 0) {
                    line[filled] = 0;
                    bool was = false;
                    portENTER_CRITICAL(&s_mu);
                    was = s_info.present;
                    portEXIT_CRITICAL(&s_mu);
                    parse_line(line);
                    portENTER_CRITICAL(&s_mu);
                    if (s_info.present) got = true;
                    portEXIT_CRITICAL(&s_mu);
                    (void)was;
                    filled = 0;
                }
                continue;
            }
            if (filled < (int)sizeof(line) - 1) line[filled++] = c;
            else filled = 0; /* overflow: resync */
        }
    }
    return got;
}

static const char* chip_guess(int baud)
{
    /* Module docs: AT6668 at 115200; some v2.1 units ship ATGM336H at 9600. */
    if (baud == 9600) return "ATGM336H";
    return "AT6668";
}

static void gps_task(void*)
{
    vTaskDelay(pdMS_TO_TICKS(400)); /* module power-up after EXT5V */

    gpio_reset_pin(k_tx);
    gpio_reset_pin(k_rx);

    esp_err_t e = uart_driver_install(k_uart, 2048, 0, 0, nullptr, 0);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "uart_driver_install UART2: %s", esp_err_to_name(e));
        vTaskDelete(nullptr);
        return;
    }

    const int bauds[2] = { 115200, 9600 };
    int found = 0;
    for (int i = 0; i < 2; ++i) {
        if (!uart_open(bauds[i])) continue;
        ESP_LOGI(TAG, "probing G7 at %d 8N1", bauds[i]);
        if (listen(2000)) { found = bauds[i]; break; }
    }

    if (!found) {
        ESP_LOGW(TAG, "no NMEA on G7");
        /* Keep 9600 (last tried) and retry slowly in case the module starts late. */
        uart_open(9600);
    } else {
        m5_gps_info_t st;
        portENTER_CRITICAL(&s_mu);
        st = s_info;
        portEXIT_CRITICAL(&s_mu);
        ESP_LOGI(TAG, "detected %d on G7 (talkers %s), likely %s",
                 found, st.talkers[0] ? st.talkers : "?", chip_guess(found));
        if (st.fix)
            ESP_LOGI(TAG, "fix %s, %d sats, lat %.5f lon %.5f alt %.1f m",
                     st.dim == 2 ? "2D" : st.dim == 3 ? "3D" : "yes",
                     st.sats, st.lat_e6 / 1e6, st.lon_e6 / 1e6, st.alt_cm / 100.0);
        else
            ESP_LOGI(TAG, "no fix yet (%d sats) — indoors is fine", st.sats);
        push_state(true);
    }

    /* Stay on the current baud and keep parsing. If still undetected, flip
     * baud every 15 s a few more times, then sit on 115200. */
    int retries = 0;
    int64_t last_flip = esp_timer_get_time();
    for (;;) {
        bool got = listen(1000);
        if (got) {
            if (!found) {
                portENTER_CRITICAL(&s_mu);
                found = s_info.baud;
                m5_gps_info_t st = s_info;
                portEXIT_CRITICAL(&s_mu);
                ESP_LOGI(TAG, "detected %d on G7 (talkers %s), likely %s (late)",
                         found, st.talkers[0] ? st.talkers : "?", chip_guess(found));
                push_state(true);
            }
            continue;
        }
        if (found) continue;
        int64_t now = esp_timer_get_time();
        if (retries < 4 && now - last_flip > 15000000) {
            last_flip = now;
            retries++;
            int next = (s_info.baud == 115200) ? 9600 : 115200;
            uart_open(next);
            ESP_LOGI(TAG, "still no NMEA, retry G7 at %d", next);
        }
    }
}

void m5_gps_start(void)
{
    source_load();
    /* The module is powered from M5-Bus pin 28 (EXT_5V_BUS). */
    if (!settings_get_ext5v()) {
        settings_set_ext5v(true);
        board_ext5v_enable(true);
        ESP_LOGI(TAG, "enabled External 5V for M5 GPS v2.1");
    }
    xTaskCreate(gps_task, "m5_gps", 4096, nullptr, 5, nullptr);
}

bool m5_gps_get(m5_gps_info_t* out)
{
    if (!out) return false;
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mu);
    *out = s_info;
    if (out->fix && s_fix_us && now - s_fix_us > 5000000) out->fix = false;
    portEXIT_CRITICAL(&s_mu);
    return out->present;
}

void m5_gps_status_line(char* buf, size_t n)
{
    if (!buf || !n) return;
    m5_gps_info_t st;
    if (!m5_gps_get(&st) || !st.present) {
        snprintf(buf, n, "not detected");
        return;
    }
    const char* fix;
    if (!st.fix) fix = "no fix";
    else if (st.dim == 2) fix = "fix 2D";
    else if (st.dim == 3) fix = "fix 3D";
    else fix = "fix";
    snprintf(buf, n, "M5 v2.1 %d, %d sat%s, %s",
             st.baud, st.sats, st.sats == 1 ? "" : "s", fix);
}
