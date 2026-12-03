// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "EspIdfHal.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "mc-hal";

// RadioLibHal(input, output, low, high, rising, falling)
EspIdfHal::EspIdfHal(spi_host_device_t host, int sck, int miso, int mosi, uint32_t hz)
    : RadioLibHal(GPIO_MODE_INPUT, GPIO_MODE_OUTPUT, 0, 1, GPIO_INTR_POSEDGE, GPIO_INTR_NEGEDGE),
      _host(host), _sck(sck), _miso(miso), _mosi(mosi), _hz(hz) {}

void EspIdfHal::init() { spiBegin(); }
void EspIdfHal::term() { spiEnd(); }

void EspIdfHal::pinMode(uint32_t pin, uint32_t mode)
{
    if (pin == RADIOLIB_NC || pin >= GPIO_NUM_MAX) return;
    gpio_config_t c = {};
    c.pin_bit_mask = 1ULL << pin;
    c.mode = (gpio_mode_t)mode;
    c.pull_up_en = GPIO_PULLUP_DISABLE;
    /* BUSY and DIO1 are push-pull outputs of the SX1262; a weak pull-down keeps them low (not busy,
     * no IRQ) if the module is unplugged, instead of floating into spurious waits/interrupts. */
    c.pull_down_en = mode == GPIO_MODE_INPUT ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE;
    c.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&c);
}
void EspIdfHal::digitalWrite(uint32_t pin, uint32_t v) { if (pin != RADIOLIB_NC && pin < GPIO_NUM_MAX) gpio_set_level((gpio_num_t)pin, v); }
uint32_t EspIdfHal::digitalRead(uint32_t pin) { return (pin != RADIOLIB_NC && pin < GPIO_NUM_MAX) ? gpio_get_level((gpio_num_t)pin) : 0; }

static void IRAM_ATTR isr_tramp(void* arg) { ((void (*)(void))arg)(); }

void EspIdfHal::attachInterrupt(uint32_t pin, void (*cb)(void), uint32_t mode)
{
    if (pin == RADIOLIB_NC || pin >= GPIO_NUM_MAX) return;
    esp_err_t e = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) ESP_LOGE(TAG, "isr service: %s", esp_err_to_name(e));
    gpio_set_intr_type((gpio_num_t)pin, (gpio_int_type_t)mode);
    gpio_isr_handler_remove((gpio_num_t)pin);
    gpio_isr_handler_add((gpio_num_t)pin, isr_tramp, (void*)cb);
    gpio_intr_enable((gpio_num_t)pin);
}
void EspIdfHal::detachInterrupt(uint32_t pin)
{
    if (pin == RADIOLIB_NC || pin >= GPIO_NUM_MAX) return;
    gpio_isr_handler_remove((gpio_num_t)pin);
    gpio_set_intr_type((gpio_num_t)pin, GPIO_INTR_DISABLE);
}
void EspIdfHal::delay(RadioLibTime_t ms)
{
    if (ms == 0) { taskYIELD(); return; }
    TickType_t t = pdMS_TO_TICKS(ms);
    vTaskDelay(t ? t : 1);
}
void EspIdfHal::delayMicroseconds(RadioLibTime_t us) { esp_rom_delay_us((uint32_t)us); }
RadioLibTime_t EspIdfHal::millis() { return (RadioLibTime_t)(esp_timer_get_time() / 1000); }
RadioLibTime_t EspIdfHal::micros() { return (RadioLibTime_t)esp_timer_get_time(); }
long EspIdfHal::pulseIn(uint32_t pin, uint32_t state, RadioLibTime_t timeout)
{
    int64_t t0 = esp_timer_get_time();
    while (digitalRead(pin) == state) if (esp_timer_get_time() - t0 > (int64_t)timeout) return 0;
    int64_t s = esp_timer_get_time();
    while (digitalRead(pin) != state) if (esp_timer_get_time() - t0 > (int64_t)timeout) return 0;
    return (long)(esp_timer_get_time() - s);
}
void EspIdfHal::yield() { taskYIELD(); }

void EspIdfHal::spiBegin()
{
    if (_dev) return;
    spi_bus_config_t bus = {};
    bus.mosi_io_num = _mosi;
    bus.miso_io_num = _miso;
    bus.sclk_io_num = _sck;
    bus.quadwp_io_num = -1;
    bus.quadhd_io_num = -1;
    bus.max_transfer_sz = 512;
    esp_err_t e = spi_bus_initialize(_host, &bus, SPI_DMA_CH_AUTO);
    if (e == ESP_OK) _bus_owned = true;
    else if (e != ESP_ERR_INVALID_STATE) { ESP_LOGE(TAG, "spi bus: %s", esp_err_to_name(e)); return; }
    spi_device_interface_config_t dev = {};
    dev.clock_speed_hz = (int)_hz;
    dev.mode = 0;
    dev.spics_io_num = -1; /* RadioLib drives NSS itself */
    dev.queue_size = 1;
    e = spi_bus_add_device(_host, &dev, &_dev);
    if (e != ESP_OK) { ESP_LOGE(TAG, "spi dev: %s", esp_err_to_name(e)); _dev = nullptr; }
}
void EspIdfHal::spiTransfer(uint8_t* out, size_t len, uint8_t* in)
{
    if (!_dev || len == 0) return;
    spi_transaction_t t = {};
    t.length = len * 8;
    t.tx_buffer = out;
    t.rx_buffer = in;
    spi_device_polling_transmit(_dev, &t);
}
void EspIdfHal::spiEnd()
{
    if (_dev) { spi_bus_remove_device(_dev); _dev = nullptr; }
    if (_bus_owned) { spi_bus_free(_host); _bus_owned = false; }
}
