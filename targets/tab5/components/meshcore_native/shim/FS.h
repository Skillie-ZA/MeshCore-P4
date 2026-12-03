// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 MeshCore-P4 contributors
// fs::FS / File over ESP-IDF VFS (SPIFFS partition "mcfs" mounted at /mcfs) for the native MeshCore port.
#pragma once
#include <Arduino.h>
#include <stdio.h>
#include <dirent.h>

#define FILE_READ  "r"
#define FILE_WRITE "w"

namespace fs {

class File : public Stream {
  FILE* _f = nullptr;
  DIR* _d = nullptr;
  char _path[96] = {0};
  char _name[64] = {0};
  bool _dir = false;
public:
  File() {}
  File(FILE* f, const char* path);
  File(DIR* d, const char* path);
  File(const File&) = default;
  File& operator=(const File&) = default;
  operator bool() const { return _f != nullptr || _d != nullptr; }
  size_t write(uint8_t b) override { return _f ? fwrite(&b, 1, 1, _f) : 0; }
  size_t write(const uint8_t* b, size_t n) override { return _f ? fwrite(b, 1, n, _f) : 0; }
  using Print::write;
  int available() override;
  int read() override { if (!_f) return -1; int c = fgetc(_f); return c == EOF ? -1 : c; }
  int peek() override { if (!_f) return -1; int c = fgetc(_f); if (c != EOF) ungetc(c, _f); return c == EOF ? -1 : c; }
  size_t read(uint8_t* b, size_t n) { return _f ? fread(b, 1, n, _f) : 0; }
  size_t readBytes(uint8_t* b, size_t n) override { return read(b, n); }
  bool seek(uint32_t pos) { return _f && fseek(_f, (long)pos, SEEK_SET) == 0; }
  size_t position() { return _f ? (size_t)ftell(_f) : 0; }
  size_t size();
  void flush() override { if (_f) fflush(_f); }
  void close();
  const char* name() const { return _name; }
  const char* path() const { return _path; }
  bool isDirectory() const { return _dir; }
  File openNextFile();
};

class FS {
  const char* _base;
  char* full(char* out, size_t n, const char* p) const;
public:
  explicit FS(const char* base) : _base(base) {}
  bool begin(bool formatOnFail = true);
  File open(const char* path, const char* mode = "r", bool create = false);
  bool exists(const char* path);
  bool remove(const char* path);
  bool rename(const char* a, const char* b);
  bool mkdir(const char* path);
  bool rmdir(const char* path) { return remove(path); }
  bool format();
  size_t totalBytes();
  size_t usedBytes();
};

typedef FS SPIFFSFS;

}  // namespace fs

using fs::File;
