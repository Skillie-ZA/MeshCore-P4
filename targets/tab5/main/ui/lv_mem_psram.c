// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
/*
 * LVGL allocator (CONFIG_LV_USE_CUSTOM_MALLOC): every LVGL allocation, small
 * ones included, comes from PSRAM.
 *
 * With the C library allocator, CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=256 put
 * every widget, label text and local style (all under 256 bytes) in internal
 * RAM. The contact list and map pins built during the BLE contact sync used up
 * the ~110 KB left after boot. FreeRTOS mutex / semaphore creation then failed
 * (newlib file lock abort(), esp_hosted hosted_destroy_semaphore assert) and the
 * board rebooted every ~17-25 s. Internal RAM is left for DMA, esp_hosted,
 * the SD card, Wi-Fi/TLS and RTOS objects. Draw buffers are not affected:
 * esp_lvgl_port allocates those itself with heap_caps.
 */
#include "lvgl.h"
#include "esp_heap_caps.h"

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM

#define LV_PSRAM_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

void lv_mem_init(void) {}
void lv_mem_deinit(void) {}

lv_mem_pool_t lv_mem_add_pool(void * mem, size_t bytes)
{
    LV_UNUSED(mem);
    LV_UNUSED(bytes);
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool) { LV_UNUSED(pool); }

void * lv_malloc_core(size_t size)
{
    void * p = heap_caps_malloc(size, LV_PSRAM_CAPS);
    return p ? p : heap_caps_malloc(size, MALLOC_CAP_8BIT); /* PSRAM full: anywhere */
}

void * lv_realloc_core(void * p, size_t new_size)
{
    void * n = heap_caps_realloc(p, new_size, LV_PSRAM_CAPS);
    return n ? n : heap_caps_realloc(p, new_size, MALLOC_CAP_8BIT);
}

void lv_free_core(void * p) { heap_caps_free(p); }

void lv_mem_monitor_core(lv_mem_monitor_t * mon_p)
{
    multi_heap_info_t i;
    heap_caps_get_info(&i, LV_PSRAM_CAPS);
    mon_p->total_size = i.total_free_bytes + i.total_allocated_bytes;
    mon_p->free_size = i.total_free_bytes;
    mon_p->free_biggest_size = i.largest_free_block;
    mon_p->free_cnt = i.free_blocks;
    mon_p->max_used = mon_p->total_size - i.minimum_free_bytes;
    mon_p->used_cnt = i.allocated_blocks;
    mon_p->used_pct = mon_p->total_size ? (uint8_t)(100 - (100ULL * i.total_free_bytes) / mon_p->total_size) : 0;
    mon_p->frag_pct = 0;
}

lv_result_t lv_mem_test_core(void) { return LV_RESULT_OK; }

#endif
