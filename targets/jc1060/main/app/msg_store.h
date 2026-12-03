// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Message history on the SD card (/sdcard/meshcore/msgs.bin).
 * Appends every new message and status change; loads the last ones at boot. */
void msg_store_start(void);
/* True once the /data FAT (msgs partition) is mounted. */
bool msg_store_ready(void);
#ifdef __cplusplus
}
#endif
