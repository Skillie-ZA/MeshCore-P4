// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include <Arduino.h>
#include "target.h"
#include "EspIdfHal.h"
#include <sys/time.h>
#include <time.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"

static const char* TAG = "mc-native";

native_radio_cfg_t g_native_cfg;
volatile bool g_native_tx_enabled = false;
volatile uint32_t g_native_tx_blocked = 0;

/* SPI2 is unused by the Tab5 app (display is MIPI-DSI, SD is SDMMC, C6 is SDIO). */
static EspIdfHal hal(SPI2_HOST, NATIVE_PIN_SCK, NATIVE_PIN_MISO, NATIVE_PIN_MOSI, 8000000);
CustomSX1262 radio = new Module(&hal, NATIVE_PIN_NSS, NATIVE_PIN_DIO1, NATIVE_PIN_RST, NATIVE_PIN_BUSY);
Tab5NativeBoard board;
GatedSX1262Wrapper radio_driver(radio, board);
SystemRTCClock rtc_clock;
SensorManager sensors;

extern "C" uint16_t native_board_batt_mv(void) __attribute__((weak));
extern "C" float native_board_mcu_temp(void) __attribute__((weak));

uint16_t Tab5NativeBoard::getBattMilliVolts() { return native_board_batt_mv ? native_board_batt_mv() : 0; }
float Tab5NativeBoard::getMCUTemperature() { return native_board_mcu_temp ? native_board_mcu_temp() : NAN; }
void Tab5NativeBoard::reboot() { esp_restart(); }

uint32_t SystemRTCClock::getCurrentTime() { return (uint32_t)time(nullptr); }
void SystemRTCClock::setCurrentTime(uint32_t t)
{
    /* The Tab5 app owns the clock (RTC + SNTP) and pushes it to the node; only accept sane values. */
    if (t < 1735689600u) return;
    struct timeval tv = { (time_t)t, 0 };
    settimeofday(&tv, nullptr);
}

bool GatedSX1262Wrapper::startSendRaw(const uint8_t* bytes, int len)
{
    if (!g_native_tx_enabled) {
        g_native_tx_blocked = g_native_tx_blocked + 1;
        ESP_LOGW(TAG, "TX blocked (%d bytes): transmit is disabled until you enable it", len);
        return false;  /* Dispatcher drops the packet; nothing is keyed up */
    }
    return CustomSX1262Wrapper::startSendRaw(bytes, len);
}

void GatedSX1262Wrapper::setParams(float freq, float bw, uint8_t sf, uint8_t cr)
{
    CustomSX1262Wrapper::setParams(freq, bw, sf, cr);
    if (g_native_cfg.preamble) radio.setPreambleLength(g_native_cfg.preamble);
}

bool radio_init()
{
    const native_radio_cfg_t& c = g_native_cfg;
    float tcxo = c.tcxo_v;
    /* begin(freq, bw, sf, cr, syncWord, power, preambleLength, tcxoVoltage, useRegulatorLDO) */
    int st = radio.begin(c.freq_mhz, c.bw_khz, c.sf, c.cr, c.sync_word, c.tx_dbm, 16, tcxo, false);
    if (st == RADIOLIB_ERR_SPI_CMD_FAILED || st == RADIOLIB_ERR_SPI_CMD_INVALID) {
        ESP_LOGW(TAG, "SX1262 begin %d with TCXO %.1f V, retrying with XTAL (0 V)", st, tcxo);
        tcxo = 0.0f;
        st = radio.begin(c.freq_mhz, c.bw_khz, c.sf, c.cr, c.sync_word, c.tx_dbm, 16, tcxo, false);
    }
    if (st != RADIOLIB_ERR_NONE) {
        ESP_LOGE(TAG, "SX1262 init failed: %d", st);
        return false;
    }
    radio.setCRC(c.crc ? 1 : 0);
    radio.setCurrentLimit(140);
    radio.setDio2AsRfSwitch(c.dio2_rf_sw != 0);
    radio.setRxBoostedGainMode(c.rx_boost != 0);
    if (c.rxen_gpio >= 0) radio.setRfSwitchPins((uint32_t)c.rxen_gpio, RADIOLIB_NC);
    if (c.iq_inv) radio.invertIQ(true);
    ESP_LOGI(TAG, "SX1262 up: %.3f MHz BW %.1f SF%u CR4/%u sync 0x%02X TCXO %.1f V DIO2-RFsw %u RXEN G%d CRC %u IQinv %u status 0x%02X errors 0x%04X",
             c.freq_mhz, c.bw_khz, c.sf, c.cr, c.sync_word, tcxo, c.dio2_rf_sw, c.rxen_gpio, c.crc, c.iq_inv,
             radio.getStatus(), radio.getDeviceErrors());
    return true;
}

mesh::LocalIdentity radio_new_identity()
{
    RadioNoiseListener rng(radio);
    return mesh::LocalIdentity(&rng);
}

/* ------------------------- raw detect (no TX, read-only commands) ------------------------- */
static native_probe_t s_probe;

static bool wait_busy_low(uint32_t timeout_ms)
{
    int64_t t0 = esp_timer_get_time();
    while (gpio_get_level((gpio_num_t)NATIVE_PIN_BUSY)) {
        if (esp_timer_get_time() - t0 > (int64_t)timeout_ms * 1000) return false;
        esp_rom_delay_us(50);
    }
    return true;
}

static bool xfer(const uint8_t* out, uint8_t* in, size_t n)
{
    if (!wait_busy_low(20)) return false;
    uint8_t tx[24] = {0}, rx[24] = {0};
    if (n > sizeof(tx)) return false;
    memcpy(tx, out, n);
    gpio_set_level((gpio_num_t)NATIVE_PIN_NSS, 0);
    hal.spiTransfer(tx, n, rx);
    gpio_set_level((gpio_num_t)NATIVE_PIN_NSS, 1);
    if (in) memcpy(in, rx, n);
    return true;
}

static bool read_reg(uint16_t addr, uint8_t* dst, size_t n)
{
    uint8_t o[24] = { 0x1D, (uint8_t)(addr >> 8), (uint8_t)addr, 0 };
    uint8_t i[24];
    if (n + 4 > sizeof(o)) return false;
    if (!xfer(o, i, n + 4)) return false;
    memcpy(dst, i + 4, n);
    return true;
}

extern "C" bool native_radio_probe(native_probe_t* out)
{
    native_probe_t p = {};
    if (native_node_running()) {  /* the node owns the bus; never reset a running radio */
        if (out) *out = s_probe;
        return s_probe.found;
    }
    hal.spiBegin();
    if (!hal.spiReady()) {
        snprintf(p.detail, sizeof(p.detail), "SPI2 bus init failed");
        s_probe = p;
        if (out) *out = p;
        return false;
    }
    gpio_config_t o = {};
    o.pin_bit_mask = (1ULL << NATIVE_PIN_NSS) | (1ULL << NATIVE_PIN_RST);
    o.mode = GPIO_MODE_OUTPUT;
    gpio_config(&o);
    gpio_set_level((gpio_num_t)NATIVE_PIN_NSS, 1);
    gpio_config_t b = {};
    b.pin_bit_mask = 1ULL << NATIVE_PIN_BUSY;
    b.mode = GPIO_MODE_INPUT;
    b.pull_down_en = GPIO_PULLDOWN_ENABLE; /* no module => BUSY reads low and never rises */
    gpio_config(&b);
    gpio_set_pull_mode((gpio_num_t)NATIVE_PIN_MISO, GPIO_PULLUP_ONLY); /* no module => 0xFF */

    gpio_set_level((gpio_num_t)NATIVE_PIN_RST, 0);
    esp_rom_delay_us(500);
    gpio_set_level((gpio_num_t)NATIVE_PIN_RST, 1);
    int64_t t0 = esp_timer_get_time();
    bool rose = false;
    while (esp_timer_get_time() - t0 < 2000) { if (gpio_get_level((gpio_num_t)NATIVE_PIN_BUSY)) { rose = true; break; } }
    bool fell = wait_busy_low(100);
    p.busy_ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    p.busy_ok = rose && fell;

    uint8_t st_o[2] = { 0xC0, 0 }, st_i[2] = {0};
    bool ok = xfer(st_o, st_i, 2);
    p.status = st_i[1];
    uint8_t er_o[4] = { 0x17, 0, 0, 0 }, er_i[4] = {0};
    if (ok) ok = xfer(er_o, er_i, 4);
    p.errors = (uint16_t)((er_i[2] << 8) | er_i[3]);
    uint8_t sw[2] = {0};
    if (ok) ok = read_reg(0x0740, sw, 2);
    p.sync_msb = sw[0];
    p.sync_lsb = sw[1];
    uint8_t ver[16] = {0};
    if (ok) read_reg(0x0320, ver, 16);
    for (int k = 0; k < 16 && k < (int)sizeof(p.version) - 1; ++k) p.version[k] = (ver[k] >= 0x20 && ver[k] < 0x7f) ? (char)ver[k] : 0;

    const uint8_t mode = (p.status >> 4) & 0x7;   /* 2 = STBY_RC after reset */
    const bool sync_ok = p.sync_msb == 0x14 && p.sync_lsb == 0x24;  /* SX126x LoRa sync reset value */
    const bool ver_ok = strncmp(p.version, "SX126", 5) == 0;
    p.found = ok && (sync_ok || ver_ok) && p.status != 0xFF && p.status != 0x00;
    snprintf(p.detail, sizeof(p.detail), "%s: status 0x%02X mode %u, sync %02X%02X, BUSY %s %ums",
             p.found ? "SX126x found" : "no SX126x", p.status, mode, p.sync_msb, p.sync_lsb,
             p.busy_ok ? "ok" : (rose ? "stuck" : "no pulse"), (unsigned)p.busy_ms);
    ESP_LOGI(TAG, "probe %s version '%s' errors 0x%04X", p.detail, p.version, p.errors);
    gpio_set_pull_mode((gpio_num_t)NATIVE_PIN_MISO, GPIO_FLOATING);
    s_probe = p;
    if (out) *out = p;
    return p.found;
}

extern "C" const native_probe_t* native_last_probe(void) { return &s_probe; }
