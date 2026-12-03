// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// Minimal Arduino Print/Stream for the native MeshCore port (ESP-IDF, no Arduino core).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#define DEC 10
#define HEX 16
#define OCT 8
#define BIN 2

class Print {
public:
  virtual ~Print() {}
  virtual size_t write(uint8_t b) = 0;
  virtual size_t write(const uint8_t* buf, size_t n) {
    size_t t = 0;
    for (size_t i = 0; i < n; i++) t += write(buf[i]);
    return t;
  }
  size_t write(const char* s) { return s ? write((const uint8_t*)s, strlen(s)) : 0; }
  size_t write(const char* b, size_t n) { return write((const uint8_t*)b, n); }
  size_t print(const char* s) { return write(s); }
  size_t print(char c) { return write((uint8_t)c); }
  size_t print(long v, int base = DEC) { char b[40]; fmtl(b, sizeof b, v, base); return write(b); }
  size_t print(int v, int base = DEC) { return print((long)v, base); }
  size_t print(unsigned int v, int base = DEC) { return print((unsigned long)v, base); }
  size_t print(unsigned char v, int base = DEC) { return print((unsigned long)v, base); }
  size_t print(unsigned long v, int base = DEC) { char b[40]; fmtul(b, sizeof b, v, base); return write(b); }
  size_t print(long long v, int base = DEC) { char b[40]; snprintf(b, sizeof b, "%lld", v); return write(b); }
  size_t print(unsigned long long v, int base = DEC) { char b[40]; snprintf(b, sizeof b, "%llu", v); return write(b); }
  size_t print(double v, int digits = 2) { char b[48]; snprintf(b, sizeof b, "%.*f", digits, v); return write(b); }
  size_t println() { return write("\r\n"); }
  template <typename T> size_t println(T v) { size_t n = print(v); return n + println(); }
  template <typename T> size_t println(T v, int f) { size_t n = print(v, f); return n + println(); }
  size_t printf(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
    char b[256];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n < 0) return 0;
    return write((const uint8_t*)b, (size_t)n < sizeof b ? (size_t)n : sizeof b - 1);
  }
  virtual void flush() {}
private:
  static void fmtl(char* b, size_t n, long v, int base) {
    if (base == HEX) snprintf(b, n, "%lx", v); else if (base == OCT) snprintf(b, n, "%lo", v); else snprintf(b, n, "%ld", v);
  }
  static void fmtul(char* b, size_t n, unsigned long v, int base) {
    if (base == HEX) snprintf(b, n, "%lx", v); else if (base == OCT) snprintf(b, n, "%lo", v); else snprintf(b, n, "%lu", v);
  }
};

class Stream : public Print {
public:
  virtual int available() { return 0; }
  virtual int read() { return -1; }
  virtual int peek() { return -1; }
  virtual size_t readBytes(uint8_t* buf, size_t n) {
    size_t i = 0;
    while (i < n) { int c = read(); if (c < 0) break; buf[i++] = (uint8_t)c; }
    return i;
  }
  size_t readBytes(char* buf, size_t n) { return readBytes((uint8_t*)buf, n); }
  void setTimeout(unsigned long) {}
};
