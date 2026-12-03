// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// In-process upstream MeshCore companion node for the Tab5 (replaces examples/companion_radio/main.cpp).
#include <Arduino.h>
#include <new>
#include <Mesh.h>
#include <SPIFFS.h>
#include "MyMesh.h"
#include "target.h"
#include "native_node.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

static const char* TAG = "mc-native";

/* ------------------------------ config in NVS ------------------------------ */
static const char* NS = "mc_native";

extern "C" void native_cfg_defaults(native_radio_cfg_t* c)
{
    memset(c, 0, sizeof(*c));
    c->freq_mhz = 869.618f;   /* MeshCore preset "EU/UK (Narrow)": 869.618 / 62.5 / SF8 / CR8 */
    c->bw_khz = 62.5f;
    c->sf = 8;
    c->cr = 8;
    c->tx_dbm = 22;
    c->sync_word = 0x12;      /* RADIOLIB_SX126X_SYNC_WORD_PRIVATE, as upstream std_init() */
    c->preamble = 0;          /* auto, as upstream (32 for SF<=8, 16 above) */
    c->tcxo_v = 1.8f;         /* Wio-SX1262 TCXO on DIO3 (xiao_s3_wio) */
    c->dio2_rf_sw = 1;
    c->rxen_gpio = NATIVE_PIN_RXEN;
    c->crc = 1;
    c->iq_inv = 0;
    c->rx_boost = 1;
    c->path_hash_size = 1;
    c->name[0] = 0;           /* empty = keep MeshCore's (pubkey hex) */
}

extern "C" const char* native_cfg_validate(native_radio_cfg_t* c)
{
    if (!(c->freq_mhz >= 150.0f && c->freq_mhz <= 960.0f)) return "Frequency must be 150-960 MHz";
    static const float bws[] = { 7.8f, 10.4f, 15.6f, 20.8f, 31.25f, 41.7f, 62.5f, 125.0f, 250.0f, 500.0f };
    bool bw_ok = false;
    for (float b : bws) if (fabsf(c->bw_khz - b) < 0.05f) { c->bw_khz = b; bw_ok = true; }
    if (!bw_ok) return "Bandwidth must be an SX1262 step (7.8 ... 500 kHz)";
    if (c->sf < 5 || c->sf > 12) return "Spreading factor must be 5-12";
    if (c->cr < 5 || c->cr > 8) return "Coding rate must be 4/5 - 4/8";
    if (c->tx_dbm < NATIVE_TX_MIN_DBM) c->tx_dbm = NATIVE_TX_MIN_DBM;
    if (c->tx_dbm > NATIVE_TX_MAX_DBM) c->tx_dbm = NATIVE_TX_MAX_DBM;
    if (c->preamble != 0 && (c->preamble < 6 || c->preamble > 128)) return "Preamble must be Auto or 6-128 symbols";
    if (c->tcxo_v != 0.0f && (c->tcxo_v < 1.6f || c->tcxo_v > 3.3f)) return "TCXO must be 0 (XTAL) or 1.6-3.3 V";
    if (c->rxen_gpio != -1 && c->rxen_gpio != NATIVE_PIN_RXEN) return "RX-enable must be G45 or none";
    if (c->path_hash_size < 1 || c->path_hash_size > 3) return "Path hash size must be 1-3 bytes";
    c->name[sizeof(c->name) - 1] = 0;
    return nullptr;
}

extern "C" bool native_cfg_load(native_radio_cfg_t* c)
{
    native_cfg_defaults(c);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    native_radio_cfg_t t;
    size_t n = sizeof(t);
    bool ok = nvs_get_blob(h, "cfg", &t, &n) == ESP_OK && n == sizeof(t) && t.valid == 1;
    nvs_close(h);
    if (ok && native_cfg_validate(&t) == nullptr) { *c = t; return true; }
    return false;
}

extern "C" bool native_cfg_save(const native_radio_cfg_t* c)
{
    native_radio_cfg_t t = *c;
    t.valid = 1;
    if (native_cfg_validate(&t)) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_blob(h, "cfg", &t, sizeof(t)) == ESP_OK;
    ok = ok && nvs_set_u8(h, "apply", 1) == ESP_OK;  /* push name/radio params into MeshCore prefs on next start */
    ok = ok && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

/* DataStore::formatFileSystem() (companion factory reset) lands here instead of nvs_flash_erase(). */
extern "C" esp_err_t mc_nvs_erase_guard(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return ESP_OK;
    nvs_erase_all(h);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGW(TAG, "factory reset: cleared the native node's NVS keys only (app settings kept)");
    return ESP_OK;
}

static bool take_apply_flag(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    nvs_get_u8(h, "apply", &v);
    if (v) { nvs_erase_key(h, "apply"); nvs_commit(h); }
    nvs_close(h);
    return v != 0;
}

/* -------------------------- app <-> node loopback -------------------------- */
typedef struct { uint16_t len; uint8_t data[MAX_FRAME_SIZE]; } frame_t;
static QueueHandle_t s_in;            /* app -> node */
static native_frame_cb_t s_cb;         /* node -> app */
static TaskHandle_t s_task;
static volatile bool s_running, s_radio_ok;

class LoopbackInterface : public BaseSerialInterface {
  bool _enabled = false;
public:
  void enable() override { _enabled = true; }
  void disable() override { _enabled = false; }
  bool isEnabled() const override { return _enabled; }
  bool isConnected() const override { return _enabled && s_cb != nullptr; }
  bool isWriteBusy() const override { return false; }
  size_t writeFrame(const uint8_t src[], size_t len) override {
    if (!_enabled || !s_cb || len == 0) return 0;
    s_cb(src, (int)len);   /* same path as a serial companion frame */
    return len;
  }
  size_t checkRecvFrame(uint8_t dest[]) override {
    frame_t f;
    if (!_enabled || !s_in || xQueueReceive(s_in, &f, 0) != pdTRUE) return 0;
    memcpy(dest, f.data, f.len);
    return f.len;
  }
};

static LoopbackInterface s_loop_if;
static StdRNG fast_rng;
static SimpleMeshTables tables;
static DataStore store(SPIFFS, rtc_clock);
static MyMesh* s_mesh;   /* ~120 KB (350 contacts, 256 offline frames): lives in PSRAM */
static char s_info[64];
static volatile int16_t s_last_rssi;
static volatile int8_t s_last_snr_x4;

static void apply_cfg_to_prefs(void)
{
    NodePrefs* p = s_mesh->getNodePrefs();
    p->freq = g_native_cfg.freq_mhz;
    p->bw = g_native_cfg.bw_khz;
    p->sf = g_native_cfg.sf;
    p->cr = g_native_cfg.cr;
    p->tx_power_dbm = g_native_cfg.tx_dbm;
    p->rx_boosted_gain = g_native_cfg.rx_boost;
    p->path_hash_mode = (uint8_t)(g_native_cfg.path_hash_size - 1);
    if (g_native_cfg.name[0]) snprintf(p->node_name, sizeof(p->node_name), "%s", g_native_cfg.name);
    radio_driver.setParams(p->freq, p->bw, p->sf, p->cr);
    radio_driver.setTxPower(p->tx_power_dbm);
    radio_driver.setRxBoostedGainMode(p->rx_boosted_gain);
    s_mesh->savePrefs();
    ESP_LOGI(TAG, "wizard settings applied to MeshCore prefs (name '%s', path hash %u byte%s)",
             p->node_name, g_native_cfg.path_hash_size, g_native_cfg.path_hash_size > 1 ? "s" : "");
}

static void node_task(void*)
{
    native_cfg_load(&g_native_cfg);
    if (!radio_init()) {
#if NATIVE_SELFTEST_NO_RADIO
        /* Bench self-test only (separate build): run MeshCore + loopback with no SX1262 fitted. */
        ESP_LOGW(TAG, "SELFTEST: SX1262 absent, running the MeshCore node without a radio");
    } else if (0) {
#endif
        snprintf(s_info, sizeof(s_info), "SX1262 init failed");
        s_radio_ok = false;
        s_running = false;
        s_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }
    s_radio_ok = true;
    fast_rng.begin(radio_driver.getRngSeed());
    if (!SPIFFS.begin(true)) ESP_LOGE(TAG, "mcfs mount failed: contacts/identity will not persist");
    store.begin();
    void* mem = heap_caps_malloc(sizeof(MyMesh), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mem) {
        snprintf(s_info, sizeof(s_info), "no memory for the MeshCore node");
        ESP_LOGE(TAG, "%s (%u bytes)", s_info, (unsigned)sizeof(MyMesh));
        s_running = false;
        s_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }
    s_mesh = new (mem) MyMesh(radio_driver, fast_rng, rtc_clock, tables, store);
    s_mesh->begin();   /* loads/creates identity, prefs, contacts, channels; never adverts */
    if (take_apply_flag()) apply_cfg_to_prefs();
    s_mesh->setBLEPin(0);
    s_loop_if.enable();
    s_mesh->startInterface(s_loop_if);
    NodePrefs* p = s_mesh->getNodePrefs();
    snprintf(s_info, sizeof(s_info), "%s  %.3f/%.1f/SF%u/CR%u", p->node_name, p->freq, p->bw, p->sf, p->cr);
    ESP_LOGI(TAG, "MeshCore %s node '%s' running, TX %s", FIRMWARE_VERSION, p->node_name,
             g_native_tx_enabled ? "ENABLED (saved choice)" : "disabled");
    s_running = true;
    uint32_t seen_rx = 0;
    for (;;) {
        s_mesh->loop();
        rtc_clock.tick();
        /* Stats snapshot taken here: RSSI/SNR reads use SPI and must stay on this task. */
        uint32_t rx = radio_driver.getPacketsRecv();
        if (rx != seen_rx) {
            seen_rx = rx;
            s_last_rssi = (int16_t)radio_driver.getLastRSSI();
            s_last_snr_x4 = (int8_t)(radio_driver.getLastSNR() * 4);
            ESP_LOGI(TAG, "RX packet #%u RSSI %d dBm SNR %.2f dB", (unsigned)rx, s_last_rssi, s_last_snr_x4 / 4.0f);
        }
        /* RX completion is latched by the DIO1 ISR; a frame from the UI notifies us. */
        /* Tick is 10 ms (CONFIG_FREERTOS_HZ=100). pdMS_TO_TICKS(1) and (5) both
         * become 0, which made this a busy loop at priority 4 on core 1 and
         * starved the map SD-mount worker (priority 3, same core). Always wait
         * at least one tick. */
        TickType_t wait = s_mesh->hasPendingWork() ? 1 : 2;
        ulTaskNotifyTake(pdTRUE, wait);
    }
}

/* Small persisted flags in the mc_native namespace ("tx_on", "tx_asked"). */
static bool nvs_flag_get(const char* key)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    uint8_t v = 0;
    nvs_get_u8(h, key, &v);
    nvs_close(h);
    return v != 0;
}
static void nvs_flag_set(const char* key, bool on)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, key, on ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

extern "C" bool native_node_start(native_frame_cb_t cb)
{
    s_cb = cb;
    if (s_task) return true;
    /* The user's saved TX choice (set from the Settings switch / the antenna prompt) survives restarts. */
    g_native_tx_enabled = nvs_flag_get("tx_on");
    if (!s_in) s_in = xQueueCreate(8, sizeof(frame_t));
    /* Internal RAM stack: ed25519 + SPI DMA buffers. */
    if (xTaskCreatePinnedToCore(node_task, "mc_node", 16384, nullptr, 4, &s_task, 1) != pdPASS) {
        s_task = nullptr;
        return false;
    }
    return true;
}

extern "C" bool native_node_running(void) { return s_running; }

extern "C" int native_node_write_frame(const uint8_t* data, int len)
{
    if (!s_in || len <= 0 || len > MAX_FRAME_SIZE) return -1;
    frame_t f;
    f.len = (uint16_t)len;
    memcpy(f.data, data, len);
    if (xQueueSend(s_in, &f, pdMS_TO_TICKS(50)) != pdTRUE) return -2;
    if (s_task) xTaskNotifyGive(s_task);
    return 0;
}

extern "C" void native_node_set_tx_enabled(bool on)
{
    g_native_tx_enabled = on;
    nvs_flag_set("tx_on", on);  /* kept across restarts */
    ESP_LOGW(TAG, "TX %s by user (saved)", on ? "ENABLED" : "disabled");
}
extern "C" bool native_node_tx_asked(void) { return nvs_flag_get("tx_asked"); }
extern "C" void native_node_set_tx_asked(void) { nvs_flag_set("tx_asked", true); }
extern "C" bool native_node_tx_enabled(void) { return g_native_tx_enabled; }

extern "C" void native_node_get_stats(native_stats_t* s)
{
    memset(s, 0, sizeof(*s));
    s->running = s_running;
    s->radio_ok = s_radio_ok;
    s->tx_enabled = g_native_tx_enabled;
    s->tx_blocked = g_native_tx_blocked;
    if (s_radio_ok) {
        s->rx_packets = radio_driver.getPacketsRecv();
        s->rx_errors = radio_driver.getPacketsRecvErrors();
        s->tx_sent = radio_driver.getPacketsSent();
        s->last_rssi = s_last_rssi;
        s->last_snr_x4 = s_last_snr_x4;
        s->noise_floor = radio_driver.noiseFloor();
    }
    snprintf(s->info, sizeof(s->info), "%s", s_info);
}

extern "C" const char* native_node_version(void) { return FIRMWARE_VERSION " (" FIRMWARE_BUILD_DATE ")"; }
