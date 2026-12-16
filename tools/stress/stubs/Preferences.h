// Stress-harness flash storage (NVS): an in-memory key store that counts every
// write per key, so the harness can estimate flash wear, and that can be loaded
// with missing, wrong-type or nonsense values to test start-up.
#pragma once
#include "Arduino.h"
#include <map>
#include <string>
#include <vector>

struct NvsItem { char type; std::vector<uint8_t> data; };   // type: U=u32 C=u8 B=bool S=string Y=bytes
struct NvsStore {
  std::map<std::string, NvsItem> items;
  std::map<std::string, long> writes, changedWrites;
  // Power cut in the middle of the next byte-record write: only the first tearKeep bytes
  // are new, the rest are what the slot held before (or zeros). Same length, so it still
  // looks like a whole record. -1 = off.
  long tearKeep = -1;
  std::string lastTorn;
  void put(const char *k, char t, const void *d, size_t n) {
    std::vector<uint8_t> v((const uint8_t *)d, (const uint8_t *)d + n);
    if (tearKeep >= 0 && t == 'Y') {
      auto o = items.find(k);
      for (size_t i = (size_t)tearKeep; i < n; i++) v[i] = (o != items.end() && i < o->second.data.size()) ? o->second.data[i] : 0;
      tearKeep = -1; lastTorn = k;
    }
    writes[k]++;
    auto it = items.find(k);
    if (it == items.end() || it->second.type != t || it->second.data != v) changedWrites[k]++;
    items[k] = { t, v };
  }
  const NvsItem *get(const char *k, char t) {
    auto it = items.find(k);
    return (it == items.end() || it->second.type != t) ? nullptr : &it->second;   // wrong type = missing, like NVS
  }
};
extern NvsStore nvs;

struct Preferences {
  bool begin(const char *, bool = false) { return true; }
  String getString(const char *k, const String &d = String()) {
    const NvsItem *i = nvs.get(k, 'S');
    return i ? String(std::string(i->data.begin(), i->data.end())) : d;
  }
  size_t putString(const char *k, const String &v) { nvs.put(k, 'S', v.c_str(), v.length()); return v.length(); }
  uint32_t getUInt(const char *k, uint32_t d = 0) {
    const NvsItem *i = nvs.get(k, 'U'); uint32_t v = d;
    if (i && i->data.size() == 4) memcpy(&v, i->data.data(), 4);
    return v;
  }
  size_t putUInt(const char *k, uint32_t v) { nvs.put(k, 'U', &v, 4); return 4; }
  uint8_t getUChar(const char *k, uint8_t d = 0) { const NvsItem *i = nvs.get(k, 'C'); return (i && i->data.size() == 1) ? i->data[0] : d; }
  size_t putUChar(const char *k, uint8_t v) { nvs.put(k, 'C', &v, 1); return 1; }
  bool getBool(const char *k, bool d = false) { const NvsItem *i = nvs.get(k, 'B'); return (i && i->data.size() == 1) ? i->data[0] != 0 : d; }
  size_t putBool(const char *k, bool v) { uint8_t b = v; nvs.put(k, 'B', &b, 1); return 1; }
  size_t getBytesLength(const char *k) { const NvsItem *i = nvs.get(k, 'Y'); return i ? i->data.size() : 0; }
  size_t getBytes(const char *k, void *buf, size_t n) {
    const NvsItem *i = nvs.get(k, 'Y');
    if (!i || i->data.size() > n) return 0;
    memcpy(buf, i->data.data(), i->data.size());
    return i->data.size();
  }
  size_t putBytes(const char *k, const void *d, size_t n) { nvs.put(k, 'Y', d, n); return n; }
  bool remove(const char *k) { nvs.writes[k]++; return nvs.items.erase(k) > 0; }
  bool isKey(const char *k) { return nvs.items.count(k) > 0; }
};
