// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
#include "settings.h"

#include <string.h>

#include "nvs.h"

static const char* TAG_NS = "meshcore";

void settings_init(void) {}

bool settings_get_active(saved_device_t* out)
{
    if (!out) return false;
    nvs_handle_t h;
    if (nvs_open(TAG_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = sizeof(*out);
    esp_err_t err = nvs_get_blob(h, "active", out, &n);
    nvs_close(h);
    return err == ESP_OK && n == sizeof(*out) && out->name[0];
}

void settings_set_active(const saved_device_t* dev)
{
    if (!dev) return;
    nvs_handle_t h;
    if (nvs_open(TAG_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "active", dev, sizeof(*dev));
    nvs_commit(h);
    nvs_close(h);
}

static bool addr_is_zero(const uint8_t addr[6])
{
    if (!addr) return true;
    for (int i = 0; i < 6; ++i) if (addr[i]) return false;
    return true;
}

void settings_forget(const uint8_t addr[6])
{
    saved_device_t cur;
    bool have = settings_get_active(&cur);
    /* A null or all-zero address drops the saved radio. A real address only
     * drops it when it is the one we stored. */
    if (have && !addr_is_zero(addr) && memcmp(cur.addr, addr, 6) != 0) return;
    nvs_handle_t h;
    if (nvs_open(TAG_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_key(h, "active");
    nvs_commit(h);
    nvs_close(h);
}

int settings_get_radio_if(void)
{
    nvs_handle_t h;
    /* Native build: "Local detect" is the default (falls back to Bluetooth when no SX1262 answers). */
    uint8_t v = RADIO_IF_LOCAL;
    if (nvs_open(TAG_NS, NVS_READONLY, &h) != ESP_OK) return RADIO_IF_LOCAL;
    if (nvs_get_u8(h, "radio_if_n", &v) != ESP_OK) v = RADIO_IF_LOCAL;
    nvs_close(h);
    return radio_if_is_wired(v) ? (int)v : RADIO_IF_BLE;
}

void settings_set_radio_if(int iface)
{
    if (!radio_if_is_wired(iface)) iface = RADIO_IF_BLE;
    nvs_handle_t h;
    if (nvs_open(TAG_NS, NVS_READWRITE, &h) != ESP_OK) return;
    /* own key: the companion build's "radio_if" stays untouched if you flash back */
    nvs_set_u8(h, "radio_if_n", (uint8_t)iface);
    nvs_commit(h);
    nvs_close(h);
}

bool settings_get_ext5v(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(TAG_NS, NVS_READONLY, &h) != ESP_OK) return false;
    nvs_get_u8(h, "ext5v", &v);
    nvs_close(h);
    return v != 0;
}

void settings_set_ext5v(bool on)
{
    nvs_handle_t h;
    if (nvs_open(TAG_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "ext5v", on ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}
