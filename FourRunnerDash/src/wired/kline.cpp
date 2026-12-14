// K-line link: see kline.h. Timings from ISO 9141-2 / ISO 14230-2.
#include "kline.h"

namespace wired {

static const uint16_t W5_IDLE_MS   = 300;   // bus idle before a wake-up
static const uint16_t BIT_5BAUD_MS = 200;   // one bit at 5 baud
static const uint16_t SYNC_WAIT_MS = 600;   // stop bit (200) + W1 max (300) + margin
static const uint16_t KW_WAIT_MS   = 40;    // W2/W3 max 20 ms, with margin
static const uint16_t W4_MS        = 30;    // 25-50 ms before ~KW2
static const uint16_t INV_WAIT_MS  = 100;   // ECU's ~address within W4 max 50 ms
static const uint16_t P3_MIN_MS    = 55;    // between the last reply byte and a new request
static const uint16_t P4_MS        = 5;     // between our request bytes
static const uint16_t ECHO_MS      = 10;    // a byte's echo (~1 ms on the wire)
static const uint16_t FIRST_MS     = 150;   // first reply byte (P2 max 50 ms, margin for slow ECUs)
static const uint16_t P1_END_MS    = 25;    // longer than P1 max (20 ms): a gap this long ends a frame
static const uint16_t SILENCE_MS   = 60;    // no other ECU after this (P2 max 50 ms)
static const uint32_t PENDING_MS   = 5000;  // after a "response pending" (7F xx 78)
static const uint32_t SESSION_MS   = 4500;  // ECUs drop the session after 5 s idle
static const uint32_t REPLY_CAP_MS = 6000;  // never wait longer than this for one request (noise, a busy line)

uint8_t kSum(const uint8_t *b, int n) { uint8_t s = 0; for (int i = 0; i < n; i++) s += b[i]; return s; }

int KLine::readByte(uint16_t timeoutMs) {
  uint32_t t0 = millis();
  while (!port.available()) {
    if (millis() - t0 >= timeoutMs) return -1;
    delay(1);
  }
  return port.read();
}

void KLine::drain() { while (port.available()) port.read(); }

bool KLine::sendBytes(const uint8_t *b, uint8_t n) {
  for (uint8_t i = 0; i < n; i++) {
    port.write(b[i]);
    int e = readByte(ECHO_MS);
    if (e != b[i]) return false;     // no echo or a collision: the bus isn't ours
    lastBusMs = millis();
    if (i + 1 < n) delay(P4_MS);
  }
  return true;
}

void KLine::drop() { kp = KP_NONE; port.uartEnd(); }

bool KLine::alive() const { return kp != KP_NONE && millis() - lastEcuMs < SESSION_MS; }

KProto KLine::wake5Baud() {
  kp = KP_NONE;
  port.uartEnd();
  port.txLevel(true);
  delay(W5_IDLE_MS);
  const uint8_t addr = 0x33;
  port.txLevel(false);                                  // start bit
  delay(BIT_5BAUD_MS);
  for (int i = 0; i < 8; i++) { port.txLevel((addr >> i) & 1); delay(BIT_5BAUD_MS); }
  port.txLevel(true);                                   // stop bit: UART on now, it idles high
  port.uartBegin(10400);
  drain();
  if (readByte(SYNC_WAIT_MS) != 0x55) { port.uartEnd(); return KP_NONE; }
  int k1 = readByte(KW_WAIT_MS), k2 = readByte(KW_WAIT_MS);
  if (k1 < 0 || k2 < 0) { port.uartEnd(); return KP_NONE; }
  delay(W4_MS);
  uint8_t inv = (uint8_t)~k2;
  if (!sendBytes(&inv, 1)) { port.uartEnd(); return KP_NONE; }
  if (readByte(INV_WAIT_MS) != (uint8_t)~addr) { port.uartEnd(); return KP_NONE; }
  kw1 = (uint8_t)k1; kw2 = (uint8_t)k2;
  lastBusMs = lastEcuMs = millis();
  // 08 08 and 94 94 are ISO 9141-2; 8F xx is ISO 14230 with a 5-baud wake-up
  kp = ((kw1 & 0x7F) == 0x08 && (kw2 & 0x7F) == 0x08) || (kw1 == 0x94 && kw2 == 0x94) ? KP_ISO9141 : KP_KWP_5BAUD;
  delay(P3_MIN_MS);
  return kp;
}

bool KLine::wakeFast() {
  kp = KP_NONE;
  port.uartEnd();
  port.txLevel(true);
  delay(W5_IDLE_MS);
  port.txLevel(false); delay(25);                       // TiniL
  port.txLevel(true);  delay(25);                       // TWuP - TiniL
  port.uartBegin(10400);
  drain();
  kp = KP_KWP_FAST;                                     // request() frames it as KWP
  const uint8_t start[1] = { 0x81 };                    // StartCommunication
  ObdFrame f[2];
  lastBusMs = 0;
  int n = request(start, 1, 1, f, 2);
  if (n > 0 && f[0].len >= 1 && f[0].d[0] == 0xC1) { lastEcuMs = millis(); return true; }
  kp = KP_NONE;
  port.uartEnd();
  return false;
}

// Split raw reply bytes into frames. ISO 9141-2: 48 6B <src> data.. <sum>, the length
// isn't sent, so a frame ends at the first byte that equals the running checksum
// and is followed by the end of the bytes or the next 48 6B. KWP: the format byte
// carries the length.
int KLine::splitFrames(const uint8_t *raw, int n, ObdFrame *out, int maxOut, int *usedBytes) {
  int i = 0, nf = 0;
  while (i < n && nf < maxOut) {
    int end = -1, hdr = 3;
    if (kp == KP_ISO9141) {
      if (n - i < 5 || raw[i] != 0x48 || raw[i + 1] != 0x6B) { i++; continue; }   // resync on junk
      for (int j = i + 4; j < n; j++) {
        if (kSum(raw + i, j - i) == raw[j] && (j + 1 == n || (j + 2 < n && raw[j + 1] == 0x48 && raw[j + 2] == 0x6B))) { end = j; break; }
      }
      if (end < 0) {                                    // junk after the frame: first checksum match
        for (int j = i + 4; j < n && j - i <= 11; j++) if (kSum(raw + i, j - i) == raw[j]) { end = j; break; }
      }
    } else {
      uint8_t fmt = raw[i];
      if ((fmt & 0xC0) != 0x80 && (fmt & 0xC0) != 0xC0) { i++; continue; }
      int len = fmt & 0x3F;
      if (len == 0) { if (n - i < 4) break; len = raw[i + 3]; hdr = 4; }
      int j = i + hdr + len;
      if (len == 0 || j >= n) break;
      if (kSum(raw + i, j - i) != raw[j]) { i++; continue; }
      end = j;
    }
    if (end < 0) break;
    int dl = end - i - hdr;
    if (dl < 1) { i = end + 1; continue; }
    out[nf].src = raw[i + 2];
    out[nf].len = (uint8_t)(dl > (int)sizeof(out[nf].d) ? sizeof(out[nf].d) : dl);
    memcpy(out[nf].d, raw + i + hdr, out[nf].len);
    nf++;
    i = end + 1;
  }
  if (usedBytes) *usedBytes = i;
  return nf;
}

int KLine::request(const uint8_t *data, uint8_t n, uint8_t maxReplies, ObdFrame *out, int maxOut) {
  if (kp == KP_NONE || n == 0 || n > 7) return -1;
  while (millis() - lastBusMs < P3_MIN_MS) delay(1);
  uint8_t msg[12]; int m = 0;
  if (kp == KP_ISO9141) { msg[m++] = 0x68; msg[m++] = 0x6A; msg[m++] = 0xF1; }
  else                  { msg[m++] = 0xC0 | n; msg[m++] = 0x33; msg[m++] = 0xF1; }
  memcpy(msg + m, data, n); m += n;
  msg[m] = kSum(msg, m); m++;
  drain();                                              // a late reply to the last request
  if (!sendBytes(msg, (uint8_t)m)) return -1;

  uint8_t raw[256]; int rn = 0;
  int nf = 0, used = 0;
  uint32_t sentMs = millis();
  uint32_t deadline = sentMs + FIRST_MS;
  uint32_t lastRx = 0;
  bool any = false;
  while (true) {
    if (port.available()) {
      int b = port.read();
      if (b < 0) continue;
      if (rn < (int)sizeof(raw)) raw[rn++] = (uint8_t)b;
      lastRx = millis(); any = true;
      continue;
    }
    uint32_t now = millis();
    if (now - sentMs >= REPLY_CAP_MS) break;          // keep what has arrived
    if (!any) { if ((int32_t)(now - deadline) >= 0) break; delay(1); continue; }
    uint32_t gap = now - lastRx;
    if (gap >= P1_END_MS) {
      // Frames so far; drop "response pending" (7F xx 78) and keep waiting for the real one
      ObdFrame tmp[MAX_FRAMES];
      int k = splitFrames(raw, rn, tmp, MAX_FRAMES, &used);
      nf = 0;
      uint16_t pendSrc[MAX_FRAMES]; int np = 0;          // ECUs that said "pending" and haven't answered yet
      for (int i = 0; i < k; i++) {
        bool p = tmp[i].len >= 3 && tmp[i].d[0] == 0x7F && tmp[i].d[2] == 0x78;
        int at = -1; for (int j = 0; j < np; j++) if (pendSrc[j] == tmp[i].src) at = j;
        if (p) { if (at < 0 && np < MAX_FRAMES) pendSrc[np++] = tmp[i].src; continue; }
        if (at >= 0) pendSrc[at] = pendSrc[--np];
        if (nf < maxOut) out[nf++] = tmp[i];
      }
      if (np > 0) { if (gap >= PENDING_MS) break; delay(1); continue; }
      if (maxReplies && nf >= maxReplies && used == rn) break;
      if (gap >= SILENCE_MS) break;
    }
    delay(1);
  }
  if (any) lastBusMs = lastRx;
  if (nf > 0) lastEcuMs = lastRx;
  return nf;
}

}  // namespace wired
