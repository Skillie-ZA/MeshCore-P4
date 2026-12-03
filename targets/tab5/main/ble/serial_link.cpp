// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "serial_link.h"

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "m5tab5_pinmap.h"

/* Port A / Grove: officially I2C (SDA=G53, SCL=G54) in the BSP pinmap, but
 * Tab5-Meshcore never creates that bus (only SYS I2C on G31/G32). Reset the
 * pins before attaching UART1 so a later Grove I2C init cannot keep them. */
static const uart_port_t k_uart = UART_NUM_1;
/* Port A: GPIO 54 (white) Tab5 TX, GPIO 53 (yellow) Tab5 RX.
 * M5-Bus: GPIO 37 (pin 14, TXD0) Tab5 TX, GPIO 38 (pin 13, RXD0) Tab5 RX. The console is
 * USB Serial/JTAG, so UART0's pins are free; UART1 is routed onto them through the GPIO matrix. */
static const gpio_num_t  k_pins[2][2] = {
    { m5::tab5::M5TAB5_PIN_GROVE_I2C_SCL, m5::tab5::M5TAB5_PIN_GROVE_I2C_SDA },
    { GPIO_NUM_37, GPIO_NUM_38 },
};
static const char* const k_port_name[2] = { "Port A TX=G54 RX=G53", "M5-Bus TX=G37 RX=G38" };
static int               s_port = -1;
static gpio_num_t        k_tx = GPIO_NUM_NC, k_rx = GPIO_NUM_NC;
static const int         k_baud = 115200;
static const int         k_max  = 256;

static const char* TAG = "mc-serial";
static volatile bool s_open;
static volatile bool s_installed;
static volatile bool s_reading; /* rx task is inside uart_read_bytes: do not delete the driver under it */
static TaskHandle_t s_rx;
static serial_frame_cb_t s_cb;

static void rx_task(void*)
{
    /* 0 = wait '>', 1 = length LSB, 2 = length MSB, 3 = payload */
    int st = 0;
    uint16_t need = 0, got = 0;
    uint8_t buf[k_max];
    uint8_t b;
    for (;;) {
        if (!s_open || !s_installed) { st = 0; vTaskDelay(pdMS_TO_TICKS(50)); continue; }
        s_reading = true;
        int n = s_open ? uart_read_bytes(k_uart, &b, 1, pdMS_TO_TICKS(200)) : 0;
        s_reading = false;
        if (!s_open || n != 1) continue;
        if (st == 0) {
            if (b == '>') st = 1;
            continue;
        }
        if (st == 1) {
            need = b;
            st = 2;
            continue;
        }
        if (st == 2) {
            need |= (uint16_t)b << 8;
            if (need == 0 || need > (uint16_t)k_max) {
                ESP_LOGW(TAG, "bad frame length %u", need);
                st = 0;
                continue;
            }
            got = 0;
            st = 3;
            continue;
        }
        buf[got++] = b;
        if (got >= need) {
            if (s_cb) s_cb(buf, (int)need);
            st = 0;
        }
    }
}

bool serial_link_open(serial_frame_cb_t cb, int port)
{
    if (port != SERIAL_PORT_MBUS) port = SERIAL_PORT_A;
    if (s_open && s_port == port) { s_cb = cb; return true; }
    if (s_open) serial_link_close();
    s_cb = cb;
    k_tx = k_pins[port][0];
    k_rx = k_pins[port][1];

    /* Release any earlier pin function (Grove I2C / UART0) before UART1 takes them. */
    gpio_reset_pin(k_tx);
    gpio_reset_pin(k_rx);
    ESP_LOGI(TAG, "%s released for UART", k_port_name[port]);

    uart_config_t cfg = {};
    cfg.baud_rate = k_baud;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity    = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;

    if (s_installed) {
        uart_driver_delete(k_uart);
        s_installed = false;
    }
    esp_err_t e = uart_driver_install(k_uart, 2048, 0, 0, nullptr, 0);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "uart_driver_install: %s", esp_err_to_name(e));
        return false;
    }
    s_installed = true;
    e = uart_param_config(k_uart, &cfg);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "uart_param_config: %s", esp_err_to_name(e));
        uart_driver_delete(k_uart);
        s_installed = false;
        return false;
    }
    e = uart_set_pin(k_uart, k_tx, k_rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "uart_set_pin %s: %s", k_port_name[port], esp_err_to_name(e));
        uart_driver_delete(k_uart);
        s_installed = false;
        return false;
    }
    s_port = port;
    s_open = true;
    if (!s_rx)
        xTaskCreate(rx_task, "mc_uart", 3072, nullptr, 8, &s_rx);
    ESP_LOGI(TAG, "UART1 open %s 115200 8N1", k_port_name[port]);
    return true;
}

void serial_link_close(void)
{
    s_open = false;
    for (int i = 0; i < 30 && s_reading; ++i) vTaskDelay(pdMS_TO_TICKS(10)); /* reader leaves within 200 ms */
    s_cb = nullptr;
    if (s_installed) {
        uart_driver_delete(k_uart);
        s_installed = false;
        gpio_reset_pin(k_tx);
        gpio_reset_pin(k_rx);
        ESP_LOGI(TAG, "UART1 closed, %s released", s_port >= 0 ? k_port_name[s_port] : "pins");
    }
    s_port = -1;
}

int serial_link_port(void) { return s_open ? s_port : -1; }

bool serial_link_is_open(void) { return s_open; }

int serial_link_write_frame(const uint8_t* data, int n)
{
    if (!s_open || !data || n <= 0 || n > 65535) return -1;
    uint8_t hdr[3] = { (uint8_t)'<', (uint8_t)n, (uint8_t)((unsigned)n >> 8) };
    if (uart_write_bytes(k_uart, (const char*)hdr, 3) != 3) return -1;
    if (uart_write_bytes(k_uart, (const char*)data, n) != n) return -1;
    uart_wait_tx_done(k_uart, pdMS_TO_TICKS(100));
    return 0;
}
