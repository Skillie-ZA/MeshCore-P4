// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* EXT5V_EN: PI4IOE5V6408-1 (I2C 0x43) E1.P2, on the SYS I2C bus (G31/G32).
 * Feeds EXT_5V_BUS, which is 5 V on both Port A (HY2.0-4P Grove, red pin)
 * and M5-Bus pin 28. */
esp_err_t board_ext5v_enable(bool on);

#ifdef __cplusplus
}
#endif
