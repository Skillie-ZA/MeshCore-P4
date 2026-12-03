// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Arduino API subset for running upstream MeshCore under plain ESP-IDF (Tab5 native port).
// Only what MeshCore core + companion_radio + rweather Crypto use. Not a general Arduino core.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "esp_attr.h"
#include "Stream.h"
#include "SPI.h"

#ifdef __cplusplus
#include <algorithm>
#include <cmath>
using std::isnan;
using std::min;
using std::max;
extern "C" {
#endif
uint32_t millis(void);
uint32_t micros(void);
void delay(uint32_t ms);
void delayMicroseconds(uint32_t us);
void yield(void);
long arduino_random_range(long lo, long hi);
void randomSeed(unsigned long seed);
#ifdef __cplusplus
}
inline char* ltoa(long v, char* buf, int base) { if (base == 16) sprintf(buf, "%lx", v); else sprintf(buf, "%ld", v); return buf; }
inline long random(long hi) { return arduino_random_range(0, hi); }
inline long random(long lo, long hi) { return arduino_random_range(lo, hi); }
#endif

#ifndef PROGMEM
#define PROGMEM
#endif
#ifndef PGM_P
#define PGM_P const char*
#endif
#define pgm_read_byte(a) (*(const uint8_t*)(a))
#define pgm_read_word(a) (*(const uint16_t*)(a))
#define pgm_read_dword(a) (*(const uint32_t*)(a))
#define memcpy_P memcpy
#define strcpy_P strcpy
#define F(s) (s)
#ifndef ICACHE_RAM_ATTR
#define ICACHE_RAM_ATTR IRAM_ATTR
#endif

#ifndef constrain
#define constrain(amt, low, high) ((amt) < (low) ? (low) : ((amt) > (high) ? (high) : (amt)))
#endif

typedef uint8_t byte;
typedef bool boolean;

#define LOW 0
#define HIGH 1
#define INPUT 0x01
#define OUTPUT 0x03
#define INPUT_PULLUP 0x05

#ifdef __cplusplus
void pinMode(uint32_t pin, uint8_t mode);
void digitalWrite(uint32_t pin, uint8_t val);
int digitalRead(uint32_t pin);

// Console sink for MeshCore's Serial.print*/printf (goes to the IDF log console). Read side is empty.
class ConsoleSerial : public Stream {
public:
  void begin(unsigned long) {}
  size_t write(uint8_t b) override { putchar(b); return 1; }
  size_t write(const uint8_t* b, size_t n) override { fwrite(b, 1, n, stdout); return n; }
  using Print::write;
  int available() override { return 0; }
  int read() override { return -1; }
  operator bool() const { return true; }
};
extern ConsoleSerial Serial;
#endif
