// Hakari wired OBD: CAN link for 2005+ Toyotas (ISO 15765-4, 11-bit IDs, 500 kbit/s),
// with ISO-TP so multi-frame replies (21D9, long code lists) come back whole.
#pragma once
#include "obd_ports.h"

namespace wired {

class CanIsoTp {
 public:
  explicit CanIsoTp(CanPort &p) : port(p) {}
  bool begin();
  void end();
  bool running() const { return on; }
  // Single-frame request to txId (0x7DF all ECUs, 0x7E0 engine). Returns frames
  // (0 = no answer) or -1 if the bus failed (nobody acknowledged, bus-off).
  int  request(uint32_t txId, const uint8_t *data, uint8_t n, uint8_t maxReplies,
               ObdFrame *out, int maxOut, uint16_t firstMs = 100);
  long rxNoise = 0;       // frames from other IDs ignored (counted for tests)

 private:
  CanPort &port;
  bool on = false;
};

}  // namespace wired
