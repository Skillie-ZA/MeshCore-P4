// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once

/* If the on-board ESP32-C6 is still the factory Wi-Fi-only slave, push the
 * matching esp-hosted 3.0.6 Wi-Fi+BT image (BLE over SDIO) and restart the P4.
 * Returns false when Bluetooth is already available and boot should continue.
 * Returns true when this function has restarted, or when it has given up and
 * the caller must not start NimBLE. */
bool c6_fw_ensure_ble(void);
