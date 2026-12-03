// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// MeshCore "variant" for the M5Stack Tab5 + Seeed Wio-SX1262 on the M5-Bus (native port, ESP-IDF).
// Modelled on variants/xiao_s3_wio (TCXO 1.8 V on DIO3, DIO2 RF switch, RX-enable pin, boosted RX).
#pragma once

#define RADIOLIB_STATIC_ONLY 1
#include <RadioLib.h>
#include <Mesh.h>
#include <helpers/radiolib/RadioLibWrappers.h>
#include <helpers/radiolib/CustomSX1262Wrapper.h>
#include <helpers/SensorManager.h>
#include <helpers/KeyValueStore.h>
#include "native_node.h"

class Tab5NativeBoard : public mesh::MainBoard {
public:
  uint16_t getBattMilliVolts() override;
  float getMCUTemperature() override;
  const char* getManufacturerName() const override { return "M5Stack Tab5 + Wio-SX1262"; }
  void reboot() override;
  uint8_t getStartupReason() const override { return BD_STARTUP_NORMAL; }
  void attachDynamicPrefs(KeyValueStore*) {}
};

// Wrapper with the TX gate and an optional fixed preamble on top of upstream's SX1262 wrapper.
class GatedSX1262Wrapper : public CustomSX1262Wrapper {
public:
  GatedSX1262Wrapper(CustomSX1262& r, mesh::MainBoard& b) : CustomSX1262Wrapper(r, b) {}
  bool startSendRaw(const uint8_t* bytes, int len) override;
  void setParams(float freq, float bw, uint8_t sf, uint8_t cr) override;
  int16_t noiseFloor() const { return _noise_floor; }
};

class SystemRTCClock : public mesh::RTCClock {
public:
  uint32_t getCurrentTime() override;
  void setCurrentTime(uint32_t t) override;
};

extern Tab5NativeBoard board;
extern GatedSX1262Wrapper radio_driver;
extern SystemRTCClock rtc_clock;
extern SensorManager sensors;
extern CustomSX1262 radio;

bool radio_init();
mesh::LocalIdentity radio_new_identity();

// runtime hardware config (from NVS, set by the Radio Setup wizard)
extern native_radio_cfg_t g_native_cfg;
extern volatile bool g_native_tx_enabled;
extern volatile uint32_t g_native_tx_blocked;
