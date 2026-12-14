// ELM327-style interpreter for the wired link: see wired_elm.h.
#include "wired_elm.h"

namespace wired {

// ---------------------------------------------------------------------
//  The read-only allowlist. Every request that reaches the truck passes here.
// ---------------------------------------------------------------------
bool requestAllowed(uint8_t proto, uint32_t canHeader, const uint8_t *d, uint8_t n) {
  if (n == 0) return false;
  bool can = proto == PR_CAN11_500;
  if (can && canHeader != 0x7DF && canHeader != 0x7E0) return false;
  switch (d[0]) {
    case 0x01: return n == 2;                          // current data, one PID
    case 0x02: return n == 3;                          // freeze frame: PID + frame number
    case 0x03: case 0x07: return n == 1;               // stored / pending codes
    case 0x04: return n == 1;                          // clear codes (dash: two-tap confirm)
    case 0x21: return n == 2 && d[1] == 0xD9 && can && canHeader == 0x7E0;   // Toyota trans temp
    default:   return false;
  }
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// ---------------------------------------------------------------------
//  Stream side
// ---------------------------------------------------------------------
size_t WiredElm::write(uint8_t c) {
  if (c == '\r') { cmd[cmdLen] = 0; pending = true; return 1; }
  if (c == ' ' || c == '\n' || c == 0) return 1;
  if (pending) return 1;                               // ignore typing until the command ran
  if (cmdLen < sizeof(cmd) - 1) cmd[cmdLen++] = (char)toupper(c);
  else cmdOverflow = true;
  return 1;
}

int WiredElm::available() {
  if (pending) {                                       // runs the command (blocking: bus I/O)
    pending = false;
    outLen = outPos = 0;
    execute();
    cmdLen = 0; cmdOverflow = false;
  }
  return outLen - outPos;
}

int WiredElm::read() { return outPos < outLen ? (uint8_t)out[outPos++] : -1; }
int WiredElm::peek() { return outPos < outLen ? (uint8_t)out[outPos] : -1; }

void WiredElm::emit(const char *s) {
  while (*s && outLen < sizeof(out) - 4) out[outLen++] = *s++;
}

void WiredElm::emitHex(const uint8_t *b, int n) {
  static const char H[] = "0123456789ABCDEF";
  for (int i = 0; i < n && outLen < sizeof(out) - 8; i++) {
    if (spaces && i) out[outLen++] = ' ';
    out[outLen++] = H[b[i] >> 4];
    out[outLen++] = H[b[i] & 15];
  }
}

void WiredElm::execute() {
  if (echo) { emit(cmd); emit("\r"); }
  if (cmdOverflow || cmdLen == 0) emit("?\r");
  else if (cmd[0] == 'A' && cmd[1] == 'T') at(cmd + 2);
  else obd(cmd);
  out[outLen++] = '\r';                               // emit() keeps 4 bytes free: the prompt always fits
  out[outLen++] = '>';
}

void WiredElm::resetSettings() {
  echo = true; spaces = true; headers = false; canHeader = 0x7DF;
}

void WiredElm::close() {
  kline.drop();
  can.end();
  active = PR_NONE;
}

// ---------------------------------------------------------------------
//  AT commands: adapter settings. None of them reaches the truck.
// ---------------------------------------------------------------------
void WiredElm::at(const char *a) {
  auto is = [&](const char *s) { return strcmp(a, s) == 0; };
  auto starts = [&](const char *s) { return strncmp(a, s, strlen(s)) == 0; };
  if (is("Z") || is("WS")) { resetSettings(); close(); setting = 0; emit("\rHakari wired v1\r"); return; }
  if (is("I"))  { emit("Hakari wired v1\r"); return; }
  if (is("@1")) { emit("Hakari wired OBD\r"); return; }
  if (is("D"))  { resetSettings(); emit("OK\r"); return; }
  if (is("E0") || is("E1")) { echo = a[1] == '1'; emit("OK\r"); return; }
  if (is("S0") || is("S1")) { spaces = a[1] == '1'; emit("OK\r"); return; }
  if (is("H0") || is("H1")) { headers = a[1] == '1'; emit("OK\r"); return; }
  if (is("L0") || is("L1") || is("AL") || is("NL") || is("M0") || is("CAF1") ||
      starts("ST") || starts("AT")) { emit("OK\r"); return; }
  if (is("PC")) { close(); emit("OK\r"); return; }
  if (starts("SP") || starts("TP")) {
    const char *p = a + 2;
    if (*p == 'A') p++;
    int v = hexVal(*p);
    if (p[0] == 0 || p[1] != 0 || !(v == 0 || v == PR_ISO9141 || v == PR_KWP_5BAUD || v == PR_KWP_FAST || v == PR_CAN11_500)) { emit("?\r"); return; }
    setting = (uint8_t)v;
    close();
    emit("OK\r");
    return;
  }
  if (is("DPN")) {
    char b[4]; int k = 0;
    if (setting == 0) b[k++] = 'A';
    b[k++] = "0123456789ABC"[active ? active : setting];
    b[k++] = '\r'; b[k] = 0;
    emit(b);
    return;
  }
  if (is("DP")) {
    const char *d = active == PR_ISO9141 ? "ISO 9141-2" : active == PR_KWP_5BAUD ? "ISO 14230-4 (KWP 5BAUD)" :
                    active == PR_KWP_FAST ? "ISO 14230-4 (KWP FAST)" : active == PR_CAN11_500 ? "ISO 15765-4 (CAN 11/500)" : "AUTO";
    if (setting == 0 && active) emit("AUTO, ");
    emit(d); emit("\r");
    return;
  }
  if (is("RV")) {
    float v = vbatFn ? vbatFn() : NAN;
    if (!(v >= 0 && v < 40)) { emit("?\r"); return; }
    char b[12]; snprintf(b, sizeof b, "%.1fV\r", v);
    emit(b);
    return;
  }
  if (starts("SH")) {
    // Only the headers the dash uses: 7DF (all ECUs), 7E0 (engine) on CAN, and the
    // standard K-line headers. Anything else could address other modules.
    const char *h = a + 2;
    if (strcmp(h, "7DF") == 0 || strcmp(h, "7E0") == 0) { canHeader = (uint32_t)strtol(h, nullptr, 16); emit("OK\r"); return; }
    if (strcmp(h, "686AF1") == 0 || strcmp(h, "C133F1") == 0) { emit("OK\r"); return; }
    emit("?\r");
    return;
  }
  emit("?\r");
}

// ---------------------------------------------------------------------
//  OBD requests
// ---------------------------------------------------------------------
bool WiredElm::openKLine(uint8_t proto) {
  can.end();
  if (proto == PR_KWP_FAST) return kline.wakeFast();
  KProto k = kline.wake5Baud();
  if (k == KP_NONE) return false;
  if (proto != 0 && (uint8_t)k != proto) { kline.drop(); return false; }
  return true;
}

bool WiredElm::tryProto(uint8_t p) {
  static const uint8_t q[2] = { 0x01, 0x00 };
  if (p == PR_CAN11_500) {
    kline.drop();
    if (can.request(0x7DF, q, 2, 0, frames, MAX_FRAMES, 150) > 0) { active = PR_CAN11_500; return true; }
    can.end();
    return false;
  }
  if (p == PR_ISO9141 || p == PR_KWP_5BAUD) {
    if (!openKLine(setting)) return false;            // auto: either answer to the 5-baud wake-up
    active = (uint8_t)kline.proto();
    return true;
  }
  if (p == PR_KWP_FAST && openKLine(PR_KWP_FAST)) { active = PR_KWP_FAST; return true; }
  return false;
}

// Auto search, in the order an ELM327 effectively ends up with for Toyotas:
// CAN first (a 2005+ truck answers in ~50 ms; on a K-line truck pins 6/14 are
// empty and nobody acknowledges), then the 5-baud wake-up, then KWP fast init.
// The protocol found last is tried first. Once found it's kept until a reset
// (ATZ, ATSP, ATPC): a silent truck (key off) gets NO DATA, not a new search.
bool WiredElm::search() {
  active = PR_NONE;
  if (setting) return tryProto(setting);
  if (lastFound && tryProto(lastFound)) return true;
  static const uint8_t order[3] = { PR_CAN11_500, PR_ISO9141, PR_KWP_FAST };
  for (uint8_t p : order) {
    bool same = p == lastFound || (p == PR_ISO9141 && lastFound == PR_KWP_5BAUD);
    if (!same && tryProto(p)) return true;
  }
  return false;
}

int WiredElm::busRequest(const uint8_t *d, uint8_t n, uint8_t maxReplies) {
  busRequests++;
  bool backToBack = millis() - lastReqMs < 250;      // polling: next request right after the last ended
  if (active == PR_CAN11_500) return can.request(canHeader, d, n, maxReplies, frames, MAX_FRAMES);
  struct Stamp { uint32_t &t; ~Stamp() { t = millis(); } } stamp{ lastReqMs };
  if (!kline.alive()) {                                // the ECU dropped the session: wake it again
    // A wake-up blocks ~2.3 s when nobody answers (key off, ECU fault). After a
    // failed one, back-to-back polling fails fast for 5 s so the screen and touch
    // stay responsive. A request on its own (a key-off probe, a tap) always tries.
    if (backToBack && (int32_t)(millis() - nextWakeMs) < 0) return -1;
    if (!openKLine(active)) { nextWakeMs = millis() + 5000; return -1; }
  }
  return kline.request(d, n, maxReplies, frames, MAX_FRAMES);
}

void WiredElm::obd(const char *h) {
  uint8_t d[8]; uint8_t n = 0;
  int len = (int)strlen(h);
  for (int i = 0; i < len; i++) if (hexVal(h[i]) < 0) { emit("?\r"); return; }
  uint8_t maxReplies = 0;
  if (len & 1) { maxReplies = (uint8_t)hexVal(h[len - 1]); len--; }   // "010C1": 1 = expected replies
  if (len < 2 || len > 14) { emit("?\r"); return; }
  for (int i = 0; i < len; i += 2) d[n++] = (uint8_t)(hexVal(h[i]) << 4 | hexVal(h[i + 1]));

  // Allowlist before touching the bus. The protocol isn't known before the first
  // search, so check as if CAN with the current header, then again once known.
  bool okAny = requestAllowed(PR_CAN11_500, canHeader, d, n) || requestAllowed(PR_ISO9141, 0x7DF, d, n);
  if (!okAny) { blocked++; emit("?\r"); return; }

  if (active == PR_NONE) {
    if (!search()) {
      emit("UNABLE TO CONNECT\r");
      return;
    }
    lastFound = active;
  }
  if (!requestAllowed(active, canHeader, d, n)) { blocked++; emit("?\r"); return; }

  int nf = busRequest(d, n, maxReplies);
  if (nf < 0) {
    // Bus failed: the K-line wake-up got no answer, or nobody acknowledged on CAN
    // (key off). The protocol is kept; the next request tries again.
    emit(active == PR_CAN11_500 ? "CAN ERROR\r" : "BUS INIT: ...ERROR\r");
    return;
  }
  if (nf == 0) { emit("NO DATA\r"); return; }
  for (int i = 0; i < nf; i++) {
    const ObdFrame &f = frames[i];
    if (active == PR_CAN11_500 && f.len > 7) {
      // ELM327 multi-frame layout: byte count, then "0:" 6 bytes, "1:" 7 bytes...
      char b[8]; snprintf(b, sizeof b, "%03X\r", f.len);
      emit(b);
      int pos = 0;
      for (int k = 0; pos < f.len; k++) {
        char m[4]; snprintf(m, sizeof m, "%X:", k & 15);
        emit(m);
        if (spaces) emit(" ");
        int take = k == 0 ? 6 : 7; if (take > f.len - pos) take = f.len - pos;
        emitHex(f.d + pos, take); pos += take;
        emit("\r");
      }
      continue;
    }
    if (headers) {
      uint8_t hb[4]; int hn = 0;
      if (active == PR_CAN11_500) {
        char b[6]; snprintf(b, sizeof b, spaces ? "%03X " : "%03X", f.src); emit(b);
        hb[hn++] = f.len;
      } else { hb[hn++] = 0x48; hb[hn++] = 0x6B; hb[hn++] = (uint8_t)f.src; }
      emitHex(hb, hn);
      if (spaces) emit(" ");
    }
    emitHex(f.d, f.len);
    emit("\r");
  }
}

}  // namespace wired
