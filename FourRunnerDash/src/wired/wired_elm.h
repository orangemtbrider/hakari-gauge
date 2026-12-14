// Hakari wired OBD: an ELM327-style command interpreter in front of the K-line
// and CAN links, so the dash's existing ELMduino code works unchanged. The dash
// writes "010C1\r" and reads "410C1AF8\r\r>" exactly as it does over Bluetooth;
// here the reply comes from our own K-line or CAN driver instead of an adapter.
//
// Read-only by design: requestAllowed() is the only way onto the bus, and it
// passes mode 01/02 reads, code reads (03, 07), clear codes (04, which the dash
// sends only after its two-tap confirm) and Toyota's 21 D9 trans temp request
// on CAN to the engine ECU. Anything else answers "?" and never leaves the board.
#pragma once
#include "obd_ports.h"
#include "kline.h"
#include "can_isotp.h"

namespace wired {

// Protocol numbers as ELM327 ATDPN reports them
enum Proto : uint8_t { PR_NONE = 0, PR_ISO9141 = 3, PR_KWP_5BAUD = 4, PR_KWP_FAST = 5, PR_CAN11_500 = 6 };

bool requestAllowed(uint8_t proto, uint32_t canHeader, const uint8_t *d, uint8_t n);

class WiredElm : public Stream {
 public:
  typedef float (*VbatFn)();          // battery volts at the OBD port, NAN = not measured
  WiredElm(KLinePort &k, CanPort &c, VbatFn vbat = nullptr) : kline(k), can(c), vbatFn(vbat) {}

  // Stream: commands in, ELM-format text out
  size_t write(uint8_t c) override;
  int available() override;
  int read() override;
  int peek() override;
  void flush() override {}
  using Print::write;

  uint8_t protocol() const { return active; }
  void    close();                    // drop the bus session (key off, error)
  long blocked = 0;                   // requests refused by the allowlist
  long busRequests = 0;               // requests that went out on the bus

 private:
  KLine kline;
  CanIsoTp can;
  VbatFn vbatFn;
  char cmd[48]; uint8_t cmdLen = 0; bool cmdOverflow = false;
  bool pending = false;
  char out[640]; uint16_t outLen = 0, outPos = 0;
  bool echo = true, spaces = true, headers = false;
  uint8_t setting = 0;                // ATSP: 0 = auto, else a fixed protocol
  uint8_t active = PR_NONE;           // protocol in use, PR_NONE = search on the next request
  uint8_t lastFound = PR_NONE;        // a truck never changes protocol: tried first after a reset
  uint32_t nextWakeMs = 0;           // K-line: no new wake-up before this after one failed
  uint32_t lastReqMs = 0;            // when the previous K-line request ended
  uint32_t canHeader = 0x7DF;
  ObdFrame frames[MAX_FRAMES];

  WiredElm(const WiredElm &) = delete;
  void execute();
  void emit(const char *s);
  void emitHex(const uint8_t *b, int n);
  void at(const char *a);
  void obd(const char *h);
  void resetSettings();
  bool search();
  bool tryProto(uint8_t p);
  bool openKLine(uint8_t proto);
  int  busRequest(const uint8_t *d, uint8_t n, uint8_t maxReplies);
};

}  // namespace wired
