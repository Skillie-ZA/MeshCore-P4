// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * The Tab5's ESP32-C6 is an esp-hosted coprocessor. A Wi-Fi-only image
 * answers SDIO (capabilities 0x01) and drops HCI, so NimBLE never syncs.
 *
 * This file can push the embedded Wi-Fi+BT image once. Firmware 2.6+
 * validates on OTA end and only switches the boot slot on activate.
 * A 3.x image does not start Bluetooth by itself. When the capability
 * bits already include HCI-over-SDIO, send FeatureControl (init, then
 * enable) and leave the running coprocessor image alone.
 */

#include "c6_fw.h"

#include <cstdio>
#include <string.h>

#include "esp_hosted_api.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "app_state.h"

extern "C" {
extern uint8_t g_hosted_slave_cap;
uint8_t is_transport_tx_ready(void);
int rpc_ota_begin(void);
int rpc_ota_write(uint8_t* ota_data, uint32_t ota_data_len);
int rpc_ota_end(void);
int rpc_ota_activate(void);
int rpc_bt_feature(uint8_t command);
}

extern const uint8_t c6_fw_start[] asm("_binary_c6_network_adapter_bin_start");
extern const uint8_t c6_fw_end[]   asm("_binary_c6_network_adapter_bin_end");

static const char* TAG = "c6fw";

/* ESP_BT_SDIO_SUPPORT in esp_hosted_transport_init.h */
static const uint8_t CAP_BT_SDIO = (1u << 2);

static const char* NVS_NS  = "c6fw";
static const char* NVS_KEY = "tried";
/* Bump when the flasher or the embedded image changes, so a failed earlier
 * attempt does not permanently block a newer image. */
static const uint8_t OTA_GEN = 3;

static const size_t CHUNK = 1400;

static uint8_t tried_gen(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return 0;
    nvs_get_u8(h, NVS_KEY, &v);
    nvs_close(h);
    return v;
}

static void mark_tried(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, NVS_KEY, OTA_GEN);
    nvs_commit(h);
    nvs_close(h);
}

static void show(const char* stage)
{
    app_state_set_conn(CONN_BOOT, stage);
    ESP_LOGI(TAG, "%s", stage);
}

static int push_image(void)
{
    const uint8_t* img = c6_fw_start;
    size_t len = (size_t)(c6_fw_end - c6_fw_start);
    if (len < 16 || img[0] != 0xE9) {
        ESP_LOGE(TAG, "embedded C6 image is not an ESP app (%u bytes)", (unsigned)len);
        return -1;
    }
    ESP_LOGI(TAG, "pushing C6 image, %u bytes", (unsigned)len);

    int rc = rpc_ota_begin();
    if (rc != 0) {
        ESP_LOGE(TAG, "OTA begin failed rc=%d (factory image has no OTA slot)", rc);
        return rc;
    }

    uint8_t chunk[CHUNK];
    size_t off = 0;
    int last_pct = -1;
    while (off < len) {
        size_t n = len - off;
        if (n > CHUNK) n = CHUNK;
        memcpy(chunk, img + off, n);
        rc = rpc_ota_write(chunk, (uint32_t)n);
        if (rc != 0) {
            ESP_LOGE(TAG, "OTA write failed at %u/%u rc=%d", (unsigned)off, (unsigned)len, rc);
            return rc;
        }
        off += n;
        int pct = (int)((off * 100) / len);
        if (pct / 10 != last_pct / 10) {
            char buf[24];
            snprintf(buf, sizeof(buf), "RADIO FW %d%%", pct);
            show(buf);
            last_pct = pct;
        }
    }

    rc = rpc_ota_end();
    if (rc != 0) {
        ESP_LOGE(TAG, "OTA end failed rc=%d", rc);
        return rc;
    }

    /* 3.0.6 does not switch the boot slot in OTA end. Activate does, then
     * the coprocessor reboots itself about 2 s later. A lost reply still
     * means the slot may have switched, so the caller restarts either way. */
    rc = rpc_ota_activate();
    if (rc != 0) {
        ESP_LOGW(TAG, "OTA activate rc=%d; restarting in case the slot switched", rc);
    }
    return 0;
}

bool c6_fw_ensure_ble(void)
{
    esp_hosted_coprocessor_fwver_t ver = {};
    bool have_ver = false;
    if (esp_hosted_get_coprocessor_fwversion(&ver) == ESP_OK) {
        have_ver = true;
        ESP_LOGI(TAG, "C6 fw %u.%u.%u", (unsigned)ver.major1, (unsigned)ver.minor1, (unsigned)ver.patch1);
    }
    ESP_LOGI(TAG, "C6 capabilities 0x%02x", g_hosted_slave_cap);
    if (g_hosted_slave_cap & CAP_BT_SDIO) {
        /* Bit 2 is set before the controller is running. 3.x waits for
         * FeatureControl. A failed start still continues into NimBLE. */
        ESP_LOGI(TAG, "C6 has BLE over SDIO; starting the controller");
        if (!is_transport_tx_ready()) {
            ESP_LOGE(TAG, "SDIO link not up; starting NimBLE anyway");
            return false;
        }
        if (!have_ver) {
            /* JC1060P470: the factory C6 image predates the version RPC and
             * FeatureControl; BLE is already running. Each unanswered RPC
             * costs 15 s, so skip straight to NimBLE. */
            ESP_LOGI(TAG, "C6 has no version RPC; BLE already up, skipping FeatureControl");
            return false;
        }
        show("STARTING BLE");
        int rc = rpc_bt_feature(1);
        ESP_LOGI(TAG, "BT init rc=%d", rc);
        rc = rpc_bt_feature(3);
        ESP_LOGI(TAG, "BT enable rc=%d", rc);
        return false;
    }

    if (!is_transport_tx_ready() || g_hosted_slave_cap == 0) {
        /* Sending an RPC before the SDIO link is up double-frees inside
         * esp-hosted and resets the tablet. Leave NimBLE to start; the
         * scan still cannot see radios until the C6 image has BLE. */
        ESP_LOGE(TAG, "SDIO link not up (cap=0x%02x); not sending C6 update", g_hosted_slave_cap);
        return false;
    }

#ifndef JC1060_ALLOW_C6_OTA
    /* JC1060P470 port: the embedded image was built and verified for the
     * Tab5's C6 only. Do not push it to this board's C6 until that is
     * verified; report instead. Build with -DJC1060_ALLOW_C6_OTA to re-enable. */
    (void)tried_gen; (void)mark_tried; (void)push_image;
    ESP_LOGE(TAG, "C6 has no BLE over SDIO (cap=0x%02x); C6 OTA disabled on JC1060", g_hosted_slave_cap);
    app_state_set_conn(CONN_ERROR, "NO BLE ON RADIO");
    return true;
#endif
    if (tried_gen() == OTA_GEN) {
        ESP_LOGE(TAG, "C6 still has no BLE after an update attempt (cap=0x%02x)", g_hosted_slave_cap);
        app_state_set_conn(CONN_ERROR, "NO BLE ON RADIO");
        return true;
    }

    show("UPDATING RADIO");
    int rc = push_image();
    mark_tried();
    if (rc != 0) {
        app_state_set_conn(CONN_ERROR, "RADIO UPDATE FAIL");
        return true;
    }

    /* Activate starts a 2 s reboot on the coprocessor. Wait until that image
     * is running, then restart the P4 so NimBLE syncs against it. */
    show("RADIO REBOOT");
    vTaskDelay(pdMS_TO_TICKS(15000));
    esp_restart();
    return true;
}
