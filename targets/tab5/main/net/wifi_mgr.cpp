// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
#include "wifi_mgr.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_netif.h"
#include "esp_private/wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char* TAG = "wifi";

enum { C_SCAN = 1, C_CONNECT, C_CONNECT_SAVED, C_DISCONNECT, C_FORGET, C_BOOT, C_PROBE };
typedef struct { int cmd; char ssid[33]; char pass[65]; bool save; } wcmd_t;

static QueueHandle_t     s_q;
static SemaphoreHandle_t s_mx;
static wifi_status_t     s_st;
static volatile uint32_t s_gen = 1;
static bool              s_started;  /* esp_wifi_start done (wifi task only) */
static bool              s_init_failed;
static volatile bool     s_want;     /* user wants to be connected */
static volatile int      s_retries;
static volatile int64_t  s_retry_at; /* us; 0 = none */
static volatile bool     s_scan_busy;
static int               s_n_ap = -1;
static wifi_ap_t         s_ap[16];
static void (*s_time_cb)(time_t);
static volatile bool     s_time_pending;
static bool              s_sntp_on;
static volatile bool     s_got_ip_evt;

static void lock(void) { if (s_mx) xSemaphoreTake(s_mx, portMAX_DELAY); }
static void unlock(void) { if (s_mx) xSemaphoreGive(s_mx); }
static void bump(void) { s_gen++; }

static void set_state(int st, const char* err)
{
    lock();
    s_st.state = st;
    if (err) snprintf(s_st.err, sizeof(s_st.err), "%s", err);
    else if (st == WS_CONNECTED || st == WS_CONNECTING) s_st.err[0] = 0;
    if (st != WS_CONNECTED) { s_st.ip[0] = 0; s_st.rssi = 0; }
    unlock();
    bump();
}

/* ---------- NVS ---------- */
static void nvs_load(void)
{
    nvs_handle_t h;
    s_st.autoconn = true;
    if (nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof(s_st.saved_ssid);
    if (nvs_get_str(h, "ssid", s_st.saved_ssid, &n) != ESP_OK) s_st.saved_ssid[0] = 0;
    uint8_t a = 1;
    if (nvs_get_u8(h, "auto", &a) == ESP_OK) s_st.autoconn = a != 0;
    nvs_close(h);
}

static bool nvs_get_pass(char* out, size_t cap)
{
    nvs_handle_t h;
    out[0] = 0;
    if (nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = cap;
    esp_err_t e = nvs_get_blob(h, "pw", out, &n);
    nvs_close(h);
    if (e != ESP_OK) { out[0] = 0; return false; }
    if (n >= cap) n = cap - 1;
    out[n] = 0;
    return true;
}

static void nvs_save(const char* ssid, const char* pass)
{
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "ssid", ssid);
    nvs_set_blob(h, "pw", pass, strlen(pass));
    nvs_commit(h);
    nvs_close(h);
    lock();
    snprintf(s_st.saved_ssid, sizeof(s_st.saved_ssid), "%s", ssid);
    unlock();
}

static void nvs_forget(void)
{
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_key(h, "ssid");
    nvs_erase_key(h, "pw");
    nvs_commit(h);
    nvs_close(h);
    lock();
    s_st.saved_ssid[0] = 0;
    unlock();
}

/* ---------- events (event loop task) ---------- */
static const char* reason_text(uint8_t r)
{
    switch (r) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return "Wrong password?";
    case WIFI_REASON_NO_AP_FOUND:
        return "Network not found";
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_AUTH_EXPIRE:
        return "Could not join the network";
    case WIFI_REASON_BEACON_TIMEOUT:
        return "Signal lost";
    default:
        return "Disconnected";
    }
}

static void on_event(void*, esp_event_base_t base, int32_t id, void* data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t* ev = (wifi_event_sta_disconnected_t*)data;
        ESP_LOGW(TAG, "disconnected, reason %u", ev ? (unsigned)ev->reason : 0u);
        if (!s_want) { set_state(WS_IDLE, nullptr); return; }
        int n = ++s_retries;
        if (n > 6) {
            s_want = false;
            set_state(WS_ERROR, ev ? reason_text(ev->reason) : "Disconnected");
            return;
        }
        int secs = n < 5 ? (1 << n) : 30; /* 2, 4, 8, 16, 30, 30 s */
        s_retry_at = esp_timer_get_time() + (int64_t)secs * 1000000;
        char e[64];
        snprintf(e, sizeof(e), "%s - retry in %d s", ev ? reason_text(ev->reason) : "Disconnected", secs);
        set_state(WS_CONNECTING, nullptr);
        lock(); snprintf(s_st.err, sizeof(s_st.err), "%s", e); unlock();
        if (s_q) { wcmd_t c = {}; c.cmd = 0; xQueueSend(s_q, &c, 0); } /* wake the task */
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* ev = (ip_event_got_ip_t*)data;
        lock();
        snprintf(s_st.ip, sizeof(s_st.ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_st.state = WS_CONNECTED;
        s_st.err[0] = 0;
        unlock();
        s_retries = 0;
        s_retry_at = 0;
        s_got_ip_evt = true;
        ESP_LOGI(TAG, "connected, ip " IPSTR, IP2STR(&ev->ip_info.ip));
        bump();
        if (s_q) { wcmd_t c = {}; c.cmd = 0; xQueueSend(s_q, &c, 0); }
    }
}

static void sntp_sync_cb(struct timeval* tv)
{
    (void)tv;
    s_time_pending = true;
}


/* ---------- netif glue ----------
 * Same as IDF's default Wi-Fi STA handlers (wifi_default.c), but the C6 can report
 * WIFI_EVENT_STA_START more than once (seen on the Tab5: second one during a scan),
 * and the default handler then adds the lwIP netif twice -> assert. Guarded here. */
static esp_netif_t*  s_sta;
static volatile bool s_netif_up;
static void sta_start_h(void*, esp_event_base_t base, int32_t id, void* data)
{
    if (!s_sta) return;
    if (s_netif_up) { ESP_LOGW(TAG, "duplicate STA_START from the C6 ignored"); return; }
    wifi_netif_driver_t drv = (wifi_netif_driver_t)esp_netif_get_io_driver(s_sta);
    uint8_t mac[6];
    if (esp_wifi_get_if_mac(drv, mac) != ESP_OK) { ESP_LOGE(TAG, "no STA MAC"); return; }
    if (esp_wifi_is_if_ready_when_started(drv)) esp_wifi_register_if_rxcb(drv, esp_netif_receive, s_sta);
    esp_wifi_internal_reg_netstack_buf_cb(esp_netif_netstack_buf_ref, esp_netif_netstack_buf_free);
    esp_netif_set_mac(s_sta, mac);
    s_netif_up = true;
    esp_netif_action_start(s_sta, base, id, data);
}
static void sta_stop_h(void*, esp_event_base_t base, int32_t id, void* data)
{
    if (!s_sta || !s_netif_up) return;
    s_netif_up = false;
    esp_netif_action_stop(s_sta, base, id, data);
}
static void sta_conn_h(void*, esp_event_base_t base, int32_t id, void* data)
{
    if (!s_sta || !s_netif_up) return;
    wifi_netif_driver_t drv = (wifi_netif_driver_t)esp_netif_get_io_driver(s_sta);
    if (!esp_wifi_is_if_ready_when_started(drv)) esp_wifi_register_if_rxcb(drv, esp_netif_receive, s_sta);
    esp_netif_action_connected(s_sta, base, id, data);
}
static void sta_disc_h(void*, esp_event_base_t base, int32_t id, void* data)
{
    if (!s_sta || !s_netif_up) return;
    esp_netif_action_disconnected(s_sta, base, id, data);
}
static void sta_ip_h(void*, esp_event_base_t base, int32_t id, void* data)
{
    if (!s_sta) return;
    esp_wifi_internal_set_sta_ip();
    esp_netif_action_got_ip(s_sta, base, id, data);
}

/* ---------- driver (wifi task only) ---------- */
static bool ensure_started(void)
{
    if (s_started) return true;
    if (s_init_failed) return false;
    set_state(WS_STARTING, nullptr);
    int64_t t0 = esp_timer_get_time();
    esp_err_t e = esp_netif_init();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) ESP_LOGW(TAG, "netif init %s", esp_err_to_name(e));
    e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) ESP_LOGW(TAG, "event loop %s", esp_err_to_name(e));
    if (!s_sta) {
        esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_WIFI_STA();
        s_sta = esp_netif_new(&ncfg);
        if (!s_sta || esp_netif_attach_wifi_station(s_sta) != ESP_OK) {
            s_init_failed = true;
            set_state(WS_ERROR, "Network interface failed");
            return false;
        }
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_START, sta_start_h, nullptr);
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_STOP, sta_stop_h, nullptr);
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, sta_conn_h, nullptr);
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, sta_disc_h, nullptr);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, sta_ip_h, nullptr);
    }
    wifi_init_config_t icfg = WIFI_INIT_CONFIG_DEFAULT();
    e = esp_wifi_init(&icfg);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init: %s (C6 did not start Wi-Fi)", esp_err_to_name(e));
        s_init_failed = true;
        set_state(WS_ERROR, "Wi-Fi coprocessor did not answer");
        return false;
    }
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_event, nullptr);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, nullptr);
    esp_wifi_set_storage(WIFI_STORAGE_RAM); /* our NVS copy is the only stored one */
    e = esp_wifi_set_mode(WIFI_MODE_STA);
    if (e == ESP_OK) e = esp_wifi_start();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "wifi start: %s", esp_err_to_name(e));
        s_init_failed = true;
        set_state(WS_ERROR, "Wi-Fi did not start");
        return false;
    }
    /* BLE shares the C6 radio: modem sleep lets the coexistence scheduler give BLE its slots. */
    esp_err_t pe = esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    s_started = true;
    ESP_LOGI(TAG, "Wi-Fi started on the C6 in %lld ms (power save min-modem: %s)",
             (long long)((esp_timer_get_time() - t0) / 1000), esp_err_to_name(pe));
    set_state(WS_IDLE, nullptr);
    return true;
}

static void do_scan(bool probe)
{
    if (!ensure_started()) { s_scan_busy = false; s_n_ap = 0; bump(); return; }
    int prev = s_st.state;
    if (prev != WS_CONNECTED && prev != WS_CONNECTING) set_state(WS_SCANNING, nullptr);
    wifi_scan_config_t sc = {};
    sc.show_hidden = false;
    int64_t t0 = esp_timer_get_time();
    esp_err_t e = esp_wifi_scan_start(&sc, true);
    uint16_t num = 0;
    wifi_ap_record_t* rec = nullptr;
    int n = 0;
    if (e == ESP_OK) {
        esp_wifi_scan_get_ap_num(&num);
        if (num > 30) num = 30;
        rec = (wifi_ap_record_t*)calloc(num ? num : 1, sizeof(wifi_ap_record_t));
        uint16_t got = num;
        if (rec && num && esp_wifi_scan_get_ap_records(&got, rec) == ESP_OK) {
            /* strongest first, one entry per name, no hidden names */
            for (int i = 0; i < (int)got; ++i)
                for (int j = i + 1; j < (int)got; ++j)
                    if (rec[j].rssi > rec[i].rssi) { wifi_ap_record_t t = rec[i]; rec[i] = rec[j]; rec[j] = t; }
            lock();
            for (int i = 0; i < (int)got && n < 16; ++i) {
                const char* nm = (const char*)rec[i].ssid;
                if (!nm[0]) continue;
                bool dup = false;
                for (int k = 0; k < n; ++k) if (strcmp(s_ap[k].ssid, nm) == 0) { dup = true; break; }
                if (dup) continue;
                snprintf(s_ap[n].ssid, sizeof(s_ap[n].ssid), "%s", nm);
                s_ap[n].rssi = rec[i].rssi;
                s_ap[n].secure = rec[i].authmode != WIFI_AUTH_OPEN;
                n++;
            }
            s_n_ap = n;
            unlock();
        } else { lock(); s_n_ap = 0; unlock(); }
        if (probe) ESP_LOGI(TAG, "probe: scan ok in %lld ms, %u access points, %d names, best %d dBm",
                            (long long)((esp_timer_get_time() - t0) / 1000), (unsigned)num, n, n ? s_ap[0].rssi : 0);
        free(rec);
    } else {
        ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(e));
        lock(); s_n_ap = 0; unlock();
    }
    s_scan_busy = false;
    if (prev != WS_CONNECTED && prev != WS_CONNECTING) set_state(e == ESP_OK ? WS_IDLE : WS_ERROR, e == ESP_OK ? nullptr : "Scan failed");
    else bump();
}

static void do_connect(const char* ssid, const char* pass)
{
    if (!ensure_started()) return;
    wifi_config_t cfg = {};
    snprintf((char*)cfg.sta.ssid, sizeof(cfg.sta.ssid), "%s", ssid);
    snprintf((char*)cfg.sta.password, sizeof(cfg.sta.password), "%s", pass ? pass : "");
    cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.pmf_cfg.required = false;
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    s_want = false;
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(150));
    lock();
    snprintf(s_st.ssid, sizeof(s_st.ssid), "%s", ssid);
    unlock();
    esp_err_t e = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    memset(&cfg, 0, sizeof(cfg));
    if (e != ESP_OK) { set_state(WS_ERROR, "Could not set Wi-Fi config"); return; }
    s_retries = 0;
    s_retry_at = 0;
    s_want = true;
    set_state(WS_CONNECTING, nullptr);
    ESP_LOGI(TAG, "connecting to \"%s\"", ssid); /* never the password */
    e = esp_wifi_connect();
    if (e != ESP_OK) { s_want = false; set_state(WS_ERROR, "Could not start connecting"); }
}

static void after_ip(void)
{
    if (!s_sntp_on) {
        esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        sc.sync_cb = sntp_sync_cb;
        if (esp_netif_sntp_init(&sc) == ESP_OK) s_sntp_on = true;
    }
}

static void poll_rssi(void)
{
    wifi_ap_record_t ap = {};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        lock();
        if (s_st.rssi != ap.rssi) { s_st.rssi = ap.rssi; s_gen++; }
        unlock();
    }
}

static void wifi_task(void*)
{
    int64_t last_rssi = 0;
    for (;;) {
        wcmd_t c = {};
        bool got = xQueueReceive(s_q, &c, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (got) {
            switch (c.cmd) {
            case C_BOOT: {
                vTaskDelay(pdMS_TO_TICKS(8000)); /* let the radio's BLE link come up first */
                char ss[33], pw[65];
                lock(); snprintf(ss, sizeof(ss), "%s", s_st.saved_ssid); bool a = s_st.autoconn; unlock();
                if (ss[0] && a) {
                    nvs_get_pass(pw, sizeof(pw));
                    ESP_LOGI(TAG, "reconnecting to the saved network at boot");
                    do_connect(ss, pw);
                    memset(pw, 0, sizeof(pw));
                } else ESP_LOGI(TAG, "%s", ss[0] ? "saved network, reconnect at boot off" : "no saved network; Wi-Fi stays off");
                break;
            }
            case C_SCAN: do_scan(false); break;
            case C_PROBE: do_scan(true); break;
            case C_CONNECT:
                if (c.save) nvs_save(c.ssid, c.pass);
                do_connect(c.ssid, c.pass);
                break;
            case C_CONNECT_SAVED: {
                char ss[33], pw[65];
                lock(); snprintf(ss, sizeof(ss), "%s", s_st.saved_ssid); unlock();
                if (ss[0]) { nvs_get_pass(pw, sizeof(pw)); do_connect(ss, pw); memset(pw, 0, sizeof(pw)); }
                break;
            }
            case C_DISCONNECT:
            case C_FORGET:
                s_want = false;
                s_retry_at = 0;
                if (s_started) esp_wifi_disconnect();
                if (c.cmd == C_FORGET) nvs_forget();
                set_state(s_started ? WS_IDLE : WS_OFF, nullptr);
                lock(); s_st.err[0] = 0; unlock();
                break;
            default: break;
            }
            memset(&c, 0, sizeof(c));
        }
        if (s_got_ip_evt) { s_got_ip_evt = false; after_ip(); }
        if (s_retry_at && esp_timer_get_time() >= s_retry_at && s_want) {
            s_retry_at = 0;
            esp_wifi_connect();
        }
        if (s_time_pending) {
            s_time_pending = false;
            time_t now = time(nullptr);
            lock(); s_st.time_synced = true; unlock();
            bump();
            ESP_LOGI(TAG, "clock set from internet time (SNTP)");
            if (s_time_cb) s_time_cb(now);
        }
        if (s_st.state == WS_CONNECTED && esp_timer_get_time() - last_rssi > 10000000) {
            last_rssi = esp_timer_get_time();
            poll_rssi();
        }
    }
}

static void ensure_task(void)
{
    if (s_q) return;
    s_mx = xSemaphoreCreateMutex();
    s_q = xQueueCreate(6, sizeof(wcmd_t));
    nvs_load();
    xTaskCreatePinnedToCore(wifi_task, "wifi_mgr", 6144, nullptr, 4, nullptr, 0);
}

static void post(int cmd)
{
    ensure_task();
    wcmd_t c = {};
    c.cmd = cmd;
    xQueueSend(s_q, &c, pdMS_TO_TICKS(100));
}

/* ---------- public ---------- */
void wifi_mgr_boot(void) { post(C_BOOT); }
void wifi_mgr_scan(void)
{
    ensure_task();
    if (s_scan_busy) return;
    s_scan_busy = true;
    lock(); s_n_ap = -1; unlock();
    bump();
    post(C_SCAN);
}
void wifi_mgr_probe(void) { post(C_PROBE); }
bool wifi_mgr_scan_busy(void) { return s_scan_busy; }
int wifi_mgr_scan_results(wifi_ap_t* out, int max)
{
    if (!s_mx || s_scan_busy) return -1;
    lock();
    int n = s_n_ap;
    if (n > max) n = max;
    for (int i = 0; i < n; ++i) out[i] = s_ap[i];
    unlock();
    return n;
}
void wifi_mgr_connect(const char* ssid, const char* pass, bool save)
{
    ensure_task();
    wcmd_t c = {};
    c.cmd = C_CONNECT;
    snprintf(c.ssid, sizeof(c.ssid), "%s", ssid ? ssid : "");
    snprintf(c.pass, sizeof(c.pass), "%s", pass ? pass : "");
    c.save = save;
    xQueueSend(s_q, &c, pdMS_TO_TICKS(100));
    memset(&c, 0, sizeof(c));
}
void wifi_mgr_connect_saved(void) { post(C_CONNECT_SAVED); }
void wifi_mgr_disconnect(void) { post(C_DISCONNECT); }
void wifi_mgr_forget(void) { post(C_FORGET); }
void wifi_mgr_set_auto(bool on)
{
    ensure_task();
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "auto", on ? 1 : 0); nvs_commit(h); nvs_close(h); }
    lock(); s_st.autoconn = on; unlock();
    bump();
}
void wifi_mgr_status(wifi_status_t* out)
{
    ensure_task();
    lock();
    *out = s_st;
    unlock();
}
bool wifi_mgr_up(void) { return s_st.state == WS_CONNECTED; }
uint32_t wifi_mgr_gen(void) { return s_gen; }
void wifi_mgr_set_time_cb(void (*cb)(time_t)) { s_time_cb = cb; }
