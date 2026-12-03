// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "soc/adc_channel.h"
#include "soc/clk_tree_defs.h"

static const char* TAG = "jc-batt";

/* JC1060P470C_I_W_Y power page: BAT+ -- 68k (R52) -- GPIO53 -- 100k (R57) -- GND.
 * IDF 5.4 has no P4 ADC calibration, so the pin is raw/4095 of 3.3 V at 12 dB.
 * The cell is that pin voltage times (68+100)/100. */
static constexpr adc_channel_t BATT_CH = ADC_CHANNEL_4;
static_assert(ADC2_GPIO53_CHANNEL == 4, "GPIO53 is ADC2 channel 4");

extern "C" int board_batt_mv(void)
{
    static adc_oneshot_unit_handle_t unit;
    static bool ready = false;
    static int cached = 0;
    static int64_t last = 0;
    int64_t now = esp_timer_get_time();
    if (last && now - last < 2000000) return cached;

    if (!ready) {
        adc_oneshot_unit_init_cfg_t ucfg = {};
        ucfg.unit_id = ADC_UNIT_2;
        ucfg.clk_src = ADC_RTC_CLK_SRC_DEFAULT;
        ucfg.ulp_mode = ADC_ULP_MODE_DISABLE;
        esp_err_t e = adc_oneshot_new_unit(&ucfg, &unit);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "adc unit: %s", esp_err_to_name(e));
            last = now;
            return 0;
        }
        adc_oneshot_chan_cfg_t ccfg = {};
        ccfg.atten = ADC_ATTEN_DB_12;
        ccfg.bitwidth = ADC_BITWIDTH_DEFAULT;
        e = adc_oneshot_config_channel(unit, BATT_CH, &ccfg);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "adc channel: %s", esp_err_to_name(e));
            last = now;
            return 0;
        }
        ready = true;
    }

    int sum = 0;
    int n = 0;
    for (int i = 0; i < 8; ++i) {
        int raw = 0;
        if (adc_oneshot_read(unit, BATT_CH, &raw) != ESP_OK) continue;
        sum += raw;
        ++n;
    }
    last = now;
    if (!n) return cached;
    int mv = (int)((int64_t)(sum / n) * 3300 * 168 / 4095 / 100);
    /* No cell pulls the divider to ground. A reading outside a Li-ion cell is hidden. */
    cached = (mv >= 2800 && mv <= 4450) ? mv : 0;
    static bool logged;
    if (!logged) {
        logged = true;
        if (cached) ESP_LOGI(TAG, "battery: %d mV", cached);
        else ESP_LOGI(TAG, "battery: none detected (%d mV)", mv);
    }
    return cached;
}

/* 0–100 from a 1S cell (3.3–4.2 V). -1 when no cell is present. */
extern "C" int board_batt_pct(void)
{
    int mv = board_batt_mv();
    if (mv <= 0) return -1;
    int p = (mv - 3300) * 100 / (4200 - 3300);
    return p < 0 ? 0 : p > 100 ? 100 : p;
}
