// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Minimal CayenneLPP encoder: the subset MeshCore companion telemetry uses.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

#define LPP_DIGITAL_INPUT 0
#define LPP_ANALOG_INPUT 2
#define LPP_TEMPERATURE 103
#define LPP_RELATIVE_HUMIDITY 104
#define LPP_BAROMETRIC_PRESSURE 115
#define LPP_VOLTAGE 116
#define LPP_CURRENT 117
#define LPP_POWER 128
#define LPP_ALTITUDE 121
#define LPP_GPS 136

class CayenneLPP {
  uint8_t* _buf;
  uint8_t _max;
  uint8_t _len = 0;
  bool put(uint8_t ch, uint8_t type, int32_t v, int n) {
    if (_len + 2 + n > _max) return false;
    _buf[_len++] = ch; _buf[_len++] = type;
    for (int i = n - 1; i >= 0; --i) _buf[_len++] = (uint8_t)(v >> (8 * i));
    return true;
  }
public:
  explicit CayenneLPP(uint8_t size) : _max(size) { _buf = new uint8_t[size]; }
  ~CayenneLPP() { delete[] _buf; }
  void reset() { _len = 0; }
  uint8_t getSize() const { return _len; }
  uint8_t* getBuffer() { return _buf; }
  uint8_t addDigitalInput(uint8_t ch, uint32_t v) { return put(ch, LPP_DIGITAL_INPUT, v, 1) ? _len : 0; }
  uint8_t addAnalogInput(uint8_t ch, float v) { return put(ch, LPP_ANALOG_INPUT, lroundf(v * 100), 2) ? _len : 0; }
  uint8_t addTemperature(uint8_t ch, float c) { return put(ch, LPP_TEMPERATURE, lroundf(c * 10), 2) ? _len : 0; }
  uint8_t addRelativeHumidity(uint8_t ch, float rh) { return put(ch, LPP_RELATIVE_HUMIDITY, lroundf(rh * 2), 1) ? _len : 0; }
  uint8_t addBarometricPressure(uint8_t ch, float hpa) { return put(ch, LPP_BAROMETRIC_PRESSURE, lroundf(hpa * 10), 2) ? _len : 0; }
  uint8_t addVoltage(uint8_t ch, float v) { return put(ch, LPP_VOLTAGE, lroundf(v * 100), 2) ? _len : 0; }
  uint8_t addCurrent(uint8_t ch, float a) { return put(ch, LPP_CURRENT, lroundf(a * 1000), 2) ? _len : 0; }
  uint8_t addPower(uint8_t ch, float w) { return put(ch, LPP_POWER, lroundf(w), 2) ? _len : 0; }
  uint8_t addAltitude(uint8_t ch, float m) { return put(ch, LPP_ALTITUDE, lroundf(m), 2) ? _len : 0; }
  uint8_t addGPS(uint8_t ch, float lat, float lon, float alt) {
    if (_len + 11 > _max) return 0;
    _buf[_len++] = ch; _buf[_len++] = LPP_GPS;
    int32_t a = lroundf(lat * 10000), o = lroundf(lon * 10000), h = lroundf(alt * 100);
    int32_t v[3] = {a, o, h};
    for (int k = 0; k < 3; ++k) { _buf[_len++] = v[k] >> 16; _buf[_len++] = v[k] >> 8; _buf[_len++] = v[k]; }
    return _len;
  }
};
