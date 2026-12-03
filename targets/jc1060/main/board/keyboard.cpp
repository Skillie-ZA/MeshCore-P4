// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
/*
 * JC1060-Meshcore: the Guition JC1060P470 has no Tab5 keyboard accessory
 * (A164 on Ext.Port1). These stubs keep the UI on its touch keyboard.
 */
#include "keyboard.h"
bool kbd_detect(void) { return false; }
bool kbd_present(void) { return false; }
void kbd_start(void) {}
void kbd_backlight(bool) {}
