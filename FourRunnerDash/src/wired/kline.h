// Hakari wired OBD: K-line link for 1996-2004 Toyotas (ISO 9141-2), plus the
// ISO 14230 (KWP2000) variants an ELM327 also tries. Blocking: a request takes
// ~60-150 ms, a wake-up ~2.5 s.
#pragma once
#include "obd_ports.h"

namespace wired {

enum KProto : uint8_t { KP_NONE = 0, KP_ISO9141 = 3, KP_KWP_5BAUD = 4, KP_KWP_FAST = 5 };

class KLine {
 public:
  explicit KLine(KLinePort &p) : port(p) {}
  KProto wake5Baud();       // 5-baud init, address 0x33. KP_NONE if no ECU answered
  bool   wakeFast();        // KWP2000 fast init + StartCommunication
  // Send one request (mode + PID bytes) and collect the replies. Returns the
  // number of frames (0 = no answer), or -1 if the bus failed (no echo).
  // maxReplies > 0 stops once that many frames have arrived.
  int    request(const uint8_t *data, uint8_t n, uint8_t maxReplies, ObdFrame *out, int maxOut);
  bool   alive() const;     // session open and the ECU answered within the last 4.5 s
  void   drop();            // forget the session, UART off
  KProto proto() const { return kp; }
  uint8_t kw1 = 0, kw2 = 0;

 private:
  KLinePort &port;
  KProto kp = KP_NONE;
  uint32_t lastBusMs = 0;   // last byte sent or received
  uint32_t lastEcuMs = 0;   // last time the ECU answered (the session lives on its replies)
  int  readByte(uint16_t timeoutMs);
  bool sendBytes(const uint8_t *b, uint8_t n);   // with P4 gaps; checks the echo
  void drain();
  int  splitFrames(const uint8_t *raw, int n, ObdFrame *out, int maxOut, int *usedBytes);
};

uint8_t kSum(const uint8_t *b, int n);

}  // namespace wired
