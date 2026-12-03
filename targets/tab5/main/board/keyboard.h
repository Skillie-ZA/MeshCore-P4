// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Portions derived from Tab5-Meshtastic by Adam Wien (hardparking), GPL-3.0: https://github.com/hardparking/Tab5-Meshtastic
/*
 * Tab5-Meshtastic v2 — physical keyboard input (M5Stack Tab5 Keyboard, A164).
 *
 * The 70-key STM32 keyboard (A164) hangs off Ext.Port1 (addr 0x6D, SDA=0 /
 * SCL=1, INT=50) — independent of the board's system I2C. We run it in STRING
 * mode (the module hands us decoded characters + a modifier, so we don't carry
 * a keymap) and poll it on a small task. Each decoded chunk is forwarded to the
 * UI layer via ui_kbd_feed(), which routes it to whichever surface is focused
 * (chat composer or PIN entry).
 *
 * Init is best-effort: if the keyboard isn't attached, kbd_start() logs and
 * returns — on-screen (touch) input still works.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Probe Ext.Port1. Safe before the UI exists. True when the A164 answers. */
bool kbd_detect(void);

/* True after a successful kbd_detect(). */
bool kbd_present(void);

/* Start the input task. Call once after the UI shell exists. Detects first
 * if kbd_detect() was not called. Non-fatal if no keyboard is present. */
void kbd_start(void);

/* Kept for call sites; a no-op. The A164 has no per-key backlight —
 * indicator LED brightness is set once in kbd_start(). */
void kbd_backlight(bool on);

#ifdef __cplusplus
}
#endif
