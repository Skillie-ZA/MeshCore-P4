// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once

#include <stdint.h>

/* Official Bosch BMI270 configuration firmware, 8192 bytes, as published in
 * the Bosch BMI270 Sensor API. Required before temperature (or accel) data
 * is valid. Tab5 only. */
extern const uint8_t bmi270_config_file[8192];
