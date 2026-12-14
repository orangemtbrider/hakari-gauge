// CAN + ISO-TP: see can_isotp.h.
#include "can_isotp.h"

namespace wired {

static const uint8_t  PAD         = 0x00;   // unused bytes of an 8-byte frame
static const uint16_t MORE_MS     = 50;     // after a complete reply, wait this long for other ECUs (P2 max)
static const uint16_t CF_MS       = 150;    // between consecutive frames (N_Cr is 1 s; ECUs send in ~1 ms)
static const uint32_t PENDING_MS  = 5000;   // after 7F xx 78 (response pending)
static const uint32_t REPLY_CAP_MS = 6000;  // never wait longer than this for one request (busy bus)

bool CanIsoTp::begin() {
  if (on) return true;
  on = port.start();
  return on;
}

void CanIsoTp::end() {
  if (on) port.stop();
  on = false;
}

namespace {
struct Rx {            // one ECU's reply being put together
  uint32_t id = 0;
  uint16_t want = 0, got = 0;
  uint8_t  sn = 1;
  bool     active = false, done = false, pending = false;
  uint8_t  d[64];
};
}

int CanIsoTp::request(uint32_t txId, const uint8_t *data, uint8_t n, uint8_t maxReplies,
                      ObdFrame *out, int maxOut, uint16_t firstMs) {
  if (n == 0 || n > 7) return -1;
  if (on && !port.healthy()) { end(); }                 // error-passive or bus-off: restart the controller
  if (!begin()) return -1;
  uint32_t id; uint8_t buf[8], len;
  while (port.receive(id, buf, len)) {}                 // drop anything left over
  uint8_t f[8]; memset(f, PAD, 8);
  f[0] = n; memcpy(f + 1, data, n);
  if (!port.send(txId, f, 8)) return -1;

  Rx rx[MAX_FRAMES];
  int nf = 0;
  // Multi-frame replies only come to code lists and Toyota's 21 xx. Flow control is
  // sent only then, and only to the ECU addressed (7E8 for 7E0), never to an
  // answer meant for another tester on the bus.
  bool multiOk = data[0] == 0x03 || data[0] == 0x07 || data[0] == 0x21;
  uint32_t sentMs = millis();
  uint32_t deadline = sentMs + firstMs;
  while ((int32_t)(millis() - deadline) < 0 && millis() - sentMs < REPLY_CAP_MS) {
    if (!port.receive(id, buf, len)) {
      if (!port.healthy()) break;                        // nobody acknowledged our frame
      delay(1);
      continue;
    }
    if (id < 0x7E8 || id > 0x7EF || len < 1) { rxNoise++; continue; }
    Rx *r = nullptr;
    for (auto &x : rx) if (x.active && x.id == id) { r = &x; break; }
    uint8_t pci = buf[0] >> 4;
    if (pci == 0) {                                      // single frame
      uint8_t sl = buf[0] & 0x0F;
      if (sl == 0 || sl > 7 || sl > len - 1) continue;
      if (sl >= 3 && buf[1] == 0x7F && buf[3] == 0x78) {
        if (!r) { for (auto &x : rx) if (!x.active) { r = &x; break; } }
        if (r) { *r = Rx(); r->active = true; r->pending = true; r->id = id; }
        deadline = millis() + PENDING_MS;
        continue;
      }
      if (!r) { for (auto &x : rx) if (!x.active) { r = &x; break; } }
      if (!r) continue;
      *r = Rx(); r->active = true; r->done = true; r->id = id;
      r->want = r->got = sl; memcpy(r->d, buf + 1, sl);
    } else if (pci == 1) {                               // first frame: ask for the rest
      uint16_t tl = ((buf[0] & 0x0F) << 8) | buf[1];
      if (tl < 8 || len < 8 || !multiOk || (txId != 0x7DF && id != txId + 8)) continue;
      if (!r) { for (auto &x : rx) if (!x.active) { r = &x; break; } }
      if (!r) continue;
      *r = Rx(); r->active = true; r->id = id;
      r->want = tl > sizeof(r->d) ? sizeof(r->d) : tl;
      memcpy(r->d, buf + 2, 6); r->got = 6; r->sn = 1;
      uint8_t fc[8]; memset(fc, PAD, 8); fc[0] = 0x30;  // continue, no block limit, no gap
      if (!port.send(id - 8, fc, 8)) break;
      deadline = millis() + CF_MS;
    } else if (pci == 2) {                               // consecutive frame
      if (!r || r->pending) continue;
      if (r->done) continue;                             // past what we keep (64 bytes): ignore the rest
      if ((buf[0] & 0x0F) != (r->sn & 0x0F)) { r->active = false; continue; }   // out of order: drop it
      uint16_t take = r->want - r->got; if (take > 7) take = 7; if (take > len - 1) take = len - 1;
      memcpy(r->d + r->got, buf + 1, take); r->got += take; r->sn++;
      if (r->got >= r->want) r->done = true;
      deadline = millis() + CF_MS;
    } else continue;                                     // flow control from someone else
    // A reply just finished? Count them and decide how much longer to wait
    int done = 0; bool partial = false;
    for (auto &x : rx) { if (x.active && x.done) done++; if (x.active && !x.done) partial = true; }   // pending counts as partial
    if (maxReplies && done >= maxReplies && !partial) break;
    if (!partial) deadline = millis() + MORE_MS;      // an ECU still pending keeps its 5 s
  }
  for (auto &x : rx) {
    if (!x.active || !x.done || nf >= maxOut) continue;
    out[nf].src = (uint16_t)x.id;
    out[nf].len = (uint8_t)x.got;
    memcpy(out[nf].d, x.d, x.got);
    nf++;
  }
  if (nf == 0 && !port.healthy()) return -1;
  return nf;
}

}  // namespace wired
