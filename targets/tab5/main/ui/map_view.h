// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#pragma once
#include "lvgl.h"
#include "app_state.h"

/* Offline OSM map from the SD card (/sdcard/tiles/{z}/{x}/{y}.jpg). */
void map_init(lv_obj_t* parent, void (*open_chat)(int contact_idx));
void map_set_visible(bool on);
/* Large labels: tiles shown 2x from the next zoom out, emboldened. */
void map_set_big_labels(bool on);
bool map_big_labels(void);
void map_update(const app_snapshot_t* snap);
bool map_sd_mounted(void);
bool map_sd_tried(void);
/* Centre the map on a position (zooms in to at least z14). */
void map_focus(double lat, double lon);
/* Pin popup "More" button: contact index, or -1 for my radio. */
void map_set_more_cb(void (*more)(int contact_idx));
/* Centre of the visible map. */
void map_get_center(double* lat, double* lon);
/* Show a crosshair + "Use this spot" bar; done() gets the centre. */
void map_pick_begin(void (*done)(bool ok, double lat, double lon));
bool map_picking(void);

/* Shared tile cache, for the Find My view (LVGL thread only). map_tile()
 * returns a 256x256 RGB565 tile or nullptr (and asks the decoder for it).
 * Call map_tiles_frame(z) once before each layout pass. */
bool map_tiles_ready(void);
void map_tiles_frame(int z);
/* Stop a side view's zoom. Queued tiles for any other zoom are dropped before a decode. */
void map_tiles_release(void);
const uint8_t* map_tile(int z, int32_t x, int32_t y);
/* Also decode zoom z into the RAM cache while another zoom is on screen.
 * Pass -1 to stop. Does not change the zoom the worker treats as current.
 * Any other zoom is still dropped before a tile is read. */
void map_tiles_prefetch(int z);
/* True when the RAM cache already has an answer for this tile (pixels or a
 * known miss). Queues a decode otherwise. Does not change the current zoom. */
bool map_tile_settled(int z, int32_t x, int32_t y);
void map_tiles_listen(void (*cb)(void));
/* attribution label of a map view: its text follows the shared map source (tile_net) */
void map_attr_add(lv_obj_t* label);
void map_sd_kick(void);
void map_tiles_retry_missing(void);

/* Wi-Fi map downloads (ui_wifi.inc): Map tab download button, visible area. */
void map_set_download_cb(void (*cb)(void));
/* Visible area of the Map tab and the tile zoom it shows (large labels: zoom - 1). */
void map_get_bounds(int* tile_z, double* north, double* west, double* south, double* east);
/* Tile zoom used for a view at zoom z (large labels use z - 1). */
int map_tile_zoom(int z);

/* Message route overlay (named hops of a received message). One draw
 * callback on the tile layer: no extra LVGL objects for the lines. */
#include "route_resolve.h"
void map_set_route(const resolved_route_t* route);
void map_clear_route(void);
bool map_has_route(void);
/* Optional: the "Hop list" chip calls this (typically to reopen the route page). */
void map_set_route_list_cb(void (*cb)(void));

/* Live packet tracer overlay (Map + Flow). One draw callback, few LVGL objects.
 * The Packet tracer tab turns this on; Map and Flow stay inside that tab. */
void map_set_tracer(bool on);
bool map_has_tracer(void);
void map_set_tracer_graph(bool graph);
bool map_tracer_graph(void);
void map_tracer_tick(const app_snapshot_t* snap);

/* 0 = show every hop, 1..6 = hide nodes farther than that (Map, Flow and banner). */
int  map_tracer_hop_limit(void);
void map_tracer_cycle_hop_limit(void);

/* RAM-only, shared by Live View, the screensaver, Packet tracer Map/Flow,
 * and the message route map. Default is off (interpolated unknown hops are
 * shown, spaced evenly between the nearest placed nodes). On: hide those
 * interpolated markers. Certain neighbours around a hidden hop are joined
 * with a dashed line so the route still reads as one path. On the packet
 * tracer, on still hides ambiguous / unknown / pending nodes. */
bool map_hide_uncertain(void);
void map_toggle_hide_uncertain(void);
/* Hand-drawn no-entry + '?' icon. Attach to LV_EVENT_DRAW_POST. */
void map_hide_uncertain_draw(lv_event_t* e);

/* Idle screensaver: reuse this map. Hides contact pins, the tracer, and other
 * overlays, then draws only the last message's route (sender, hops, and you). */
void map_saver_enter(void);
void map_saver_leave(void);
/* route may be NULL. sender_ci is a contact index for a fallback pin, or -1.
 * reserve_l / reserve_t are unused: the map fills the whole view, and the
 * message card floats on top (fit and centre use the true screen centre). */
void map_saver_show(const resolved_route_t* route, int sender_ci, int reserve_l, int reserve_t, bool refit);
bool map_saver_on(void);
/* Zoom by ±1 around the screen centre. Does not leave the saver.
 * The offset applies only to the current message; a new message returns to the fit. */
void map_saver_zoom(int delta);
/* Pan so the message originator is at the true screen centre. */
void map_saver_centre_originator(void);
/* When set, pans and zooms on the map are ignored (Live View / screensaver lock). */
void map_set_touch_lock(bool on);
bool map_touch_locked(void);

/* Follow-me: keep the main map centred on our live companion GPS position.
 * Follow-the-leader: keep us and a chosen contact both in view, refitting
 * as either moves. A manual pan turns either mode off. The leader target
 * is shared with the compass. */
void map_set_follow_me(bool on);
bool map_follow_me(void);
/* Returns false if either of you is missing a position. */
bool map_set_follow_leader(bool on);
bool map_follow_leader(void);
void map_set_nav_target(const uint8_t key[32]); /* NULL or all-zero clears */
bool map_nav_target(uint8_t key_out[32]);
void map_follow_tick(const app_snapshot_t* snap);
void map_follow_draw(lv_event_t* e); /* two-dot icon, LV_EVENT_DRAW_POST */
