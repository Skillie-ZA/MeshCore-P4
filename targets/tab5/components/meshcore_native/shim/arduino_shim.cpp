// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Arduino shim implementation for the native MeshCore port (ESP-IDF).
#include <Arduino.h>
#include <FS.h>
#include <SPIFFS.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_spiffs.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "mc-shim";

ConsoleSerial Serial;
fs::FS SPIFFS("/mcfs");

extern "C" uint32_t millis(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
extern "C" uint32_t micros(void) { return (uint32_t)esp_timer_get_time(); }
extern "C" void delay(uint32_t ms) { vTaskDelay(ms ? pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1 : 1); }
extern "C" void delayMicroseconds(uint32_t us) { esp_rom_delay_us(us); }
extern "C" void yield(void) { taskYIELD(); }

// MeshCore's StdRNG seeds this from the radio; mix in the hardware RNG as well.
static uint32_t s_rng = 0x6d2b79f5u;
extern "C" void randomSeed(unsigned long seed) { s_rng ^= (uint32_t)seed ^ esp_random(); if (!s_rng) s_rng = 1; }
extern "C" long arduino_random_range(long lo, long hi)
{
    if (hi <= lo) return lo;
    s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5;
    uint32_t r = s_rng ^ esp_random();
    return lo + (long)(r % (uint32_t)(hi - lo));
}

void pinMode(uint32_t pin, uint8_t mode)
{
    if (pin >= GPIO_NUM_MAX) return;
    gpio_reset_pin((gpio_num_t)pin);
    gpio_set_direction((gpio_num_t)pin, mode == OUTPUT ? GPIO_MODE_OUTPUT : GPIO_MODE_INPUT);
    if (mode == INPUT_PULLUP) gpio_set_pull_mode((gpio_num_t)pin, GPIO_PULLUP_ONLY);
}
void digitalWrite(uint32_t pin, uint8_t v) { if (pin < GPIO_NUM_MAX) gpio_set_level((gpio_num_t)pin, v); }
int digitalRead(uint32_t pin) { return pin < GPIO_NUM_MAX ? gpio_get_level((gpio_num_t)pin) : 0; }

/* ---------------- fs::File / fs::FS over VFS ---------------- */
namespace fs {

static const char* base_name(const char* p)
{
    const char* s = strrchr(p, '/');
    return s ? s + 1 : p;
}

File::File(FILE* f, const char* path) : _f(f)
{
    snprintf(_path, sizeof(_path), "%s", path);
    snprintf(_name, sizeof(_name), "%s", base_name(path));
}
File::File(DIR* d, const char* path) : _d(d), _dir(true)
{
    snprintf(_path, sizeof(_path), "%s", path);
    snprintf(_name, sizeof(_name), "%s", base_name(path));
}
int File::available()
{
    if (!_f) return 0;
    long cur = ftell(_f);
    fseek(_f, 0, SEEK_END);
    long end = ftell(_f);
    fseek(_f, cur, SEEK_SET);
    return end > cur ? (int)(end - cur) : 0;
}
size_t File::size()
{
    if (!_f) return 0;
    long cur = ftell(_f);
    fseek(_f, 0, SEEK_END);
    long end = ftell(_f);
    fseek(_f, cur, SEEK_SET);
    return end > 0 ? (size_t)end : 0;
}
void File::close()
{
    if (_f) { fclose(_f); _f = nullptr; }
    if (_d) { closedir(_d); _d = nullptr; }
}
File File::openNextFile()
{
    if (!_d) return File();
    struct dirent* e = readdir(_d);
    if (!e) return File();
    char p[96];
    snprintf(p, sizeof(p), "%s/%s", _path, e->d_name);
    FILE* f = fopen(p, "r");
    return f ? File(f, p) : File();
}

char* FS::full(char* out, size_t n, const char* p) const
{
    snprintf(out, n, "%s%s%s", _base, (p && p[0] == '/') ? "" : "/", p ? p : "");
    return out;
}

bool FS::begin(bool formatOnFail)
{
    esp_vfs_spiffs_conf_t c = {};
    c.base_path = _base;
    c.partition_label = "mcfs";
    c.max_files = 6;
    c.format_if_mount_failed = formatOnFail;
    esp_err_t e = esp_vfs_spiffs_register(&c);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "spiffs mount: %s", esp_err_to_name(e));
        return false;
    }
    size_t tot = 0, used = 0;
    esp_spiffs_info("mcfs", &tot, &used);
    ESP_LOGI(TAG, "mcfs mounted at %s: %u KB used of %u KB", _base, (unsigned)(used / 1024), (unsigned)(tot / 1024));
    return true;
}

File FS::open(const char* path, const char* mode, bool create)
{
    char p[96];
    full(p, sizeof(p), path);
    struct stat st;
    // SPIFFS is flat: a "directory" open lists the root.
    if ((mode == nullptr || mode[0] == 'r') && (strcmp(path, "/") == 0 || (stat(p, &st) == 0 && S_ISDIR(st.st_mode)))) {
        DIR* d = opendir(_base);
        return d ? File(d, _base) : File();
    }
    const char* m = mode ? mode : "r";
    // Arduino-ESP32 "w" truncates, "a" appends, "r+" for blob rewrite.
    if (m[0] == 'r' && stat(p, &st) != 0) return File();
    FILE* f = fopen(p, m[0] == 'w' ? "wb" : m[0] == 'a' ? "ab" : (m[1] == '+' ? "r+b" : "rb"));
    (void)create;
    return f ? File(f, p) : File();
}
bool FS::exists(const char* path) { char p[96]; struct stat st; return stat(full(p, sizeof(p), path), &st) == 0; }
bool FS::remove(const char* path) { char p[96]; return unlink(full(p, sizeof(p), path)) == 0; }
bool FS::rename(const char* a, const char* b) { char p[96], q[96]; return ::rename(full(p, sizeof(p), a), full(q, sizeof(q), b)) == 0; }
bool FS::mkdir(const char*) { return true; } /* SPIFFS has no directories; "/bl/xxxx" is a flat name */
bool FS::format() { return esp_spiffs_format("mcfs") == ESP_OK; }
size_t FS::totalBytes() { size_t t = 0, u = 0; esp_spiffs_info("mcfs", &t, &u); return t; }
size_t FS::usedBytes() { size_t t = 0, u = 0; esp_spiffs_info("mcfs", &t, &u); return u; }

}  // namespace fs
