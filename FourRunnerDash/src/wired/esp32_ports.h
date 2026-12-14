// Hakari wired OBD: the board's real ports. A UART + K-line transceiver
// (L9637D class) and the ESP32's built-in CAN controller (TWAI) + a 3.3 V CAN
// transceiver (SN65HVD230 / TJA1051 class). Header-only: the sketch includes it only
// in wired builds, so the Bluetooth build never links the CAN driver. Not built for
// the stress harness.
#pragma once
#ifndef HAKARI_HOST
#include "obd_ports.h"
#include <HardwareSerial.h>
#include "driver/twai.h"

namespace wired {

class Esp32KLinePort : public KLinePort {
 public:
  Esp32KLinePort(HardwareSerial &s, int rxPin, int txPin) : ser(s), rx(rxPin), tx(txPin) {}
  void uartBegin(uint32_t baud) override;
  void uartEnd() override;
  void txLevel(bool high) override;
  void write(uint8_t b) override { if (on) ser.write(b); }
  int  available() override { return on ? ser.available() : 0; }
  int  read() override { return on ? ser.read() : -1; }
 private:
  HardwareSerial &ser;
  int rx, tx;
  bool on = false;
};

class Esp32CanPort : public CanPort {
 public:
  Esp32CanPort(int txPin, int rxPin) : tx(txPin), rx(rxPin) {}
  bool start() override;
  void stop() override;
  bool send(uint32_t id, const uint8_t *d, uint8_t n) override;
  bool receive(uint32_t &id, uint8_t *d, uint8_t &n) override;
  bool healthy() override;
 private:
  int tx, rx;
  bool on = false;
};

// ---- implementation ----


inline void Esp32KLinePort::uartBegin(uint32_t baud) {
  if (on) ser.end();
  ser.begin(baud, SERIAL_8N1, rx, tx);
  on = true;
}

inline void Esp32KLinePort::uartEnd() {
  if (on) { ser.flush(); ser.end(); }
  on = false;
  digitalWrite(tx, HIGH);   // latch high first: no low glitch on the K-line when the pin turns output
  pinMode(tx, OUTPUT);
  digitalWrite(tx, HIGH);   // K-line idle is high (recessive)
}

inline void Esp32KLinePort::txLevel(bool high) {
  if (on) uartEnd();
  digitalWrite(tx, high ? HIGH : LOW);
}

inline bool Esp32CanPort::start() {
  if (on) return true;
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)tx, (gpio_num_t)rx, TWAI_MODE_NORMAL);
  g.rx_queue_len = 32;      // a 21D9 reply is 3 frames, plus other ECUs and bus traffic
  g.tx_queue_len = 4;
  twai_timing_config_t t = TWAI_TIMING_CONFIG_500KBITS();
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&g, &t, &f) != ESP_OK) return false;
  if (twai_start() != ESP_OK) { twai_driver_uninstall(); return false; }
  on = true;
  return true;
}

inline void Esp32CanPort::stop() {
  if (!on) return;
  twai_stop();              // also drops a frame nobody acknowledged
  twai_driver_uninstall();
  on = false;
}

inline bool Esp32CanPort::send(uint32_t id, const uint8_t *d, uint8_t n) {
  if (!on || n > 8) return false;
  twai_message_t m = {};
  m.identifier = id;
  m.data_length_code = n;
  memcpy(m.data, d, n);
  return twai_transmit(&m, pdMS_TO_TICKS(20)) == ESP_OK;
}

inline bool Esp32CanPort::receive(uint32_t &id, uint8_t *d, uint8_t &n) {
  if (!on) return false;
  twai_message_t m;
  while (twai_receive(&m, 0) == ESP_OK) {
    if (m.extd || m.rtr) continue;    // 29-bit or remote frames: not OBD replies here
    id = m.identifier;
    n = m.data_length_code > 8 ? 8 : m.data_length_code;
    memcpy(d, m.data, n);
    return true;
  }
  return false;
}

inline bool Esp32CanPort::healthy() {
  if (!on) return false;
  twai_status_info_t s;
  if (twai_get_status_info(&s) != ESP_OK) return false;
  return s.state == TWAI_STATE_RUNNING && s.tx_error_counter < 128;
}

}  // namespace wired
#endif
