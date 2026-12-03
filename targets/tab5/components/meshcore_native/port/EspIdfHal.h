// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// RadioLib HAL for ESP-IDF (ESP32-P4) using the spi_master driver and the GPIO ISR service.
#pragma once
#include <RadioLib.h>
#include "driver/spi_master.h"

class EspIdfHal : public RadioLibHal {
public:
  EspIdfHal(spi_host_device_t host, int sck, int miso, int mosi, uint32_t hz = 8000000);
  void init() override;
  void term() override;
  void pinMode(uint32_t pin, uint32_t mode) override;
  void digitalWrite(uint32_t pin, uint32_t value) override;
  uint32_t digitalRead(uint32_t pin) override;
  void attachInterrupt(uint32_t interruptNum, void (*interruptCb)(void), uint32_t mode) override;
  void detachInterrupt(uint32_t interruptNum) override;
  void delay(RadioLibTime_t ms) override;
  void delayMicroseconds(RadioLibTime_t us) override;
  RadioLibTime_t millis() override;
  RadioLibTime_t micros() override;
  long pulseIn(uint32_t pin, uint32_t state, RadioLibTime_t timeout) override;
  void spiBegin() override;
  void spiBeginTransaction() override {}
  void spiTransfer(uint8_t* out, size_t len, uint8_t* in) override;
  void spiEndTransaction() override {}
  void spiEnd() override;
  void yield() override;
  bool spiReady() const { return _dev != nullptr; }
private:
  spi_host_device_t _host;
  int _sck, _miso, _mosi;
  uint32_t _hz;
  spi_device_handle_t _dev = nullptr;
  bool _bus_owned = false;
};
