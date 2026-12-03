// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void ui_start(void);

/* Physical keyboard. '\b' deletes, '\n' sends, other bytes insert. */
void ui_kbd_feed(const char* str, unsigned char len, unsigned char modifier);

/* Lazy discover (zzz): confirm sheet, start/stop, icon paint. */
void ui_lazy_discover_tap(void);
void ui_lazy_discover_bind(void* btn);
void ui_lazy_discover_tick(void);

#ifdef __cplusplus
}
#endif
