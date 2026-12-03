// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* MeshCore companion UART on Tab5 Port A (HY2.0-4P Grove):
 *   G54 (white) = TX  -> XIAO D7/RX
 *   G53 (yellow) = RX  <- XIAO D6/TX
 * Framing is the official companion serial protocol:
 *   app->radio: '<' + uint16 LE length + payload
 *   radio->app: '>' + uint16 LE length + payload
 * The payload is the same command/response frame used over BLE NUS. */

typedef void (*serial_frame_cb_t)(const uint8_t* data, int len);

/* port: SERIAL_PORT_A (UART1 TX=G54 RX=G53) or SERIAL_PORT_MBUS (UART1 TX=G37 RX=G38,
 * the M5-Bus TXD0/RXD0 pins; the console is on USB, so they are free after boot).
 * Opening on another port closes the current one first. */
enum { SERIAL_PORT_A = 0, SERIAL_PORT_MBUS = 1 };
bool serial_link_open(serial_frame_cb_t cb, int port);
int  serial_link_port(void); /* port of the open link, -1 when closed */
void serial_link_close(void);
bool serial_link_is_open(void);
/* Returns 0 on success. Adds the '<' + length header. */
int  serial_link_write_frame(const uint8_t* data, int n);

#ifdef __cplusplus
}
#endif
