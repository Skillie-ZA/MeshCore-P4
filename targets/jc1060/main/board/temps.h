// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ESP32-P4 die temperature (both boards) and Tab5 BMI270 IMU temperature.
 * Install once with temps_init(); temps_poll() refreshes the cache.
 * Failed or missing readings leave the getters false and the formatters "--". */

void temps_init(void);
void temps_poll(void);
bool temps_die_c(float* out);
bool temps_imu_c(float* out); /* always false on boards without a BMI270 */
void temps_fmt_die(char* out, size_t n);
void temps_fmt_imu(char* out, size_t n);

#ifdef __cplusplus
}
#endif
