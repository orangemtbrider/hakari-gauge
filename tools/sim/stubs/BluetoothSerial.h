#pragma once
#include "Arduino.h"
struct BTAddress {
  BTAddress() {}
  BTAddress(const String &) {}
  String toString(bool = false) const { return String("00:00:00:00:00:00"); }
};
struct BTAdvertisedDevice {
  BTAddress getAddress() { return BTAddress(); }
  bool haveName() { return false; }
  std::string getName() { return ""; }
};
struct BTScanResults { int getCount() { return 0; } BTAdvertisedDevice *getDevice(int) { return nullptr; } };
struct BluetoothSerial : public Stream {
  bool begin(const char *, bool = false) { return true; }
  bool setPin(const char *, int = 0) { return true; }
  bool connect(const char *) { return false; }
  bool connect(uint8_t *) { return false; }
  bool connect(const BTAddress &) { return false; }
  bool connected() { return false; }
  bool disconnect() { return true; }
  BTScanResults *getScanResults() { return nullptr; }
  size_t write(uint8_t) override { return 1; }
  int available() override { return 0; }
  int read() override { return -1; }
};
