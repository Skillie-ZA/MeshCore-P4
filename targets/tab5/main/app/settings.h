// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "app_state.h"

#ifdef __cplusplus
extern "C" {
#endif

void settings_init(void);
bool settings_get_active(saved_device_t* out);
void settings_set_active(const saved_device_t* dev);
void settings_forget(const uint8_t addr[6]);

/* RADIO_IF_SERIAL: UART on Port A (G54 TX / G53 RX). RADIO_IF_SERIAL_MBUS: UART on the
 * M5-Bus (G37 TXD0 / G38 RXD0). Both are serial companions; only Tab5 offers them. */
/* RADIO_IF_LOCAL ("Local detect", native build only): probe the Wio-SX1262 on the M5-Bus SPI pins
 * at boot (and when picked). Found: the in-process MeshCore node is the radio. Not found: fall back
 * to the Bluetooth companion. ble_transport_radio_if() reports what is actually in use. */
enum { RADIO_IF_BLE = 0, RADIO_IF_SERIAL = 1, RADIO_IF_SERIAL_MBUS = 2, RADIO_IF_LOCAL = 3 };
static inline bool radio_if_is_serial(int v) { return v == RADIO_IF_SERIAL || v == RADIO_IF_SERIAL_MBUS; }
/* Framed companion link without Bluetooth: a serial UART or the local node loopback. */
static inline bool radio_if_is_wired(int v) { return radio_if_is_serial(v) || v == RADIO_IF_LOCAL; }
int  settings_get_radio_if(void);          /* RADIO_IF_* , default LOCAL in the native build */
void settings_set_radio_if(int iface);
bool settings_get_ext5v(void);             /* default off */
void settings_set_ext5v(bool on);

#ifdef __cplusplus
}
#endif
