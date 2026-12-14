// Hakari wired OBD: the two hardware ports the wired link talks through.
// The board code (esp32_ports.*) drives the real UART + K-line chip and the
// ESP32's CAN controller; the stress harness (tools/stress) plugs in fake
// trucks instead. Nothing above this layer knows which one it has.
#pragma once
#include <Arduino.h>

namespace wired {

// One reply frame from one engine/trans computer: who sent it and its data bytes
// (no header, checksum or CAN framing).
struct ObdFrame {
  uint16_t src;        // CAN: 0x7E8..0x7EF. K-line: the ECU address byte (0x10 = engine)
  uint8_t  len;
  uint8_t  d[64];
};
const int MAX_FRAMES = 8;

// K-line (ISO 9141-2 / ISO 14230) through a transceiver such as the L9637D.
// The transceiver echoes every byte we send back to RX.
class KLinePort {
 public:
  virtual ~KLinePort() {}
  virtual void uartBegin(uint32_t baud) = 0;   // TX pin back to the UART, 8N1
  virtual void uartEnd() = 0;                  // TX pin to plain output, held high (idle)
  virtual void txLevel(bool high) = 0;         // bit-bang the TX pin (UART must be off)
  virtual void write(uint8_t b) = 0;
  virtual int  available() = 0;
  virtual int  read() = 0;
};

// 11-bit CAN at 500 kbit/s (ISO 15765-4).
class CanPort {
 public:
  virtual ~CanPort() {}
  virtual bool start() = 0;
  virtual void stop() = 0;
  virtual bool send(uint32_t id, const uint8_t *d, uint8_t n) = 0;
  virtual bool receive(uint32_t &id, uint8_t *d, uint8_t &n) = 0;   // false = nothing waiting
  virtual bool healthy() = 0;   // running and not error-passive / bus-off
};

}  // namespace wired
