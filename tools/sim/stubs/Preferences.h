#pragma once
#include "Arduino.h"
struct Preferences {
  bool begin(const char *, bool = false) { return true; }
  String getString(const char *, const String &d = String()) { return d; }
  size_t putString(const char *, const String &) { return 0; }
  uint32_t getUInt(const char *, uint32_t d = 0) { return d; }
  size_t putUInt(const char *, uint32_t) { return 0; }
  uint8_t getUChar(const char *, uint8_t d = 0) { return d; }
  bool getBool(const char *, bool d = false) { return d; }
  size_t putBool(const char *, bool) { return 1; }
  size_t putUChar(const char *, uint8_t) { return 0; }
  size_t getBytesLength(const char *) { return 0; }
  size_t getBytes(const char *, void *, size_t) { return 0; }
  size_t putBytes(const char *, const void *, size_t) { return 0; }
  bool remove(const char *) { return true; }
  bool isKey(const char *) { return false; }      // nothing saved in the simulator
};
