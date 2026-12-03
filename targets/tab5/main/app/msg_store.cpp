// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "msg_store.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "app_state.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"

static const char* TAG = "msgs";
static const char* DIR_PATH = "/data";
static const char* FILE_PATH = "/data/msgs.bin";
static const char* TMP_PATH = "/data/msgs.tmp";
#define REC_MAGIC 0x4d43534du /* 'MSCM' */
#define MAX_FILE_RECS 1200 /* ~280 KB of the 1 MB internal partition */

typedef struct {
    uint32_t magic;
    uint32_t ver;
    mc_msg_t m;
} rec_t;

static QueueHandle_t s_q;
static volatile bool s_ready;

static void hook(const mc_msg_t* m)
{
    /* Never block the BLE task; a local delete/clear (UI task) may wait a moment. */
    if (s_q) xQueueSend(s_q, m, (m->status == MC_ST_DELETED || m->status == MC_ST_CLEARED) ? pdMS_TO_TICKS(50) : 0);
}

static int load(void)
{
    FILE* f = fopen(FILE_PATH, "rb");
    if (!f) return 0;
    mc_msg_t* keep = (mc_msg_t*)heap_caps_calloc(MC_MAX_MSGS, sizeof(mc_msg_t), MALLOC_CAP_SPIRAM);
    if (!keep) { fclose(f); return 0; }
    int n = 0, recs = 0;
    rec_t r;
    static uint32_t dead[64];
    int n_dead = 0;
    while (fread(&r, sizeof(r), 1, f) == 1) {
        if (r.magic != REC_MAGIC || r.ver != sizeof(mc_msg_t)) continue;
        recs++;
        if (r.m.status == MC_ST_CLEARED) { /* whole chat cleared: drop what came before */
            bool chan = r.m.kind == MC_MSG_CHANNEL || r.m.kind == MC_MSG_CHAN_OUT;
            int w = 0;
            for (int k = 0; k < n; ++k) {
                const mc_msg_t* q = &keep[k];
                bool hit = chan ? ((q->kind == MC_MSG_CHANNEL || q->kind == MC_MSG_CHAN_OUT) && q->chan == r.m.chan)
                                : ((q->kind == MC_MSG_DM_IN || q->kind == MC_MSG_DM_OUT) && memcmp(q->prefix, r.m.prefix, 6) == 0);
                if (!hit) keep[w++] = *q;
            }
            n = w;
            continue;
        }
        int i;
        for (i = n - 1; i >= 0; --i) if (keep[i].id == r.m.id) break;
        if (r.m.status == MC_ST_DELETED) { /* deleted on this board */
            if (i >= 0) { memmove(&keep[i], &keep[i + 1], sizeof(mc_msg_t) * (n - i - 1)); n--; }
            dead[n_dead++ % 64] = r.m.id;
            continue;
        }
        { /* a late status update for a deleted message must not bring it back */
            bool gone = false;
            for (int d = 0; d < 64 && d < n_dead; ++d) if (dead[d] == r.m.id) { gone = true; break; }
            if (gone) continue;
        }
        if (i >= 0) { keep[i] = r.m; continue; } /* status update */
        if (n == MC_MAX_MSGS) { memmove(keep, keep + 1, sizeof(mc_msg_t) * (MC_MAX_MSGS - 1)); n--; }
        keep[n++] = r.m;
    }
    fclose(f);
    for (int i = 0; i < n; ++i) /* anything still in flight at power-off did not complete */
        if (keep[i].status == MC_ST_SENDING || keep[i].status == MC_ST_RETRYING) keep[i].status = MC_ST_FAILED;
    app_state_prepend_msgs(keep, n);
    ESP_LOGI(TAG, "history: %d messages from %d records", n, recs);
    if (recs > MAX_FILE_RECS) { /* compact */
        FILE* t = fopen(TMP_PATH, "wb");
        if (t) {
            for (int i = 0; i < n; ++i) { rec_t w = { REC_MAGIC, sizeof(mc_msg_t), keep[i] }; fwrite(&w, sizeof(w), 1, t); }
            fclose(t);
            remove(FILE_PATH);
            rename(TMP_PATH, FILE_PATH);
            ESP_LOGI(TAG, "compacted to %d records", n);
        }
    }
    heap_caps_free(keep);
    return n;
}

static void task(void*)
{
    /* History lives in internal flash ("msgs" FAT partition), never the SD card. */
    esp_vfs_fat_mount_config_t mc = {};
    mc.format_if_mount_failed = true;
    mc.max_files = 8; /* msgs.bin/tmp, repcache.bin/tmp */
    mc.allocation_unit_size = 4096;
    wl_handle_t wl;
    esp_err_t e = esp_vfs_fat_spiflash_mount_rw_wl(DIR_PATH, "msgs", &mc, &wl);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "internal store mount failed: %s", esp_err_to_name(e));
        app_state_set_msg_hook(nullptr);
        vTaskDelete(nullptr);
        return;
    }
    uint64_t tot = 0, fre = 0;
    esp_vfs_fat_info(DIR_PATH, &tot, &fre);
    ESP_LOGI(TAG, "internal store mounted: %lu KB, %lu KB free", (unsigned long)(tot / 1024), (unsigned long)(fre / 1024));
    s_ready = true;
    load();
    mc_msg_t m;
    for (;;) {
        if (xQueueReceive(s_q, &m, portMAX_DELAY) != pdTRUE) continue;
        FILE* f = fopen(FILE_PATH, "ab");
        if (!f) continue;
        do {
            rec_t r = { REC_MAGIC, sizeof(mc_msg_t), m };
            fwrite(&r, sizeof(r), 1, f);
        } while (xQueueReceive(s_q, &m, pdMS_TO_TICKS(200)) == pdTRUE);
        fclose(f);
    }
}

bool msg_store_ready(void) { return s_ready; }

void msg_store_start(void)
{
    s_q = xQueueCreate(48, sizeof(mc_msg_t));
    app_state_set_msg_hook(hook);
    xTaskCreatePinnedToCore(task, "msg_store", 6144, nullptr, 2, nullptr, 1);
}
