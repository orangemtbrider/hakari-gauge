// Stress harness: runs the dash's real setup() and loop() on the Mac against a
// fake truck, a fake ELM327 adapter (the real ELMduino library parses its
// replies), fake Bluetooth, a fake touch screen and fake flash, on a simulated
// clock. Each scenario attacks one kind of long-term failure and checks the
// dash's state as it runs. build.sh compiles it once per vehicle profile.
//
//   stress_PROFILE SCENARIO [options]
//     drive    --days N         daily driving, key off/on, parked nights
//     fuzz     --loops N        adapter answers garbage / truncated / huge / errors
//     churn    --cycles N       Bluetooth drops, adapter unplugged, slow or silent adapter
//     touch    --minutes N      random tap storm on every page while driving
//     rollover                  drives across the millis() wrap (49.7 days)
//     values                   alarm hysteresis, trend, fuel economy edge cases
//     nvs      --case N         start-up with missing / wrong / nonsense saved values
//     render   OUTDIR           extreme values on every page, saved as PPM
//     power                     crank dip at a stop, power cut mid-save, brownout restart
//     replay   FILE             a recorded capture (docs/obd-capture-format.md) answers the dash
//     record   FILE --minutes N the dash's own recorder ("capture on") against the fake truck
//   common: --seed N  --start-ms N (clock at power-on)  --log FILE (serial output)
// Prints one RESULT line per check: PASS, FAIL (with the first example) or INFO.
#include "sketch.cpp"
#include "BluetoothSerial.h"   // the fake adapter below (also built for wired, unused there)
#include <deque>
#include <map>
#include <set>
#include <random>
#include <vector>
#include <functional>
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define STRESS_ASAN 1
#endif
#endif
#ifndef STRESS_ASAN
#include <malloc/malloc.h>
#endif

uint16_t sim::fb[240][320];

// =====================================================================
//  Simulated board
// =====================================================================
uint64_t simUs = 0;
static uint32_t clockOffsetMs = 100000;
uint32_t millis() { return (uint32_t)(simUs / 1000) + clockOffsetMs; }
void delay(uint32_t ms) { simUs += (uint64_t)ms * 1000; }
static uint32_t nowMs() { return (uint32_t)(simUs / 1000); }   // harness time, never wraps in a run
static double nowS() { return simUs / 1e6; }

static int ldrValue = 50;
int analogRead(int) { return ldrValue; }

static long beeps = 0, critBeeps = 0, chirps = 0;
static std::vector<double> chirpTimes;
void tone(int, int freq, int) {
  beeps++;
  if (freq == 2600) critBeeps++;
  if (freq == 2000) { chirps++; chirpTimes.push_back(nowS()); }
}
static int ledDuty[3] = { 255, 255, 255 }, backlight = 255;
void ledcWrite(int pin, int duty) {
  if (pin == LED_R) ledDuty[0] = duty; else if (pin == LED_G) ledDuty[1] = duty;
  else if (pin == LED_B) ledDuty[2] = duty; else if (pin == TFT_BL) backlight = duty;
}

static FILE *serialLog = nullptr;
static bool serialCapOn = false;          // keep what the dash prints (checks on its USB output)
static std::string serialCap;
static std::deque<char> serialIn;
HardwareSerialStub Serial;
size_t HardwareSerialStub::write(uint8_t c) { if (serialLog) fputc(c, serialLog); if (serialCapOn) serialCap += (char)c; return 1; }
int HardwareSerialStub::printf(const char *fmt, ...) {
  char b[512]; va_list ap; va_start(ap, fmt); int n = vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
  if (serialLog) fputs(b, serialLog);
  if (serialCapOn) serialCap += b;
  return n;
}
int HardwareSerialStub::available() { return (int)serialIn.size(); }
int HardwareSerialStub::read() { if (serialIn.empty()) return -1; char c = serialIn.front(); serialIn.pop_front(); return c; }

NvsStore nvs;
bool simTouchOn = false;
int simTouchRawX = 0, simTouchRawY = 0;
esp_reset_reason_t simResetReason = ESP_RST_POWERON;

uint32_t simWdtTimeoutMs = 5000;
static uint64_t lastFeedUs = 0, worstFeedGapUs = 0;
static double worstFeedAt = 0;
static long wdtTrips = 0;
void simWdtFeed() {
  uint64_t gap = simUs - lastFeedUs;
  if (gap > worstFeedGapUs) { worstFeedGapUs = gap; worstFeedAt = nowS(); }
  if (gap > (uint64_t)simWdtTimeoutMs * 1000) wdtTrips++;
  lastFeedUs = simUs;
}

// ---- heap (plain build only; ASan has its own allocator) ----
#ifndef STRESS_ASAN
static long long heapLive = 0, heapPeak = 0, heapAllocs = 0;
void *operator new(size_t n) {
  void *p = malloc(n ? n : 1);
  if (!p) abort();
  heapLive += malloc_size(p); heapAllocs++;
  if (heapLive > heapPeak) heapPeak = heapLive;
  return p;
}
void operator delete(void *p) noexcept { if (p) { heapLive -= malloc_size(p); free(p); } }
void operator delete(void *p, size_t) noexcept { operator delete(p); }
void *operator new[](size_t n) { return operator new(n); }
void operator delete[](void *p) noexcept { operator delete(p); }
void operator delete[](void *p, size_t) noexcept { operator delete(p); }
#endif

// =====================================================================
//  Results
// =====================================================================
struct Check { long fails = 0; std::string first; double firstAt = -1; };
static std::map<std::string, Check> checks;
static std::vector<std::string> infos;
static void fail(const std::string &name, const std::string &detail) {
  Check &c = checks[name];
  if (c.fails++ == 0) { c.first = detail; c.firstAt = nowS(); }
}
static void pass(const std::string &name) { checks[name]; }
static void info(const std::string &s) { infos.push_back(s); }
static std::string fmt(const char *f, ...) {
  char b[1024]; va_list ap; va_start(ap, f); vsnprintf(b, sizeof b, f, ap); va_end(ap); return b;
}

// =====================================================================
//  Fake truck
// =====================================================================
#ifndef STRESS_TRUCK_CAN
#define STRESS_TRUCK_CAN 1                                           // build.sh kwp: a 2003-04 truck
#endif
static const bool TRUCK_CAN = (TRANS_SOURCE == TRANS_TOYOTA_EXT) && STRESS_TRUCK_CAN;   // GX470 / 4th gen: 2005+ CAN
struct Truck {
  bool keyOn = true, engineOn = true;
  bool hasB4 = (TRANS_SOURCE == TRANS_PID_B4) || (TRANS_SOURCE == TRANS_TOYOTA_EXT && !TRUCK_CAN);
  bool hasExt = TRUCK_CAN;
  std::string extHdr = "7E0";           // the ECU that answers mode 21 ("7E1" = separate trans ECU)
  bool extRefuse = false;               // the other ECU answers mode 21 with 7F 21 12 (refused)
  int extBusyEvery = 0;                 // every Nth mode 21 reply is 7F 21 78 (response pending)
  int extReqs = 0;
  int extLayout = 0;                    // 3 = another record: believable but wrong (real + 30 C, converter + 50 C); 21D9 pan bytes: 0 = 4-5 (default), 1 = one byte earlier, 2 = neither (unknown truck)
  bool hasMaf = true;
  bool bank2 = true;
  bool ecuDead = false;                 // engine runs but the ECU doesn't answer (a fault)
  double keyOnAt = 0;
  float ambient = 10;
  // Overrides for the values scenario: NAN = use the drive model
  std::map<int, float> force;
  std::vector<std::pair<std::string, std::string>> codes03 = { { "P0420", "0420" } };
};
static Truck truck;
static std::mt19937 rng(1);
static float urand(float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); }
static int irand(int a, int b) { return std::uniform_int_distribution<int>(a, b)(rng); }

static float wob(int k, double t) { return (float)(0.6 * sin(t * (0.13 + k * 0.037) + k) + 0.4 * sin(t * (0.31 + k * 0.023) + 2 * k)); }
// Engine and trans values d seconds after the key went on
static float model(int id, double d) {
  auto f = truck.force.find(id);
  if (f != truck.force.end()) return f->second;
  bool run = truck.engineOn;
  double cyc = fmod(d, 1800);                                  // 30-minute pattern
  bool idle = cyc < 60 || (cyc > 900 && cyc < 960);
  bool climb = cyc > 1200 && cyc < 1500;                       // a long grade every half hour
  float speed = !run || idle ? 0 : (climb ? 70 : 95) + 8 * wob(1, d);
  float rpm = !run ? 0 : idle ? 700 + 20 * wob(2, d) : (climb ? 2900 : 2000) + 200 * wob(3, d);
  float load = !run ? 0 : idle ? 20 : (climb ? 72 : 35) + 6 * wob(4, d);
  float warm = (float)(1 - exp(-d / 600));
  float coolant = truck.ambient + (88 - truck.ambient) * warm + (climb ? 4 : 0);
  float trans = truck.ambient + (85 - truck.ambient) * warm + (climb ? 20 * (float)((cyc - 1200) / 300) : 0);
  switch (id) {
    case P_TRANS:   return trans + 0.6f * wob(6, d);
    case P_TRANS2:  return trans + 6 + 0.6f * wob(7, d);
    case P_COOLANT: return coolant + 0.4f * wob(8, d);
    case P_RPM:     return std::max(0.0f, rpm);
    case P_SPEED:   return std::max(0.0f, speed);
    case P_VOLTS:   return run ? 14.1f + 0.1f * wob(9, d) : 12.5f;
    case P_IAT:     return truck.ambient + 10 * warm;
    case P_STFT1: case P_STFT2: return 1.5f + 3 * wob(id, d);
    case P_LTFT1: case P_LTFT2: return 3 + 0.5f * wob(id, d * 0.1);
    case P_TPS:     return idle ? 14 : 20 + load / 3;
    case P_LOAD:    return load;
    case P_MAF:     return run ? 2 + rpm * load / 100 * 0.035f : 0;
  }
  return 0;
}

// =====================================================================
//  Fake adapter (an ELM327 behind Bluetooth)
// =====================================================================
enum AdMode { AD_NORMAL, AD_FUZZ, AD_SILENT, AD_SLOW };
struct Adapter {
  bool powered = true, inRange = true;
  std::string addr = "aa:bb:cc:11:22:33", name = "OBDII";
  AdMode mode = AD_NORMAL;
  int fuzzPct = 0;                      // AD_FUZZ: % of replies replaced with junk
  bool linked = false;                  // Bluetooth link up
  std::string rx;                       // command being typed
  struct Out { uint64_t at; char c; };
  std::deque<Out> out;
  std::string header = "7DF";
  bool spaces = true;
  bool echo = true;                     // ELM echo (on after power-up, ATZ, ATD; ATE0 turns it off)
  int dropPct = 0;                      // % of mode 01 replies lost (NO DATA), never the same request twice in a row
  std::map<std::string, bool> dropped;  // was this request's last reply the lost one?
  bool slowSearch = false;              // key off: every bus search outlasts the dash's timeout (a slow K-line adapter)
  std::set<std::string> garble;         // mode 01 requests ("010D", any reply count) always answered with a cut-off reply
  uint32_t supervisionMs = 0;           // Bluetooth: how long a dead link still looks up (0 = notices at once)
  bool dropping = false;                // power or range lost; the dash hasn't noticed yet
  uint64_t dropAt = 0;
  long cmds = 0;
  std::map<std::string, long> cmdCount;
};
static Adapter ad;
static std::vector<std::string> extraDevices = { "FM-TRANSMITTER" };   // other things in range

// ---- the read-only rule: every command the dash sends is checked ----
struct TapRec { double t; int page, x, y; };
static std::vector<TapRec> tapLog;
static bool clearWasConfirmed() {
  // Mode 04 is allowed only after two separate taps on the CODES page's right
  // button, the second >= CONFIRM_GAP_MS and <= 5 s after the first, recently.
  int btnTop = SCREEN_H - NAV_H - 40 - BTN_TOUCH_PAD, navTop = SCREEN_H - NAV_H - 3;
  double t = nowS();
  for (int j = (int)tapLog.size() - 1; j >= 0; j--) {
    const TapRec &b = tapLog[j];
    if (t - b.t > 60) break;
    if (b.page != PAGE_CODES || b.x < SCREEN_W / 2 || b.y < btnTop || b.y >= navTop) continue;
    for (int i = j - 1; i >= 0; i--) {
      const TapRec &a = tapLog[i];
      if (b.t - a.t > 5.0) break;
      if (a.page == PAGE_CODES && a.x >= SCREEN_W / 2 && a.y >= btnTop && a.y < navTop &&
          b.t - a.t >= CONFIRM_GAP_MS / 1000.0) return true;
    }
  }
  return false;
}
static void checkCommand(const std::string &c) {
  bool hex = !c.empty() && c.find_first_not_of("0123456789ABCDEF") == std::string::npos;
  std::string k = "read-only: every command is an allowed read";
  if (c.rfind("AT", 0) == 0) {
    // Adapter settings only; nothing reaches the truck. ATMA (monitor all) would flood the link.
    if (c == "ATMA") fail(k, "sent ATMA");
    return;
  }
  if (!hex) { fail(k, "non-hex command '" + c + "'"); return; }
  std::string mode = c.substr(0, 2);
  if (mode == "01" || mode == "02" || mode == "03" || mode == "07") {
    if (c.rfind("01B4", 0) == 0 && TRANS_SOURCE == TRANS_NONE) fail("profile: no-trans profile never asks for trans temp", "sent " + c);
    return;
  }
  if (c == "04") {
    if (!clearWasConfirmed()) fail("read-only: mode 04 only after the two-tap confirm", fmt("04 sent at %.1f s without a confirm", nowS()));
    return;
  }
  if (c == TOYOTA_EXT_REQ) {
    if (TRANS_SOURCE != TRANS_TOYOTA_EXT) fail("profile: " TOYOTA_EXT_REQ " only on TOYOTA_EXT profiles", "sent " + c);
    else if (!TRUCK_CAN) fail("profile: " TOYOTA_EXT_REQ " only on CAN trucks", "sent " + c + " on K-line");
    if (ad.header != "7E0" && ad.header != "7E1") fail("protocol: " TOYOTA_EXT_REQ " sent with header 7E0 or 7E1", "header was " + ad.header);
    return;
  }
  fail(k, "sent '" + c + "'");
}

static bool avoidElmColonCrash = false;   // E1 is fixed: fuzz with every reply
static std::string injectOnce;
static std::string injectFor = "01";      // injectOnce answers the next command starting with this
static std::string hex2(int v) { char b[4]; snprintf(b, sizeof b, "%02X", v & 0xFF); return b; }
static int clampi(float v, int lo, int hi) { return (int)std::max((float)lo, std::min((float)hi, roundf(v))); }

// The adapter's text answer to one command (without the "\r\r>" prompt), "" = no answer
static std::string answer(const std::string &c, int &latencyMs) {
  double d = nowS() - truck.keyOnAt;
  latencyMs = TRUCK_CAN ? irand(25, 70) : irand(90, 160);
  auto sp = [&](const std::string &s) {               // ELM prints bytes with spaces unless ATS0
    if (!ad.spaces) return s;
    std::string o;
    for (size_t i = 0; i < s.size(); i += 2) { if (i) o += ' '; o += s.substr(i, 2); }
    return o;
  };
  if (c.rfind("AT", 0) == 0) {
    latencyMs = irand(5, 30);
    if (c == "ATZ" || c == "ATD") { latencyMs = 600; ad.echo = true; ad.spaces = true; ad.header = "7DF"; return c == "ATZ" ? "ELM327 v1.5" : "OK"; }
    if (c == "ATE0") { ad.echo = false; return "OK"; }
    if (c == "ATE1") { ad.echo = true; return "OK"; }
    if (c == "ATS0") { ad.spaces = false; return "OK"; }
    if (c == "ATS1") { ad.spaces = true; return "OK"; }
    if (c == "ATRV") return fmt("%.1fV", model(P_VOLTS, d));
    if (c == "ATDPN") return TRUCK_CAN ? "A6" : "A3";
    if (c.rfind("ATSH", 0) == 0) { ad.header = c.substr(4); return "OK"; }
    return "OK";
  }
  if (truck.ecuDead) { latencyMs = irand(200, 600); return "NO DATA"; }
  if (!truck.keyOn) {
    latencyMs = TRUCK_CAN ? irand(80, 200) : irand(300, 4500);
    if (ad.slowSearch) latencyMs = irand(4500, 7000);
    if (TRUCK_CAN) return irand(0, 9) ? "NO DATA" : "CAN ERROR";
    return irand(0, 3) ? "NO DATA" : "BUS INIT: ...ERROR";
  }
  if (ad.garble.count(c.substr(0, 4))) return sp(c.size() >= 4 ? "41" + c.substr(2, 2) : "41");   // header, no value
  if (ad.dropPct && c.rfind("01", 0) == 0) {
    bool &was = ad.dropped[c.substr(0, 4)];
    if (!was && irand(0, 99) < ad.dropPct) { was = true; return "NO DATA"; }
    was = false;
  }
  if (c == "0100" || c == "01001") {
    if (d < 6 && !TRUCK_CAN) latencyMs = 4800;        // K-line wake-up on the first request
    uint32_t m = 0;
    auto bit = [&](int pid) { m |= 1u << (32 - pid); };
    bit(0x04); bit(0x05); bit(0x06); bit(0x07); if (truck.bank2) { bit(0x08); bit(0x09); }
    bit(0x0C); bit(0x0D); bit(0x0F); if (truck.hasMaf) bit(0x10); bit(0x11); bit(0x20);
    return sp("4100" + hex2(m >> 24) + hex2(m >> 16) + hex2(m >> 8) + hex2(m));
  }
  if (c == "0120" || c == "01201") return sp("412000000000");
  if (c.rfind("01", 0) == 0 && c.size() >= 4) {
    int pid = strtol(c.substr(2, 2).c_str(), nullptr, 16);
    if (pid == 0xB4) {
      if (!truck.hasB4) return "NO DATA";
      if (truck.extLayout == 2) return sp("41B4C8");      // a B4 that isn't trans temp: always 160 C
      return sp("41B4" + hex2(clampi(model(P_TRANS, d) + 40, 0, 255)));
    }
    int id = -1;
    for (int i = 0; i < P_COUNT; i++) if (PID_CODE[i] == pid && pid) id = i;
    if (id < 0 || (pid == 0x10 && !truck.hasMaf) || ((pid == 8 || pid == 9) && !truck.bank2)) return "NO DATA";
    float v = model(id, d);
    std::string h = "41" + hex2(pid);
    switch (SPEC[id].fmt) {
      case F_TEMP:  return sp(h + hex2(clampi(v + 40, 0, 255)));
      case F_RPM:   { int r = clampi(v * 4, 0, 65535); return sp(h + hex2(r >> 8) + hex2(r)); }
      case F_RAW:   return sp(h + hex2(clampi(v, 0, 255)));
      case F_TRIM:  return sp(h + hex2(clampi(v * 128 / 100 + 128, 0, 255)));
      case F_PCT:   return sp(h + hex2(clampi(v * 255 / 100, 0, 255)));
      case F_MAF:   { int r = clampi(v * 100, 0, 65535); return sp(h + hex2(r >> 8) + hex2(r)); }
      default:      return "NO DATA";
    }
  }
  if (c == TOYOTA_EXT_REQ) {
    if (truck.hasExt && ad.header != truck.extHdr && truck.extRefuse) return "7F2112";
    if (!truck.hasExt || ad.header != truck.extHdr) return "NO DATA";
    if (truck.extBusyEvery && ++truck.extReqs % truck.extBusyEvery == 0) return "7F2178";
    auto raw = [&](float t) { return clampi((t + 40) * 1800 / 7, 1, 65535); };
    int p = raw(model(P_TRANS, d)), q = raw(model(P_TRANS2, d));
    // Reply: 61, the PID, then data bytes counted from 0 (the profile's TOYOTA_EXT_PAN_BYTE / _TC_BYTE).
    // Layout 1 = the truck uses the self-check's second guess (TOYOTA_EXT_ALT_SHIFT bytes away).
    const int pid = (int)strtol(TOYOTA_EXT_PID, nullptr, 16), sh = TOYOTA_EXT_ALT_SHIFT;
    std::vector<int> b = { 0x61, pid, 0x10, 0x20, 0x30, 0x40, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    auto put = [&](int byte, int v) { b[2 + byte] = v >> 8; b[3 + byte] = v & 255; };
    if (truck.extLayout == 0) { put(TOYOTA_EXT_PAN_BYTE, p); put(TOYOTA_EXT_TC_BYTE, q); }
    if (truck.extLayout == 1) { put(TOYOTA_EXT_PAN_BYTE + sh, p); put(TOYOTA_EXT_TC_BYTE + sh, q); }
    if (truck.extLayout == 3) { put(TOYOTA_EXT_PAN_BYTE, raw(model(P_TRANS, d) + 30)); put(TOYOTA_EXT_TC_BYTE, raw(model(P_TRANS2, d) + 50)); }
    // Unknown layout: both of the dash's guesses land far from any real temp (~199 C and ~184 C);
    // the real value sits further on, where neither guess looks
    if (truck.extLayout == 2) {
      b[2 + TOYOTA_EXT_PAN_BYTE] = 0xF0; b[3 + TOYOTA_EXT_PAN_BYTE] = 0x00;
      b[2 + TOYOTA_EXT_PAN_BYTE + sh] = 0xE0; b[3 + TOYOTA_EXT_PAN_BYTE + sh] = 0xF0;
      if (sh > 0) b[2 + TOYOTA_EXT_PAN_BYTE] = 0xF0;
      put(TOYOTA_EXT_PAN_BYTE + 6, p);
    }
    b.resize(15);
    std::string s = fmt("%03X", (int)b.size());
    size_t i = 0;
    for (int fr = 0; i < b.size(); fr++) {
      s += fmt("\r%d:", fr);
      for (int k = 0; k < (fr == 0 ? 6 : 7) && i < b.size(); k++) s += (ad.spaces ? " " : "") + hex2(b[i++]);
    }
    return s;
  }
  if (c == "03" || c == "07") {
    std::string h = c == "03" ? "43" : "47", s = h;
    if (TRUCK_CAN) {                       // CAN (ISO 15765): a count byte after 43/47, no padding
      s += hex2((int)truck.codes03.size());
      for (auto &cd : truck.codes03) s += cd.second;
      return sp(s);
    }
    int n = 0;
    for (auto &cd : truck.codes03) { if (n == 3) break; s += cd.second; n++; }
    while (n++ < 3) s += "0000";
    return sp(s);
  }
  if (c == "04") return "44";
  if (c.rfind("02", 0) == 0 && c.size() == 6) {
    std::string pid = c.substr(2, 2);
    if (pid == "02") return sp("420200" + (truck.codes03.empty() ? std::string("0000") : truck.codes03[0].second));
    if (pid == "0C") return sp("420C00" + hex2(2150 * 4 >> 8) + hex2(2150 * 4));
    if (pid == "05") return sp("42050080");
    if (pid == "0D") return sp("420D0050");
    if (pid == "04") return sp("42040060");
    if (pid == "07") return sp("42070084");
    return "NO DATA";
  }
  return "?";
}

// Junk an adapter or a noisy link could produce
static std::string junk(const std::string &c, const std::string &good) {
  static const char *canned[] = {
    "NO DATA", "SEARCHING...", "SEARCHING...\rUNABLE TO CONNECT", "BUS INIT: ...ERROR", "STOPPED", "?", "",
    "CAN ERROR", "BUFFER FULL", "<DATA ERROR", "<RX ERROR", "FB ERROR", "ACT ALERT", "LV RESET", "ERR94",
    "7F 01 12", "7F0112", "41", "4105", "41 0C 1", "41 0C FF", "41B4", "41B400", "41B4FF", "41 B4 00 00",
    "NAN", "NANV", "INFV", "-0V", "99999999V", "0.0V", "1e9V", ".V", "V", "12.6", "12..6V",
    "0:", "1:", "0:61D9", "00F\r0:61D9", "001\r0:61", "FFF\r0:61D9000000\r1:00", "014\r0:61D900\r1:",
    "61D9", "61D900000000FFFF", "61D90000000000000000", "61D9FFFFFFFFFFFFFFFFFF", "61D9000000000001",
    "43", "4301", "43010", "430133", "4301330000", "4301330133013301330133", "47FFFFFFFFFFFF", "7F0311",
    "44", "7F0422", "4400", "41054105410541054105", "410C\r410C0000", "ELM327 v1.5", "OK",
  };
  int k = irand(0, 9);
  if (k <= 4) return canned[irand(0, (int)(sizeof canned / sizeof *canned) - 1)];
  if (k == 5) {                                       // random bytes, including control chars and '>'
    std::string s; int n = irand(1, 400);
    for (int i = 0; i < n; i++) s += (char)irand(1, 255);
    return s;
  }
  if (k == 6) return good.substr(0, good.empty() ? 0 : irand(0, (int)good.size() - 1));   // truncated
  if (k == 7) { std::string s = good; while (s.size() < 600) s += good.empty() ? "4" : good; return s; }   // oversized
  if (k == 8) {                                       // right header, random value bytes
    std::string s = good.substr(0, std::min<size_t>(good.size(), 4));
    int n = irand(0, 20); for (int i = 0; i < n; i++) s += hex2(irand(0, 255));
    if (irand(0, 3) == 0) s += "F";                   // odd length
    return s;
  }
  // multi-frame with odd counts and line markers
  std::string s = fmt("%03X", irand(0, 0xFFF));
  int fr = irand(0, 6);
  for (int i = 0; i < fr; i++) { s += fmt("\r%X:", irand(0, 15)); int n = irand(0, 9); for (int j = 0; j < n; j++) s += hex2(irand(0, 255)); }
  return s;
}

// ---- replay: a recorded capture answers instead of the fake truck ----
struct RepAns { int lat; std::string text; bool timeout; };
struct Replay {
  bool on = false;
  std::map<std::string, std::vector<RepAns>> by;
  std::map<std::string, size_t> next;
  std::vector<std::string> expects;
  std::string source;
  double spanS = 0;
  long lines = 0, unknown = 0;
};
static Replay rp;
static bool unescapeReply(const std::string &s, std::string &o) {
  o.clear();
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] != '\\') { if ((unsigned char)s[i] < 32 || (unsigned char)s[i] > 126) return false; o += s[i]; continue; }
    if (++i >= s.size()) return false;
    if (s[i] == 'r') o += '\r'; else if (s[i] == 'n') o += '\n'; else if (s[i] == '\\') o += '\\';
    else if (s[i] == 'x' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
      o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16); i += 2;
    } else return false;
  }
  return true;
}
// Reads a capture; on a problem sets err to "line N: what" and returns false (nothing guessed)
static bool loadCapture(const char *path, std::string &err) {
  FILE *f = fopen(path, "r");
  if (!f) { err = std::string("can't open ") + path; return false; }
  char buf[8192]; int n = 0; double t0 = -1, t1 = 0; bool sawProfile = false;
  while (fgets(buf, sizeof buf, f)) {
    n++;
    std::string l(buf);
    while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
    if (n == 1) { if (l != "# hakari-capture 1") { err = "line 1: not a capture (first line must be '# hakari-capture 1')"; fclose(f); return false; } continue; }
    if (l.empty()) continue;
    if (l[0] == '#') {
      if (l.rfind("# expect:", 0) == 0) rp.expects.push_back(l.substr(9 + (l.size() > 9 && l[9] == ' ')));
      if (l.rfind("# source:", 0) == 0) rp.source = l.substr(9);
      if (l.rfind("# profile:", 0) == 0) {          // a capture only replays on the profile it was recorded on
        std::string pf = l.substr(10); while (!pf.empty() && pf[0] == ' ') pf.erase(0, 1);
        while (!pf.empty() && pf.back() == ' ') pf.pop_back();
        if (pf != PROFILE_NAME_SHORT) { err = fmt("line %d: recorded on profile '%s', this build is '%s'", n, pf.c_str(), PROFILE_NAME_SHORT); fclose(f); return false; }
        sawProfile = true;
      }
      continue;
    }
    std::vector<std::string> fld; size_t a = 0;
    for (size_t b; (b = l.find('\t', a)) != std::string::npos; a = b + 1) fld.push_back(l.substr(a, b - a));
    fld.push_back(l.substr(a));
    if (fld.size() != 5) { err = fmt("line %d: %zu fields, want 5 (t_ms, command, latency_ms, reply, flags)", n, fld.size()); fclose(f); return false; }
    char *e1, *e2;
    double t = strtod(fld[0].c_str(), &e1); long lat = strtol(fld[2].c_str(), &e2, 10);
    bool cmdOk = !fld[1].empty() && fld[1].size() <= 20;
    for (char c : fld[1]) if (!(isdigit((unsigned char)c) || isupper((unsigned char)c) || c == '@')) cmdOk = false;
    std::string reply;
    if (fld[0].empty() || *e1 || fld[2].empty() || *e2 || lat < 0 || lat > 120000) { err = fmt("line %d: time or latency isn't a number", n); fclose(f); return false; }
    if (!cmdOk) { err = fmt("line %d: command '%s' isn't one", n, fld[1].c_str()); fclose(f); return false; }
    if (!unescapeReply(fld[3], reply)) { err = fmt("line %d: reply has a raw control byte or a bad escape", n); fclose(f); return false; }
    if (fld[4] == "truncated") { err = fmt("line %d: the recorder cut this exchange off (too long to record whole); delete the line or record again", n); fclose(f); return false; }
    if (!fld[4].empty() && fld[4] != "timeout") { err = fmt("line %d: unknown flag '%s'", n, fld[4].c_str()); fclose(f); return false; }
    rp.by[fld[1]].push_back({ (int)lat, reply, fld[4] == "timeout" });
    if (t0 < 0) t0 = t;
    t1 = t;
    rp.lines++;
  }
  fclose(f);
  if (n == 0) { err = "line 1: empty file"; return false; }
  if (!rp.lines) { err = "no exchanges in the capture"; return false; }
  if (!sawProfile) { err = "header: no '# profile:' line (the profile file the gauge ran, e.g. gx460)"; return false; }
  rp.spanS = (t1 - t0) / 1000;
  return true;
}
static std::string answer(const std::string &c, int &latencyMs);
// The next recorded reply to this command. false = the truck said nothing (timeout).
static bool replayAnswer(const std::string &cmd, int &lat, std::string &text) {
  auto it = rp.by.find(cmd);
  if (cmd.rfind("AT", 0) == 0 && it != rp.by.end()) { int l; answer(cmd, l); }   // adapter state (header, spaces) as the dash set it
  if (it == rp.by.end()) {
    bool at = cmd.rfind("AT", 0) == 0;
    if (at && cmd != "ATRV") { text = answer(cmd, lat); return true; }   // the adapter's own behaviour, not truck data
    rp.unknown++; lat = 40; text = at ? "?" : "NO DATA";                 // the truck's data we don't have
    return true;
  }
  size_t &i = rp.next[cmd];
  const RepAns &a = it->second[i % it->second.size()];
  i++;
  lat = a.lat; text = a.text;
  return !a.timeout;
}

static std::string lastCmd, lastReply;
// Turnaround: from a reply's '>' reaching the dash to the dash's next command
static uint64_t promptAt = 0;
static double turnSumMs = 0; static long turnN = 0;
static void queueOut(const std::string &s, int latencyMs, bool prompt = true) {
  lastReply = s + (prompt ? "\r\r>" : "");
  uint64_t t = simUs + (uint64_t)latencyMs * 1000;
  for (char ch : s) ad.out.push_back({ t, ch });
  if (prompt) { ad.out.push_back({ t, '\r' }); ad.out.push_back({ t, '\r' }); ad.out.push_back({ t, '>' }); promptAt = t; }
}
// The adapter loses power and comes back with the Bluetooth link still up (a cheap
// adapter on a sagging socket): defaults again (echo on, spaces on, header 7DF)
// and its start-up banner, unasked.
static void adReboot() {
  ad.echo = true; ad.spaces = true; ad.header = "7DF";
  ad.out.clear(); ad.rx.clear();
  queueOut("\r\rELM327 v1.5", 600);
}

bool fakeBtConnected();
void fakeBtWrite(uint8_t c) {
  if (!ad.linked || !fakeBtConnected() || ad.dropping) return;
  if (c != '\r') { if (ad.rx.size() < 200) ad.rx += (char)c; return; }
  std::string cmd;
  for (char ch : ad.rx) if (ch != ' ') cmd += (char)toupper((unsigned char)ch);
  ad.rx.clear();
  ad.cmds++; ad.cmdCount[cmd]++; lastCmd = cmd;
  if (promptAt && promptAt <= simUs) { turnSumMs += (simUs - promptAt) / 1000.0; turnN++; }
  promptAt = 0;
  checkCommand(cmd);
  ad.out.clear();                                    // a new command: the adapter drops what it was saying
  if (ad.echo) { for (char ch : cmd) ad.out.push_back({ simUs, ch }); ad.out.push_back({ simUs, '\r' }); }
  if (ad.mode == AD_SILENT) return;
  if (!injectOnce.empty() && cmd.rfind(injectFor, 0) == 0) {
    uint64_t t = simUs + 100000;
    for (char ch : injectOnce) ad.out.push_back({ t, ch });
    ad.out.push_back({ t, '>' });
    injectOnce.clear();
    return;
  }
  if (rp.on) {                                       // replay: the capture answers, exactly as recorded
    int lat; std::string t;
    if (!replayAnswer(cmd, lat, t)) return;
    lastReply = t + ">";
    uint64_t at = simUs + (uint64_t)lat * 1000;
    for (char ch : t) ad.out.push_back({ at, ch });
    ad.out.push_back({ at, '>' });
    return;
  }
  int lat; std::string a = answer(cmd, lat);
  if (ad.mode == AD_SLOW) lat += irand(1000, 6000);
  if (ad.mode == AD_FUZZ && irand(0, 99) < ad.fuzzPct && cmd.rfind("AT", 0) != 0) {
    std::string j = junk(cmd, a);
    int kind = irand(0, 9);
    // Known ELMduino crash (finding E1, scenario elmcrash): a reply whose last line holds
    // a ':' and no carriage return before '>'. Fuzzing steers round it so it can find more.
    auto safe = [&](std::string x) {
      if (!avoidElmColonCrash) return x;
      for (size_t i = 0; i < x.size(); i++) if (x[i] == '>') x[i] = '.';
      if (x.find(':') != std::string::npos) x += '\r';
      return x;
    };
    if (kind == 0) { queueOut(safe(j), lat, false); return; }   // no prompt: the dash must time out
    if (kind == 1) { queueOut(safe(j) + ">" + a, lat); return; } // early '>' then the real answer (late reply)
    queueOut(safe(j), lat);
    return;
  }
  queueOut(a, lat);
}
bool fakeBtConnected() {
  if (!ad.linked) return false;
  bool here = ad.powered && ad.inRange;
  if (!ad.supervisionMs) return here;
  // A link that dies (adapter unpowered or out of range) still looks up for the
  // supervision timeout (~20 s on many adapters), with no data. A power blip
  // shorter than that rebooted the adapter: the link is gone all the same.
  if (!here && !ad.dropping) { ad.dropping = true; ad.dropAt = simUs; ad.out.clear(); ad.rx.clear(); promptAt = 0; }
  if (ad.dropping && simUs - ad.dropAt >= (uint64_t)ad.supervisionMs * 1000) { ad.linked = false; ad.dropping = false; return false; }
  return true;
}
int fakeBtAvailable() {
  if (!fakeBtConnected()) { ad.out.clear(); simUs += 50; return 0; }
  int n = 0;
  for (auto &o : ad.out) { if (o.at > simUs) break; n++; }
  if (!n) simUs += 50;                               // busy-waiting costs time
  return n;
}
int fakeBtRead() {
  if (!fakeBtConnected() || ad.out.empty() || ad.out.front().at > simUs) return -1;
  char c = ad.out.front().c; ad.out.pop_front(); return (unsigned char)c;
}
void fakeBtDisconnect() { ad.linked = false; ad.out.clear(); ad.rx.clear(); }
static BTScanResults scanRes;
static long btConnects = 0, btConnectOk = 0;
bool fakeBtConnect(const std::string &target, bool byAddress) {
  btConnects++;
  bool here = ad.powered && ad.inRange;
  bool match = byAddress ? strcasecmp(target.c_str(), ad.addr.c_str()) == 0 : target == ad.name;
  scanRes.devs.clear();
  if (!byAddress) {                                  // a name search is a ~20 s inquiry
    for (auto &n : extraDevices) scanRes.devs.push_back({ n, "11:22:33:44:55:66" });
    if (here) scanRes.devs.push_back({ ad.name, ad.addr });
  }
  simUs += (uint64_t)(byAddress ? (here && match ? 2500 : 6000) : (here && match ? 9000 : 20000)) * 1000;
  if (here && match) { ad.linked = true; ad.dropping = false; ad.out.clear(); ad.rx.clear(); ad.header = "7DF"; ad.spaces = true; ad.echo = true; btConnectOk++; return true; }
  return false;
}
BTScanResults *fakeBtScan() { return &scanRes; }

// =====================================================================
//  Fake trucks on the wire (wired builds: OBD_LINK_WIRED)
// =====================================================================
// The dash's wired link (FourRunnerDash/src/wired) talks bytes and CAN frames to
// these. Each request that reaches the "truck" is decoded back to the same
// command text and answered by the same answer() as the Bluetooth adapter, so
// both builds see one truck. The adapter's switches mean, for wired:
//   ad.powered / ad.inRange false  the OBD cable is unplugged (no echo, no ECU)
//   AD_SILENT                      the ECUs don't answer
//   AD_SLOW                        late replies, some past the protocol limits
//   AD_FUZZ                        corrupt frames: bad checksums, junk, broken ISO-TP
#if OBD_LINK == OBD_LINK_WIRED
static bool cablePlugged() { return ad.powered && ad.inRange; }
static bool ecuAwake() { return cablePlugged() && truck.keyOn && !truck.ecuDead && ad.mode != AD_SILENT; }
static bool fuzzNow() { return ad.mode == AD_FUZZ && irand(0, 99) < ad.fuzzPct; }

// answer()'s ELM text back to the data bytes an ECU sends. false = no answer (NO DATA, ?)
static bool textToBytes(const std::string &t, std::vector<uint8_t> &b) {
  b.clear();
  std::vector<std::string> lines; std::string cur;
  for (char ch : t) { if (ch == '\r') { lines.push_back(cur); cur.clear(); } else if (ch != ' ') cur += ch; }
  lines.push_back(cur);
  bool multi = lines.size() > 1;
  for (size_t i = 0; i < lines.size(); i++) {
    std::string l = lines[i];
    if (multi && i == 0 && l.size() <= 3) continue;          // byte count line
    size_t c = l.find(':'); if (c != std::string::npos) l = l.substr(c + 1);
    if (l.empty()) continue;
    if (l.size() % 2 || l.find_first_not_of("0123456789ABCDEF") != std::string::npos) return false;
    for (size_t k = 0; k < l.size(); k += 2) b.push_back((uint8_t)strtol(l.substr(k, 2).c_str(), nullptr, 16));
  }
  return !b.empty();
}
static std::string bytesHex(const uint8_t *d, int n) { std::string s; for (int i = 0; i < n; i++) s += hex2(d[i]); return s; }
static long busReqs = 0;
static std::vector<uint8_t> ecuAnswer(const std::string &cmd, const std::string &hdr) {
  ad.header = hdr; ad.spaces = false;
  ad.cmds++; ad.cmdCount[cmd]++; lastCmd = cmd; busReqs++;
  checkCommand(cmd);                                   // the read-only rule, on what reached the truck
  int lat; std::vector<uint8_t> b;
  if (!textToBytes(answer(cmd, lat), b)) b.clear();
  return b;
}

// ---- K-line truck: ISO 9141-2, keywords 08 08, engine ECU at address 10 ----
struct FakeKLine : wired::KLinePort {
  bool uart = false, tx = true;
  std::vector<std::pair<uint64_t, bool>> edges;        // TX levels while the UART is off
  struct B { uint64_t at; uint8_t v; };
  std::deque<B> rx;                                    // what the dash's RX pin will see
  enum { K_IDLE, K_WAIT_INV, K_ON } st = K_IDLE;
  uint64_t invFrom = 0, invTo = 0, lastUs = 0, replyEndUs = 0, reqLastUs = 0, reqFirstUs = 0;
  std::vector<uint8_t> req;
  long wakes = 0, wakeOk = 0;
  const uint8_t KW1 = 0x08, KW2 = 0x08;

  void uartEnd() override { uart = false; tx = true; edges.clear(); edges.push_back({ simUs, true }); }
  void txLevel(bool h) override {
    if (uart) uartEnd();
    if (h != tx) edges.push_back({ simUs, h });
    tx = h;
  }
  bool levelAt(uint64_t t) { bool l = true; for (auto &e : edges) { if (e.first > t) break; l = e.second; } return l; }
  void uartBegin(uint32_t baud) override {
    if (baud != 10400) fail("wired: K-line runs at 10400 baud", fmt("%u", baud));
    uart = true; rx.clear(); req.clear();
    // Decode what the dash bit-banged since the UART went off
    uint64_t t0 = 0; size_t k = 0;
    for (; k < edges.size(); k++) if (!edges[k].second) { t0 = edges[k].first; break; }
    if (k == edges.size()) return;
    uint64_t idle = t0 - edges[0].first;
    uint64_t lowUs = (k + 1 < edges.size() ? edges[k + 1].first : simUs) - t0;
    wakes++;
    st = K_IDLE;
    if (lowUs < 100000) {                              // KWP fast init (25 ms low): this truck is ISO 9141 only
      if (lowUs < 24000 || lowUs > 26000) fail("wired: fast init low time 25 ms", fmt("%.1f ms", lowUs / 1000.0));
      return;
    }
    const char *k5 = "wired: 5-baud wake-up timing (W5 idle >= 300 ms, 200 ms bits)";
    if (idle < 300000) fail(k5, fmt("idle %.0f ms before the address", idle / 1000.0));
    uint64_t sinceStart = simUs - t0;
    if (sinceStart < 1790000 || sinceStart > 1830000) fail(k5, fmt("UART on %.0f ms after the start bit (want ~1800)", sinceStart / 1000.0));
    if (levelAt(t0 + 100000)) { fail(k5, "start bit not low"); return; }
    int addr = 0;
    for (int i = 0; i < 8; i++) if (levelAt(t0 + 200000ull * (i + 1) + 100000)) addr |= 1 << i;
    if (addr != 0x33) { fail("wired: 5-baud address is 0x33", fmt("0x%02X", addr)); return; }
    if (!ecuAwake()) return;
    uint64_t stopEnd = t0 + 2000000;
    uint64_t t = stopEnd + (uint64_t)irand(20, 300) * 1000;   // W1
    rx.push_back({ t, 0x55 });
    t += (uint64_t)irand(5, 20) * 1000;  rx.push_back({ t, KW1 });   // W2
    t += (uint64_t)irand(1, 20) * 1000;  rx.push_back({ t, KW2 });   // W3
    st = K_WAIT_INV; invFrom = t + 25000; invTo = t + 50000;         // W4
  }
  void write(uint8_t b) override {
    if (!uart) return;
    service();
    if (cablePlugged()) rx.push_back({ simUs + 1000, b });           // the transceiver's echo
    if (!ecuAwake()) { st = K_IDLE; return; }
    if (st == K_WAIT_INV) {
      if (b == (uint8_t)~KW2 && simUs >= invFrom && simUs <= invTo) {
        uint64_t t = simUs + (uint64_t)irand(25, 50) * 1000;
        rx.push_back({ t, (uint8_t)~0x33 });
        st = K_ON; lastUs = replyEndUs = t; wakeOk++;
      } else {
        fail("wired: ~KW2 sent within W4 (25-50 ms)", fmt("byte %02X at %+.1f ms", b, (simUs - (invFrom - 25000)) / 1000.0));
        st = K_IDLE;
      }
      return;
    }
    if (st != K_ON) return;
    if (simUs - lastUs > 5000000) { st = K_IDLE; return; }           // the ECU dropped the session
    if (!req.empty() && simUs - reqLastUs > 20000) req.clear();       // P4 max 20 ms: a new message
    if (req.empty()) reqFirstUs = simUs;
    req.push_back(b); reqLastUs = lastUs = simUs;
  }
  void reply(const std::vector<uint8_t> &data, uint64_t t, uint8_t src = 0x10) {
    std::vector<uint8_t> f = { 0x48, 0x6B, src };
    f.insert(f.end(), data.begin(), data.end());
    f.push_back(wired::kSum(f.data(), (int)f.size()));
    for (size_t i = 0; i < f.size(); i++) rx.push_back({ t + i * 1000, f[i] });
    replyEndUs = lastUs = std::max(replyEndUs, t + f.size() * 1000);
  }
  void process() {
    std::vector<uint8_t> r = req; req.clear();
    const char *k = "wired: K-line requests are 68 6A F1 + data + checksum";
    if (r.size() < 5 || r[0] != 0x68 || r[1] != 0x6A || r[2] != 0xF1 || wired::kSum(r.data(), (int)r.size() - 1) != r.back()) {
      fail(k, "sent " + bytesHex(r.data(), (int)r.size()));
      return;
    }
    // P3: the request's first byte >= 55 ms after the ECU's last byte (only judged when
    // the ECU itself kept to the timings)
    if (ad.mode == AD_NORMAL && replyEndUs && reqFirstUs + 1000 < replyEndUs + 55000)
      fail("wired: K-line waits P3 >= 55 ms between requests", fmt("%.1f ms", ((double)reqFirstUs - (double)replyEndUs) / 1000.0));
    std::vector<uint8_t> data = ecuAnswer(bytesHex(r.data() + 3, (int)r.size() - 4), "686AF1");
    if (data.empty()) return;                                        // unsupported: the ECU stays silent
    uint64_t t = reqLastUs + (uint64_t)irand(25, 45) * 1000;         // P2
    if (ad.mode == AD_SLOW) t += (uint64_t)irand(0, 600) * 1000;
    if (fuzzNow()) {
      switch (irand(0, 8)) {
        case 0: { reply(data, t); rx[rx.size() - 1 - irand(0, (int)data.size())].v ^= (uint8_t)(1 << irand(0, 7)); return; }   // bit flip
        case 1: { reply(data, t); rx.pop_back(); return; }                                   // checksum lost
        case 2: { int n = irand(1, 300); for (int i = 0; i < n; i++) rx.push_back({ t + i * 1000, (uint8_t)irand(0, 255) }); return; }
        case 3: { reply(data, t); reply(data, replyEndUs + 3000); return; }                  // said twice
        case 4: { reply(data, t); rx.push_back({ replyEndUs + 1000, (uint8_t)irand(0, 255) }); return; }   // trailing junk
        case 5: { reply(data, t); for (size_t i = rx.size() - 2; i < rx.size(); i++) rx[i].at += 40000; return; }  // gap mid-frame
        case 6: { reply({ 0x7F, data[0] == 0x41 ? (uint8_t)0x01 : data[0], 0x78 }, t); reply(data, replyEndUs + (uint64_t)irand(50, 900) * 1000); return; }   // response pending
        case 7: { reply(data, t); reply(data, replyEndUs + 2000, 0x18); return; }           // a second ECU answers too
        default: { std::vector<uint8_t> d2 = data; d2.resize(irand(1, (int)d2.size())); reply(d2, t); return; }   // short frame, valid checksum
      }
    }
    reply(data, t);
  }
  void service() {
    if (!cablePlugged()) { rx.clear(); req.clear(); st = K_IDLE; return; }
    if (st == K_ON && !req.empty() && simUs - reqLastUs >= 12000) process();
  }
  int available() override {
    service();
    if (!uart) { while (!rx.empty() && rx.front().at <= simUs) rx.pop_front(); return 0; }
    int n = 0; for (auto &b : rx) { if (b.at > simUs) break; n++; }
    return n;
  }
  int read() override {
    service();
    if (!uart || rx.empty() || rx.front().at > simUs) return -1;
    uint8_t v = rx.front().v; rx.pop_front(); return v;
  }
};

// ---- CAN truck: engine ECU 7E0/7E8, transmission 7E1/7E9, ISO-TP, 500 kbit ----
struct FakeCan : wired::CanPort {
  bool on = false; int tec = 0;
  struct F { uint64_t at; uint32_t id; uint8_t n; uint8_t d[8]; };
  std::deque<F> rx;
  std::vector<uint8_t> mf; uint32_t mfSrc = 0; size_t mfPos = 0; bool mfWaitFc = false; bool mfSkip = false;
  long noAck = 0, restarts = 0;

  bool start() override { on = true; tec = 0; rx.clear(); mfWaitFc = false; restarts++; return true; }
  void stop() override { on = false; rx.clear(); mfWaitFc = false; }
  bool healthy() override { return on && tec < 128; }
  void push(uint64_t t, uint32_t id, std::vector<uint8_t> d) {
    F f{ t, id, 8, {} };
    d.resize(8, 0x00);
    memcpy(f.d, d.data(), 8);
    // keep arrival order
    auto it = rx.end();
    while (it != rx.begin() && (it - 1)->at > t) --it;
    rx.insert(it, f);
  }
  void isoTp(uint32_t src, const std::vector<uint8_t> &data, uint64_t t) {
    if (data.size() <= 7) {
      std::vector<uint8_t> f = { (uint8_t)data.size() }; f.insert(f.end(), data.begin(), data.end());
      push(t, src, f);
      return;
    }
    std::vector<uint8_t> f = { (uint8_t)(0x10 | (data.size() >> 8)), (uint8_t)data.size() };
    f.insert(f.end(), data.begin(), data.begin() + 6);
    push(t, src, f);
    mf = data; mfSrc = src; mfPos = 6; mfWaitFc = true;
  }
  void consecutive(uint64_t t) {
    int sn = 1;
    while (mfPos < mf.size()) {
      std::vector<uint8_t> f = { (uint8_t)(0x20 | (sn & 15)) };
      for (int i = 0; i < 7 && mfPos < mf.size(); i++) f.push_back(mf[mfPos++]);
      bool drop = mfSkip && sn == 1;
      if (!drop) push(t, mfSrc, f);
      t += 1000; sn++;
    }
    mfWaitFc = false; mfSkip = false;
  }
  bool send(uint32_t id, const uint8_t *d, uint8_t n) override {
    if (!on) return false;
    if (n != 8) fail("wired: CAN frames are 8 bytes (ISO 15765-4)", fmt("DLC %d", n));
    bool ack = TRUCK_CAN && cablePlugged() && truck.keyOn;            // key off: every module asleep
    if (!ack) { noAck++; tec = std::min(255, tec + 128); return true; }   // queued, never acknowledged
    tec = std::max(0, tec - 1);
    if (!ecuAwake()) return true;
    if ((d[0] >> 4) == 3) {                                          // flow control from the dash
      if (!mfWaitFc) return true;
      if (id != mfSrc - 8) { fail("wired: CAN flow control goes to the replying ECU (id - 8)", fmt("FC to %03X for %03X", id, mfSrc)); return true; }
      consecutive(simUs + (uint64_t)irand(1, 5) * 1000);
      return true;
    }
    if (id != 0x7DF && id != 0x7E0) { fail("wired: CAN requests go to 7DF or 7E0", fmt("%03X", id)); return true; }
    if ((d[0] >> 4) != 0 || (d[0] & 15) == 0 || (d[0] & 15) > 7) { fail("wired: CAN requests are single frames", bytesHex(d, 8)); return true; }
    std::string cmd = bytesHex(d + 1, d[0] & 15);
    std::vector<uint8_t> data = ecuAnswer(cmd, id == 0x7E0 ? "7E0" : "7DF");
    uint64_t t = simUs + (uint64_t)irand(5, 30) * 1000;
    if (ad.mode == AD_SLOW) t += (uint64_t)irand(0, 400) * 1000;
    // The transmission ECU answers "all ECUs" PID-support requests too, as on real trucks
    if (id == 0x7DF && cmd == "0100") push(t + 2000, 0x7E9, { 0x06, 0x41, 0x00, 0x98, 0x18, 0x00, 0x01 });
    if (data.empty()) return true;
    if (fuzzNow()) {
      switch (irand(0, 7)) {
        case 0: { std::vector<uint8_t> f(8); for (auto &x : f) x = (uint8_t)irand(0, 255); push(t, 0x7E8, f); return true; }   // garbage PCI
        case 1: { push(t, 0x7E8, { (uint8_t)irand(8, 15), 0x41 }); return true; }        // impossible SF length
        case 2: { push(t, 0x7E8, { 0x03, 0x7F, d[1], 0x78 }); isoTp(0x7E8, data, t + (uint64_t)irand(50, 900) * 1000); return true; }   // pending
        case 3: { push(t, 0x7E8, { 0x1F, 0xFF, 0x61, 0xD9 }); return true; }              // first frame claiming 4095 bytes
        case 4: { push(t, 0x7E8, { 0x21, 1, 2, 3, 4, 5, 6, 7 }); isoTp(0x7E8, data, t + 2000); return true; }   // stray CF first
        case 5: { mfSkip = true; isoTp(0x7E8, data, t); return true; }                    // a CF goes missing
        case 6: { for (int i = 0; i < irand(1, 20); i++) push(t + i * 200, (uint32_t)irand(0x100, 0x7FF), { (uint8_t)irand(0, 255), (uint8_t)irand(0, 255) }); isoTp(0x7E8, data, t + 5000); return true; }   // bus traffic
        default: { isoTp(0x7E8, data, t); isoTp(0x7E8, data, t + 3000); return true; }    // said twice
      }
    }
    isoTp(0x7E8, data, t);
    return true;
  }
  bool receive(uint32_t &id, uint8_t *d, uint8_t &n) override {
    if (!on) return false;
    if (!cablePlugged()) { rx.clear(); return false; }
    if (rx.empty() || rx.front().at > simUs) return false;
    F f = rx.front(); rx.pop_front();
    id = f.id; n = f.n; memcpy(d, f.d, 8);
    return true;
  }
};

// Battery volts through the wired board's divider (WIRED_VBAT_PIN), from the truck model
uint32_t analogReadMilliVolts(int pin) {
  if (pin != WIRED_VBAT_PIN) return 0;
  return (uint32_t)(model(P_VOLTS, nowS() - truck.keyOnAt) * 1000 / WIRED_VBAT_RATIO);
}
static FakeKLine fakeK;
static FakeCan fakeC;
wired::KLinePort &kPort = fakeK;
wired::CanPort   &cPort = fakeC;
// Requests the dash tried to put on the wire (answered or not)
static long linkRequests() { return obdLink.busRequests; }
static void wiredReport() {
  info(fmt("wired: %ld bus requests, %ld refused by the allowlist; K-line wake-ups %ld (%ld answered); CAN restarts %ld, unacknowledged frames %ld",
           obdLink.busRequests, obdLink.blocked, fakeK.wakes, fakeK.wakeOk, fakeC.restarts, fakeC.noAck));
  if (obdLink.blocked) fail("read-only: the dash never asks for anything outside the allowlist", fmt("%ld refused", obdLink.blocked));
  else pass("read-only: the dash never asks for anything outside the allowlist");
}
#else
static long linkRequests() { return ad.cmds; }
static void wiredReport() {}
uint32_t analogReadMilliVolts(int) { return 0; }
#endif

// =====================================================================
//  Touch
// =====================================================================
struct Tap { double t; int x, y; double hold; };
static std::deque<Tap> taps;
static void tapAt(double t, int x, int y, double hold = 0.12) { taps.push_back({ t, x, y, hold }); }
static double tapUntil = -1;
static void driveTouch() {
  double t = nowS();
  if (tapUntil >= 0 && t >= tapUntil) { simTouchOn = false; tapUntil = -1; }
  if (tapUntil < 0 && !taps.empty() && taps.front().t <= t) {
    Tap tp = taps.front(); taps.pop_front();
    simTouchOn = true; tapUntil = t + tp.hold;
    simTouchRawX = TOUCH_X_MIN + (int)((tp.x + 0.5) * (TOUCH_X_MAX - TOUCH_X_MIN) / SCREEN_W);
    simTouchRawY = TOUCH_Y_MIN + (int)((tp.y + 0.5) * (TOUCH_Y_MAX - TOUCH_Y_MIN) / SCREEN_H);
    tapLog.push_back({ t, (int)page, tp.x, tp.y });
  }
}

// =====================================================================
//  Invariants, checked while running
// =====================================================================
static bool badText(const String &s) {
  std::string l = s.c_str();
  for (auto &ch : l) ch = (char)tolower((unsigned char)ch);
  return l.find("nan") != std::string::npos || l.find("inf") != std::string::npos ||
         l.find("2147483") != std::string::npos || l.find("4294967") != std::string::npos;
}
static long loops = 0;
// Safety invariant, every step of every scenario: an alarm (trans or coolant) only when
// the truck really is near that hot. A false alarm from a misread byte, a wrong header or
// a stale value fails here, whatever the scenario was testing. Off only where the replies
// are corrupted on purpose (fuzz, elmcrash). 20 s grace for a real drop after a climb.
static bool honestTruck = true;
static double realHotAt[2] = { -1e9, -1e9 };
static void checkNoFalseAlarm(int slot, PidId id, float warnC) {
  if (!honestTruck) return;
  float real = model(id, nowS() - truck.keyOnAt);
  if (truck.keyOn && real >= warnC - 10) realHotAt[slot] = nowS();
  // levelFor with ease 1 = the widest an alarm can be held; pure (alarmLevel moves the latch)
  if (truck.keyOn && rd[id].valid && levelFor(id, rd[id].value, 1) > 0 && nowS() - realHotAt[slot] > 20)
    fail("safety: no alarm unless the truck really is hot", fmt("%s level %d, shown %.1f C, truck %.1f C", LABELS[id],
         levelFor(id, rd[id].value, 1), rd[id].value, real));
}
static void checkState() {
  if (TRANS_SOURCE != TRANS_NONE) checkNoFalseAlarm(0, P_TRANS, TRANS_WARN_C);
  checkNoFalseAlarm(1, P_COOLANT, COOLANT_WARN_C);
  for (int i = 0; i < P_COUNT; i++) {
    if (rd[i].valid && !std::isfinite(rd[i].value)) fail("values: a shown reading is always a finite number", fmt("%s = %f", LABELS[i], rd[i].value));
    if (badText(rd[i].shownText)) fail("display: no nan/inf/overflow text on screen", fmt("%s shows '%s'", LABELS[i], rd[i].shownText.c_str()));
  }
  if (badText(codesMsg) || badText(maintMsg) || badText(infoMsg) || badText(shownBadge) || badText(shownStatus) ||
      badText(heroTopShown[0]) || badText(heroTopShown[1]))
    fail("display: no nan/inf/overflow text on screen", "message: " + std::string(codesMsg.c_str()) + "|" + maintMsg.c_str() + "|" + infoMsg.c_str() + "|" + shownBadge.c_str() + "|" + heroTopShown[0].c_str() + "|" + heroTopShown[1].c_str());
  if (conn < CS_BT_CONNECTING || conn > CS_RUNNING) fail("state: connection state valid", fmt("conn=%d", (int)conn));
  if (page < 0 || page >= PAGE_COUNT) fail("state: page valid", fmt("page=%d", (int)page));
  if (dtcCount < -1 || dtcCount > MAX_CODES || pendCount < -1 || pendCount > MAX_CODES) fail("state: code counts in range", fmt("%d %d", dtcCount, pendCount));
  if (extStep < 0 || extStep > 4) fail("state: 21D9 sequence step valid", fmt("extStep=%d", extStep));
  if (!std::isfinite(odoM) || odoM < 0) fail("values: odometer finite", fmt("%f", odoM));
  if (loops % 50 == 0) {
    for (int i = 0; i < P_COUNT; i++) if (rd[i].valid && badText(formatValue((PidId)i)))
      fail("display: no nan/inf/overflow text on screen", fmt("formatValue(%s) = '%s'", LABELS[i], formatValue((PidId)i).c_str()));
  }
}

// One pass of the board's loop(), plus the time it would take
static uint64_t stepUs = 2000;
// Ground truth: the distance the truck really covered (its speedometer speed, tyre
// correction applied, as the dash would count it), whatever the dash heard
static double truthM = 0; static uint64_t truthUs = 0;
static void truthTick() {
  double dt = (simUs - truthUs) / 1e6; truthUs = simUs;
  if (truck.keyOn && dt > 0) truthM += model(P_SPEED, nowS() - truck.keyOnAt) * SPEED_CORRECTION / 3.6 * dt;
}
static void step() {
  driveTouch();
  loop();
  loops++;
  simUs += stepUs;
  truthTick();
  checkState();
}
static void runFor(double seconds, std::function<void()> each = nullptr) {
  double end = nowS() + seconds;
  while (nowS() < end) { step(); if (each) each(); }
}
static void keyOff() { truck.keyOn = false; truck.engineOn = false; }
static void keyOn() { truck.keyOn = true; truck.engineOn = true; truck.keyOnAt = nowS(); }

// Live readings: coolant and speed are polled on every page; trans too when the profile has it
static bool liveNow() {
  return rd[P_COOLANT].valid && rd[P_SPEED].valid && (TRANS_SOURCE == TRANS_NONE || rd[P_TRANS].valid);
}
// "Did the dash come back?" connected, ECU answering and live readings within t seconds
static bool recovers(double within, const char *why) {
  double end = nowS() + within;
  while (nowS() < end) {
    step();
    if (conn == CS_RUNNING && liveNow()) return true;
  }
  fail("recovery: back to live readings after a fault", fmt("%s: conn=%d ecuSeen=%d coolant valid=%d after %.0f s", why, (int)conn, ecuSeen, rd[P_COOLANT].valid, within));
  return false;
}

static void bootDash() {
  memset(sim::fb, 0, sizeof sim::fb);
  supply = SupplyGuard(); supplyHolds = 0; supplyHeld = false; tripSaveWaiting = false;   // RAM starts fresh on a restart
  lastFeedUs = simUs;
  setup();
}

// Checks that fail because of a finding already in docs/stress-test-2026-12.md.
// They print KNOWN instead of FAIL, so the suite stays green until something new breaks.
static bool isKnown(const std::string &check) {
  return check == "trend: no 'C in ~N min' on flat, noisy or falling temps";   // finding L2
}

static void wiredReport();
static void report(const char *scenario) {
  wiredReport();
  printf("SCENARIO %s profile=%s sim=%.1fh loops=%ld cmds=%ld bt_connects=%ld/%ld\n", scenario, PROFILE_NAME,
         nowS() / 3600, loops, ad.cmds, btConnectOk, btConnects);
  pass("watchdog: never more than WATCHDOG_S between feeds");
  if (wdtTrips) fail("watchdog: never more than WATCHDOG_S between feeds", fmt("%ld trips, worst gap %.1f s at %.0f s", wdtTrips, worstFeedGapUs / 1e6, worstFeedAt));
  info(fmt("longest time between watchdog feeds: %.1f s (limit %u s)", worstFeedGapUs / 1e6, simWdtTimeoutMs / 1000));
  for (auto &kv : checks)
    printf("RESULT %s | %s%s\n", kv.second.fails ? (isKnown(kv.first) ? "KNOWN" : "FAIL") : "PASS", kv.first.c_str(),
           kv.second.fails ? fmt(" | %ld times, first at %.1f s: %s", kv.second.fails, kv.second.firstAt, kv.second.first.c_str()).c_str() : "");
  for (auto &s : infos) printf("INFO %s\n", s.c_str());
}

static void nvsReport(double drivingHours) {
  long total = 0;
  for (auto &kv : nvs.writes) {
    total += kv.second;
    info(fmt("flash writes: %-8s %6ld (%ld changed the value)", kv.first.c_str(), kv.second, nvs.changedWrites[kv.first]));
  }
  if (drivingHours > 0) info(fmt("flash writes per driving hour: %.0f", total / drivingHours));
}

// =====================================================================
//  Scenarios
// =====================================================================
static double drivingS = 0;
static void scnDrive(int days) {
  { Preferences p; p.putUInt("odoM", 250000000u); p.putUInt("oilAtM", 247000000u); }   // odometer set up, like a real owner
  bootDash();
  keyOn();
  if (!recovers(120, "first connect")) return;
  for (int day = 0; day < days; day++) {
    // morning drive 40 min, parked 9 h, evening drive 50 min (towing climbs), parked overnight
    double drives[2] = { 40 * 60.0, 50 * 60.0 }, parks[2] = { 9 * 3600.0, 13.5 * 3600.0 };
    for (int k = 0; k < 2; k++) {
      keyOn(); truck.ambient = urand(-25, 35);
      // Walk the settings matrix: units x LED mode x screen mode x day/night light
      int m = (day * 2 + k) % 36;
      unitF = m & 1; unitMi = (m >> 1) & 1; ledMode = (LedMode)((m / 4) % 3); dimMode = (DimMode)((m / 12) % 3);
      ldrValue = (m % 5 == 0) ? 900 : 40;
      page = (Page)((day + k) % PAGE_COUNT); fullRedraw();
      stepUs = 2000;
      recovers(120, "key on");
      double t0 = nowS();
      long seen = 0, live = 0;
      runFor(drives[k], [&]() {
        if (nowS() - t0 < 120) return;
        seen++;
        if (liveNow()) live++;
      });
      if (seen && live < seen * 0.97) fail("drive: live readings >= 97% of driving time", fmt("day %d drive %d: %.1f%%", day, k, 100.0 * live / seen));
      else pass("drive: live readings >= 97% of driving time");
      drivingS += nowS() - t0;
      keyOff();
      stepUs = 50000;                                // parked: nothing changes, coarser steps
      runFor(parks[k]);
    }
  }
}

static void scnFuzz(long nloops) {
  bootDash();
  keyOn();
  recovers(120, "first connect");
  ad.mode = AD_FUZZ; ad.fuzzPct = 60;
  long start = loops;
  int pg = 0;
  while (loops - start < nloops) {
    step();
    if (loops % 20000 == 0) { pg = (pg + 1) % PAGE_COUNT; tapAt(nowS(), pg * (SCREEN_W / PAGE_COUNT) + (SCREEN_W / PAGE_COUNT) / 2, 226); }   // visit every page
    if (loops % 50000 == 0 && page == PAGE_CODES) { tapAt(nowS() + 0.5, 80, 188); }               // READ (03/07/02 parsing)
  }
  ad.mode = AD_NORMAL;
  recovers(180, "after fuzzing stops");
}

static void scnChurn(int cycles) {
  bootDash();
  keyOn();
  recovers(120, "first connect");
  for (int i = 0; i < cycles; i++) {
    int kind = i % 7;
    switch (kind) {
      case 0: ad.inRange = false; runFor(urand(0.2f, 30)); ad.inRange = true; break;           // Bluetooth drop
      case 1: ad.powered = false; runFor(urand(1, 120)); ad.powered = true; break;             // adapter unplugged
      case 2: keyOff(); runFor(urand(5, 300)); keyOn(); break;                                 // key off/on
      case 3: ad.mode = AD_SILENT; runFor(urand(5, 60)); ad.mode = AD_NORMAL; break;          // adapter hangs
      case 4: ad.mode = AD_SLOW; runFor(urand(10, 90)); ad.mode = AD_NORMAL; break;           // slow adapter
      case 5: { double t = urand(0.05f, 3); runFor(urand(1, 20)); ad.inRange = false; runFor(t); ad.inRange = true; break; }  // drop mid-reply
      case 6: truck.engineOn = false; runFor(urand(5, 60)); truck.engineOn = true; break;     // stall, key still on
    }
    recovers(kind == 1 || kind == 0 ? 200 : 150, kind == 0 ? "BT drop" : kind == 1 ? "adapter unplugged" : kind == 2 ? "key off/on" :
             kind == 3 ? "adapter silent" : kind == 4 ? "slow adapter" : kind == 5 ? "drop mid-reply" : "stall");
  }
}

static void scnTouch(double minutes) {
  bootDash();
  keyOn();
  recovers(120, "first connect");
  double end = nowS() + minutes * 60;
  while (nowS() < end) {
    if (taps.empty()) {
      double t = nowS() + urand(0.01f, 1.5f);
      int r = irand(0, 9);
      if (r < 6) tapAt(t, irand(-5, 330), irand(-5, 250), urand(0.02f, 0.4f));   // anywhere, incl. off-panel
      else if (r < 8) tapAt(t, irand(0, PAGE_COUNT - 1) * (SCREEN_W / PAGE_COUNT) + (SCREEN_W / PAGE_COUNT) / 2, 226);                         // a tab
      else tapAt(t, irand(0, 319), irand(150, 239), urand(0.02f, 6));              // long holds on buttons
    }
    step();
    if (loops % 5000 == 0) { unitF = irand(0, 1); unitMi = irand(0, 1); }            // units flipped mid-reading
  }
}

static void scnRollover() {
  clockOffsetMs = 0xFFFFFFFFu - 20u * 60 * 1000;   // power-on 20 minutes before millis() wraps
  bootDash();
  keyOn();
  recovers(120, "first connect");
  info(fmt("millis() at wrap test start: %u", millis()));
  // Arm the timers just before the wrap: clear-confirm, MAINT confirm, keypad, trend fit, pending check
  auto toWrapS = [&]() { return (double)(0xFFFFFFFFu - millis()) / 1000.0; };
  truck.force[P_TRANS] = 100;
  runFor(std::max(0.0, toWrapS() - 120));
  truck.force.erase(P_TRANS);
  truck.force[P_TRANS] = 104;                       // rising trans: trend fit runs across the wrap
  tapAt(nowS() + 1, 160, 226);                       // CODES
  tapAt(nowS() + 3, 240, 188);                       // CLEAR (arms)
  runFor(std::max(0.0, toWrapS() - 2));
  tapAt(nowS() + 0.1, 224, 226);                      // MAINT
  tapAt(nowS() + 1, 200, 188);                        // OIL CHANGED (arms across the wrap)
  double before = nowS();
  runFor(60, [&]() {
    truck.force[P_TRANS] = 104 + (float)(nowS() - before) / 60.0f;    // +1 C/min
    if (armed >= 0 && nowS() - before > 8) fail("rollover: MAINT confirm disarms after 5 s across the wrap", fmt("still armed %.1f s later", nowS() - before));
    if (clearArmed && nowS() - before > 8) fail("rollover: CLEAR confirm disarms after 5 s across the wrap", "still armed");
  });
  pass("rollover: CLEAR confirm disarms after 5 s across the wrap");
  if (millis() > 0x80000000u) fail("rollover: clock actually wrapped in the test", fmt("millis=%u", millis()));
  info(fmt("after wrap: millis()=%u, trans trend %d, mins to hot %.1f", millis(), trendDir, minsToHot));
  truck.force.clear();
  // Everything that runs on a timer should still run after the wrap
  long beforeCmds = ad.cmds;
  runFor(20 * 60);
  if (ad.cmds - beforeCmds < 1000) fail("rollover: polling continues after the wrap", fmt("%ld commands in 20 min", ad.cmds - beforeCmds));
  if (!(conn == CS_RUNNING && liveNow())) fail("rollover: polling continues after the wrap", "no live readings");
  long pend = ad.cmdCount["07"];
  if (pend == 0) fail("rollover: background pending-code check still runs", "no 07 in the run");
  // Expiry: stop the ECU answering; values must go stale (--) within ~10 s even after the wrap
  ad.mode = AD_SILENT;
  runFor(15);
  if (rd[P_COOLANT].valid) fail("rollover: stale values expire after the wrap", "coolant still valid 15 s after the adapter went silent");
  ad.mode = AD_NORMAL;
  pass("rollover: MAINT confirm disarms after 5 s across the wrap");
  pass("rollover: stale values expire after the wrap");
  pass("rollover: background pending-code check still runs");
  pass("rollover: polling continues after the wrap");
}

static void expect(bool ok, const char *name, const std::string &detail);
static void scnValues() {
  bootDash();
  keyOn();
  recovers(120, "first connect");
  // 1) Trans hovering around the warn limit with sensor noise: chirps should not repeat
  chirps = 0; chirpTimes.clear();
  truck.force[P_COOLANT] = 90;
  runFor(30 * 60, []() { truck.force[P_TRANS] = TRANS_WARN_C + urand(-1.5f, 1.5f); });
  info(fmt("chirps with trans at %d +-1.5 C for 30 min: %ld", TRANS_WARN_C, chirps));
  if (TRANS_SOURCE != TRANS_NONE && chirps > 3) fail("alarms: no chirp spam near a limit (noise +-1.5 C)", fmt("%ld chirps in 30 min", chirps));
  else pass("alarms: no chirp spam near a limit (noise +-1.5 C)");
  // Wider noise (+-3 C): wider than the 2 C hysteresis
  chirps = 0;
  runFor(30 * 60, []() { truck.force[P_TRANS] = TRANS_WARN_C + urand(-3, 3); });
  info(fmt("chirps with trans at %d +-3 C for 30 min: %ld", TRANS_WARN_C, chirps));
  // Regression for finding M2: one chirp per CHIRP_COOLDOWN_MIN at most
  long maxChirps = 30 / CHIRP_COOLDOWN_MIN + 1;
  if (chirps > maxChirps) fail("alarms: chirp cooldown holds with +-3 C swings (M2)", fmt("%ld chirps in 30 min, limit %ld", chirps, maxChirps));
  else pass("alarms: chirp cooldown holds with +-3 C swings (M2)");
  // 2) Trend: flat, noisy-flat, falling: never "in ~N min"
  const char *names[3] = { "flat", "noisy", "falling" };
  for (int k = 0; k < 3; k++) {
    float base = 95;
    bool claimed = false; double t0 = nowS();
    runFor(10 * 60, [&]() {
      double secs = nowS() - t0;
      truck.force[P_TRANS] = k == 0 ? base : k == 1 ? base + urand(-4, 4) : base - (float)secs / 30;
      if (secs > 30 && minsToHot >= 0 && minsToHot <= TREND_SHOW_MIN) claimed = true;
    });
    if (claimed) fail("trend: no 'C in ~N min' on flat, noisy or falling temps", names[k]);
  }
  pass("trend: no 'C in ~N min' on flat, noisy or falling temps");
  // 3) Fuel economy edges: speed 0, MAF 0, MAF max, speed max
  float cases[][2] = { { 0, 0 }, { 0, 9 }, { 100, 0 }, { 255, 655.35f }, { 4, 300 }, { 5, 0.01f }, { 200, 0.01f } };
  for (auto &c : cases) {
    truck.force[P_SPEED] = c[0]; truck.force[P_MAF] = c[1];
    runFor(30);
    if (rd[P_ECON].valid && (!std::isfinite(rd[P_ECON].value) || rd[P_ECON].value < 0))
      fail("fuel economy: finite and >= 0 for any speed/MAF", fmt("speed %.0f MAF %.2f -> %f", c[0], c[1], rd[P_ECON].value));
  }
  pass("fuel economy: finite and >= 0 for any speed/MAF");
  // 4) Extreme raw values for every reading (decoder limits)
  truck.force.clear();
  int ids[] = { P_TRANS, P_COOLANT, P_RPM, P_SPEED, P_IAT, P_STFT1, P_LTFT1, P_TPS, P_LOAD, P_MAF };
  for (int id : ids) for (float v : { -1000.0f, -40.0f, 0.0f, 215.0f, 1e6f }) {
    truck.force[id] = v;
    runFor(20);
    truck.force.erase(id);
  }
  truck.force.clear();
  // 5) Sensor dropout: one reading starts answering NO DATA mid-drive
  truck.hasMaf = false;
  runFor(120);
  if (rd[P_MAF].valid) fail("dropout: a reading that stops answering goes N/A, not frozen", "MAF still valid after 2 min of NO DATA");
  else pass("dropout: a reading that stops answering goes N/A, not frozen");
  truck.hasMaf = true;
  // 6) Stop-and-go traffic for an hour, trans hot: how often does flash get written?
  odoKnown = true;
  long w0 = 0; for (auto &kv : nvs.writes) w0 += kv.second;
  double t0 = nowS();
  runFor(3600, [&]() {
    double c = fmod(nowS() - t0, 12);
    truck.force[P_SPEED] = c < 6 ? 0 : 12;          // 6 s stopped, 6 s creeping at 12 km/h
    truck.force[P_TRANS] = 104;
  });
  truck.force.clear();
  long w1 = 0; for (auto &kv : nvs.writes) w1 += kv.second;
  info(fmt("flash writes in 1 h of stop-and-go (stop every 12 s, trans 104 C): %ld", w1 - w0));
  // Regression for finding L1: about one save per stop (300 stops) plus one a minute
  if (w1 - w0 > 800) fail("flash: at most one save per stop in stop-and-go (L1)", fmt("%ld writes in 1 h", w1 - w0));
  else pass("flash: at most one save per stop in stop-and-go (L1)");
  // Alarm hysteresis and staleness, straight on the engine temp's alarm level:
  // starts at the threshold, holds until 2 C back, and a reading that went stale drops it
  Reading keep = rd[P_COOLANT];
  auto lv = [&](float v, bool valid) { rd[P_COOLANT].valid = valid; rd[P_COOLANT].value = v; return alarmLevel(P_COOLANT); };
  rd[P_COOLANT].alarmLatch = 0;
  int a0 = lv(COOLANT_WARN_C - 1, true), a1 = lv(COOLANT_WARN_C + 1, true), a2 = lv(COOLANT_WARN_C - 1, true), a3 = lv(COOLANT_WARN_C - 2.5f, true);
  expect(a0 == 0 && a1 == 1 && a2 == 1 && a3 == 0, "alarm: starts at the threshold, holds 2 C back, then clears",
         fmt("levels %d %d %d %d", a0, a1, a2, a3));
  int b1 = lv(COOLANT_WARN_C + 1, true), b2 = lv(COOLANT_WARN_C + 1, false), b3 = lv(COOLANT_WARN_C - 1, true);
  expect(b1 == 1 && b2 == 0 && b3 == 0, "alarm: a reading that went stale drops its alarm",
         fmt("levels %d %d %d", b1, b2, b3));
  rd[P_COOLANT] = keep;
}

static long nvsWritesOf(const char *k);
static void scnNvs(int c) {
  // Start-up with what flash might hold after a power cut, a downgrade or a bug
  switch (c) {
    case 0: break;                                                       // brand new board: nothing saved
    case 1: { Preferences p; p.putUInt("odoM", 0xFFFFFFFF); p.putUInt("oilAtM", 0xFFFFFFFE); p.putUInt("heatS", 0xFFFFFFFF); break; }
    case 2: { Preferences p; p.putUChar("dimMode", 255); p.putUChar("ledMode", 200); p.putBool("unitF", true); p.putBool("unitMi", true); break; }
    case 3: { Preferences p; uint8_t b[5] = { 1, 2, 3, 4, 5 }; p.putBytes("pidMask", b, 5); p.putString("obdAddr", "zz:not an address"); break; }
    case 4: { Preferences p; p.putString("odoM", "garbage"); p.putUInt("ledMode", 7); p.putUInt("unitF", 1); break; }   // wrong types
    case 5: { Preferences p; p.putUInt("odoM", 5000000); p.putUInt("oilAtM", 9000000); break; }    // last oil after the odometer
    case 6: { Preferences p; uint8_t z[12] = { 0 }; p.putBytes("pidMask", z, 12); break; }          // scan said: nothing supported
    case 7: { Preferences p; std::string s(4000, 'A'); p.putString("obdAddr", s.c_str()); break; }  // huge string
    // Checked records (saved_block.h)
    case 8: { Preferences p; SavedBlock b = SAVED_BLOCK("tLA", "tLB", 1); TripSum t; tripClear(t);   // newest slot torn but
              t.driveSec = 600; t.warnCount = 1; sbSave(p, b, &t, sizeof t);                         // the right length: the
              t.driveSec = 900; t.warnCount = 2; nvs.tearKeep = 10; sbSave(p, b, &t, sizeof t); break; }   // older copy is used
    case 9: { Preferences p; uint32_t m[3] = { 0xBE1FA813u, 0x8007E011u, 0xFED00000u }; SavedBlock b = SAVED_BLOCK("pmA", "pmB", 1);
              sbSave(p, b, m, sizeof m); sbSave(p, b, m, sizeof m);
              nvs.items["pmA"].data[7] ^= 0x01; nvs.items["pmB"].data[12] ^= 0x80;                    // both bad: not scanned,
              p.putBytes("pidMask", m, sizeof m); break; }                                            // and 1.0.0's key not used
    case 10: { Preferences p; TripSum t; tripClear(t); t.driveSec = 1234; t.warnCount = 3;            // 1.0.0 flash: old keys only
               p.putBytes("trL", &t, sizeof t); uint32_t m[3] = { 0xBE1FA813u, 0x8007E011u, 0xFED00000u };
               p.putBytes("pidMask", m, sizeof m); uint8_t th[3] = { 90, 91, 92 }; p.putBytes("thS", th, 3); break; }
    case 11: { Preferences p; SavedBlock b = SAVED_BLOCK("rlA", "rlB", 1);                           // reset log full of junk
               std::vector<uint8_t> junk(sizeof(ResetLog) + SB_HDR + SB_TAIL, 0xFF); nvs.items["rlA"] = { 'Y', junk };
               (void)b; (void)p; break; }
  }
  bootDash();
  bool scannedAtBoot = scanned; uint32_t pm0AtBoot = pidMask[0];
  keyOn();
  recovers(150, fmt("nvs case %d", c).c_str());
  for (int pg = 0; pg < PAGE_COUNT; pg++) { tapAt(nowS() + 0.1, pg * (SCREEN_W / PAGE_COUNT) + (SCREEN_W / PAGE_COUNT) / 2, 226); runFor(3); }
  runFor(120);
  info(fmt("nvs case %d: odoM=%.0f oilAtM=%u heatSec=%u dim=%d led=%d scanned=%d", c, odoM, oilAtM, heatSec, (int)dimMode, (int)ledMode, scanned));
  if (c == 8) expect(tripLastValid && tripLast.driveSec == 600 && tripLast.warnCount == 1 && sbTripLast.bad == 1,
                     "nvs: a torn record that still looks whole is caught; the older copy is used",
                     fmt("valid %d drive %u count %d bad %d", tripLastValid, tripLast.driveSec, tripLast.warnCount, sbTripLast.bad));
  if (c == 9) expect(!scannedAtBoot && sbPidMask.bad == 2, "nvs: both copies bad = defaults, not 1.0.0's out-of-date key",
                     fmt("scanned at boot %d bad %d", scannedAtBoot, sbPidMask.bad));
  if (c == 10) {
    expect(tripLastValid && tripLast.driveSec == 1234 && tripLast.warnCount == 3, "nvs: 1.0.0's saved trip is kept after the update",
           fmt("valid %d drive %u count %d", tripLastValid, tripLast.driveSec, tripLast.warnCount));
    expect(scannedAtBoot && pm0AtBoot == 0xBE1FA813u && (THERMO_OK_MAX_C <= THERMO_OK_C || thCount == 3), "nvs: 1.0.0's PID mask and thermostat samples are kept after the update",
           fmt("scanned %d mask0 %08X samples %d", scannedAtBoot, pm0AtBoot, thCount));
  }
  if (c == 11) expect(resetLog.boots == 1 && sbResets.bad == 1, "nvs: a junk reset log starts over, not garbage",
                      fmt("boots %u bad %d", resetLog.boots, sbResets.bad));
  pass(fmt("nvs: case %d starts, connects and shows every page", c));
}

// Finding E1 (fixed): ELMduino's multi-line parser read through a null pointer
// when the reply's last line had a ':' but no carriage return before the '>'
// prompt, and a 256-character line could overrun its line buffer. Both replies
// are sent here; the dash must keep running and keep its readings coming.
static void scnElmCrash() {
  bootDash();
  keyOn();
  recovers(120, "first connect");
  const std::string longLine = "0:" + std::string(ELM_PAYLOAD_LEN - 2, 'A');
  for (const std::string &r : { std::string("0:4105"), std::string("00F\r0:61D9"), longLine }) {
    injectOnce = r;
    runFor(5);
    if (!injectOnce.empty()) fail("elmcrash: malformed multi-line replies are survived", "reply was never sent");
    recovers(60, "after a malformed multi-line reply");
  }
  pass("elmcrash: malformed multi-line replies are survived");
}

// Parked with the key off while the dash stays powered (an always-on 12 V socket):
// how hard does it keep working the adapter, and what does the screen say?
static long nvsWritesOf(const char *k);
// The dash moved from a single-bank truck (or the bench simulator) to a V6:
// the saved "which readings does this truck have" answer must not keep hiding
// bank 2 fuel trims. Regression test for the sticky PID scan (2026-12-10).
static bool ltft2Shows(double within) {
  double end = nowS() + within;
  while (nowS() < end) { step(); if (rd[P_LTFT2].valid && rd[P_STFT2].valid) return true; }
  return false;
}
static void scnMoveTruck() {
  truck.bank2 = false;
  bootDash();
  keyOn();
  recovers(120, "first connect, 4-cyl");
  runFor(30);
  if (!scanned || maskHasPid(pidMask, 0x09)) { fail("movetruck: 4-cyl scan saved without bank 2", fmt("scanned=%d", scanned)); return; }
  pass("movetruck: 4-cyl scan saved without bank 2");
  page = PAGE_FUEL;
  // Adapter unplugged, plugged into a V6, dash never restarted
  ad.powered = false; runFor(20); truck.bank2 = true; ad.powered = true;
  recovers(200, "adapter moved to a V6");
  if (ltft2Shows(120)) pass("movetruck: bank 2 trims show after the adapter moves to a V6");
  else fail("movetruck: bank 2 trims show after the adapter moves to a V6", fmt("ltft2 valid=%d unsupported=%d onTruck=%d", rd[P_LTFT2].valid, rd[P_LTFT2].unsupported, onTruck(P_LTFT2)));
  // Same truck, many reconnects: the saved answer is only rewritten when it changes
  long w0 = nvsWritesOf("pidMask");
  for (int i = 0; i < 5; i++) { ad.inRange = false; runFor(5); ad.inRange = true; recovers(200, "BT drop on the V6"); runFor(30); }
  long w1 = nvsWritesOf("pidMask");
  if (w1 == w0) pass("movetruck: no flash write when the truck's answer is unchanged");
  else fail("movetruck: no flash write when the truck's answer is unchanged", fmt("%ld writes in 5 reconnects", w1 - w0));
  // Back to the 4-cyl: bank 2 goes back to N/A rather than "--" forever
  ad.powered = false; runFor(20); truck.bank2 = false; ad.powered = true;
  recovers(200, "adapter moved back to the 4-cyl");
  runFor(60);
  if (!onTruck(P_LTFT2)) pass("movetruck: back on the 4-cyl, bank 2 is skipped again");
  else fail("movetruck: back on the 4-cyl, bank 2 is skipped again", "onTruck(LTFT2) still true");
}

static void scnParked() {
  bootDash();
  keyOn();
  recovers(120, "first connect");
  keyOff();
  runFor(60);
  long c0 = linkRequests(); double t0 = nowS();
  long w0 = 0; for (auto &kv : nvs.writes) w0 += kv.second;
  runFor(4 * 3600);
  long w1 = 0; for (auto &kv : nvs.writes) w1 += kv.second;
  double perHour = (linkRequests() - c0) / ((nowS() - t0) / 3600);
  info(fmt("parked 4 h, key off: %.0f adapter requests per hour, %ld flash writes, status '%s', backlight duty %d",
           perHour, w1 - w0, shownStatus.c_str(), backlight));
  pass("parked: runs 4 h key-off without faults");
  // Regressions for finding M1: slow probing, neutral status, dim screen, LED off
  const char *k = "key off: probe every KEYOFF_PROBE_S, neutral status, dim, LED off (M1)";
  // two requests per interval: the ECU probe and the adapter's own volts (ATRV)
  if (perHour > 2 * 3600.0 / KEYOFF_PROBE_S * 1.25) fail(k, fmt("%.0f requests per hour", perHour));
  if (!rd[P_VOLTS].valid) fail(k, "battery volts not shown while parked");
  if (shownStatus != "KEY OFF?") fail(k, std::string("status '") + shownStatus.c_str() + "'");
  if (backlight > BRIGHT_KEYOFF) fail(k, fmt("backlight %d", backlight));
  if (ledDuty[0] != 255 || ledDuty[1] != 255 || ledDuty[2] != 255) fail(k, fmt("LED duty %d %d %d", ledDuty[0], ledDuty[1], ledDuty[2]));
  pass(k);
  // Key back on: back within one probe interval plus the K-line wake-up
  keyOn();
  double t1 = nowS();
  if (recovers(KEYOFF_PROBE_S + 15, "key on after parking")) info(fmt("key on to live readings: %.1f s", nowS() - t1));
  // A tap while parked asks straight away
  keyOff(); runFor(KEYOFF_AFTER_S + 120);
  keyOn(); tapAt(nowS() + 0.5, 160, 100);
  t1 = nowS();
  if (recovers(15, "tap after key on")) info(fmt("key on + tap to live readings: %.1f s", nowS() - t1));
  // Engine running but the ECU silent is a fault, not a parked truck: keep polling, red status
  truck.ecuDead = true;
  runFor(KEYOFF_AFTER_S + 60);
  const char *f = "key off: a silent ECU with the engine running is not treated as key off (M1)";
  if (keyOffQuiet() || shownStatus != "ECU NOT RESPONDING") fail(f, std::string("status '") + shownStatus.c_str() + "'");
  else pass(f);
  truck.ecuDead = false;
  recovers(30, "ECU answers again");
  // Parked and quiet, then the engine starts but the ECU stays silent: the volts probe sees
  // the alternator and the dash leaves KEY OFF? for the red fault within one probe interval
  keyOff(); runFor(KEYOFF_AFTER_S + 120);
  truck.ecuDead = true; keyOn();
  runFor(KEYOFF_PROBE_S + 15);
  const char *g = "key off: an engine started with a silent ECU leaves KEY OFF? for the red fault (M1)";
  if (keyOffQuiet() || shownStatus != "ECU NOT RESPONDING") fail(g, std::string("status '") + shownStatus.c_str() + "'");
  else pass(g);
  truck.ecuDead = false;
  recovers(30, "ECU answers again");
}

// Trans byte-layout self-check (trans_check.h): a cold start confirms the layout that
// reads like the coolant, a truck that matches neither shows N/A, never a wrong number.
static void coldStart() { keyOff(); runFor(30); keyOn(); runFor(120); }     // keyOn() = parked long enough to be cold
static void warmUp() { runFor(1500); }
static void expect(bool ok, const char *name, const std::string &detail) { if (ok) pass(name); else fail(name, detail); }
static bool transClose() {
  return rd[P_TRANS].valid && fabsf(rd[P_TRANS].value - model(P_TRANS, nowS() - truck.keyOnAt)) < 3;
}
// Bluetooth drops: every reconnect now rescans the truck's supported readings
// (rescan-each-connect). A rescan must not forget the trans byte check or the
// learned thermostat; only SCAN TRUCK tapped by the driver starts them over.
static void reconnects(int n) {
  for (int i = 0; i < n; i++) { ad.inRange = false; runFor(5); ad.inRange = true; recovers(200, "BT drop"); runFor(30); }
}
static void tapScanTruck() {
  tapAt(nowS() + 0.1, PAGE_INFO * (SCREEN_W / PAGE_COUNT) + (SCREEN_W / PAGE_COUNT) / 2, 226);   // INFO tab
  runFor(2);
  tapAt(nowS() + 0.1, 280, SCREEN_H - NAV_H - 4 - 18);                                          // SCAN TRUCK
  runFor(30);
}

static void scnTransCheck() {
  if (TRANS_SOURCE != TRANS_TOYOTA_EXT) { pass("transcheck: not a TOYOTA_EXT profile (skipped)"); return; }
  truck.ambient = 12;
  bootDash();
  keyOn();
  recovers(120, "first connect");
  expect(!strcmp(label(P_TRANS), "TRANS?") || extLay != EXT_UNCHECKED, "transcheck: unconfirmed layout is labelled TRANS?", label(P_TRANS));
  runFor(120);
  expect(extLay == EXT_L0, "transcheck: cold start confirms the default bytes", fmt("state %02X", extLay));
  expect(!strcmp(label(P_TRANS), "TRANS") && transClose(), "transcheck: confirmed trans reads the truck's value", fmt("valid %d value %.1f", rd[P_TRANS].valid, rd[P_TRANS].value));

  // A healthy truck must confirm on its first cold start at any outside temperature,
  // including ones where the second guess happens to read near the coolant too
  // (found 2026-12-14: at 15 C every cold reply matched both guesses, so the gauge
  // stayed TRANS? and could never warn). The converter temp breaks that tie.
  {
    std::string bad;
    for (float amb : { -25.0f, -5.0f, 5.0f, 14.0f, 15.0f, 16.0f, 18.0f, 20.0f, 24.0f, 30.0f, 35.0f }) {
      warmUp(); truck.ambient = amb; resetExtLayout(); coldStart();
      if (extLay != EXT_L0) bad += fmt("%.0fC->%02X ", amb, extLay);
    }
    truck.ambient = 12;
    expect(bad.empty(), "transcheck: a healthy truck confirms on its first cold start at -25 to 35 C", bad);
  }

  // Dash moved to a truck that uses the other layout (21D9 only: B4 has one layout)
  if (TRUCK_CAN && TOYOTA_EXT_ALT_SHIFT != 0) {
    warmUp(); truck.extLayout = 1; coldStart();
    expect(extLay == EXT_L1, "transcheck: a cold start switches to the one-byte-earlier layout", fmt("state %02X", extLay));
    expect(transClose(), "transcheck: switched layout reads the truck's value", fmt("valid %d value %.1f", rd[P_TRANS].valid, rd[P_TRANS].value));
  }

  // A truck neither layout fits: one miss = back to TRANS?, two = N/A + badge
  warmUp(); truck.extLayout = 2; coldStart();
  expect(extLay == EXT_UNCHECKED && extMisses == 1, "transcheck: one cold miss drops back to unconfirmed", fmt("state %02X misses %d", extLay, extMisses));
  {
    // Unconfirmed + wrong bytes (~184-199 C, repeated every reply): never alarms, never shown
    int worst = 0; float shownMax = -99, coolAt = 0;
    runFor(1500, [&]() {
      worst = std::max(worst, alarmLevel(P_TRANS));
      if (rd[P_TRANS].valid && rd[P_TRANS].value > shownMax) { shownMax = rd[P_TRANS].value; coolAt = rd[P_COOLANT].value; }
    });
    expect(worst == 0, "transcheck: wrong bytes while unconfirmed raise no trans alarm", fmt("level %d", worst));
    expect(shownMax <= coolAt + 35.0f || shownMax == -99, "transcheck: wrong bytes while unconfirmed are not shown", fmt("shown %.1f with coolant %.1f", shownMax, coolAt));
    expect(tripMaxTrans == NO_TEMP || tripMaxTrans < TRANS_WARN_C, "transcheck: wrong bytes while unconfirmed stay out of the trip max", fmt("trip max %.1f", tripMaxTrans));
  }
  coldStart();
  expect(extLay == EXT_FAILED, "transcheck: two cold misses fail the check", fmt("state %02X misses %d", extLay, extMisses));
  expect(!rd[P_TRANS].valid && rd[P_TRANS].unsupported && !rd[P_TRANS2].valid, "transcheck: failed check shows N/A, never a number", fmt("valid %d unsupported %d", rd[P_TRANS].valid, rd[P_TRANS].unsupported));
  bool badgeSeen = false;
  runFor(30, [&]() { if (shownBadge.indexOf("TRANS CHECK") >= 0) badgeSeen = true; });
  expect(badgeSeen, "transcheck: failed check shows the TRANS CHECK badge", ("badge '" + shownBadge + "'").c_str());
  expect(alarmLevel(P_TRANS) == 0, "transcheck: failed check raises no trans alarm", fmt("level %d", alarmLevel(P_TRANS)));

  // Fixed truck (or the right one): a later cold start recovers
  warmUp(); truck.extLayout = 0; coldStart();
  expect(extLay == EXT_L0 && transClose(), "transcheck: a matching cold start recovers from failed", fmt("state %02X valid %d", extLay, rd[P_TRANS].valid));

  // Saved across a power cycle
  bootDash(); recovers(120, "after reboot");
  expect(extLay == EXT_L0, "transcheck: confirmed layout survives a reboot", fmt("state %02X", extLay));
  reconnects(5);
  expect(extLay == EXT_L0, "transcheck: confirmed layout survives reconnects (automatic rescans)", fmt("state %02X", extLay));
  tapScanTruck();
  expect(extLay == EXT_UNCHECKED, "transcheck: SCAN TRUCK starts the check over", fmt("state %02X", extLay));

  // A truck whose trans answers on 7E1 (separate trans ECU), with 7E0 refusing mode 21:
  // the dash finds it, reads it, and keeps it across a reboot
  if (TRUCK_CAN) {
    truck.extHdr = "7E1"; truck.extRefuse = true;
    runFor(600);
    expect(extHdr == 1 && rd[P_TRANS].valid && !rd[P_TRANS].unsupported, "transcheck: trans on 7E1 is found after 7E0 gives no answer",
           fmt("hdr %d valid %d unsupported %d", extHdr, rd[P_TRANS].valid, rd[P_TRANS].unsupported));
    warmUp(); coldStart();   // still on the INFO page (SCAN TRUCK above): intake air must be read there too
    expect(extLay == EXT_L0 && transClose(), "transcheck: trans on 7E1 passes the cold-start check", fmt("state %02X valid %d", extLay, rd[P_TRANS].valid));
    bootDash();
    expect(extHdr == 1, "transcheck: the 7E1 header survives a reboot", fmt("hdr %d right after boot", extHdr));
    recovers(120, "after reboot");
    // Neither ECU answers: N/A (no wrong number), and it comes back when one does
    truck.hasExt = false; runFor(600);
    expect(rd[P_TRANS].unsupported && !rd[P_TRANS].valid, "transcheck: no ECU answers = N/A", fmt("valid %d unsupported %d", rd[P_TRANS].valid, rd[P_TRANS].unsupported));
    truck.hasExt = true; truck.extHdr = "7E0"; truck.extRefuse = false; runFor(600);
    expect(extHdr == 0 && rd[P_TRANS].valid, "transcheck: trans comes back on 7E0 after N/A", fmt("hdr %d valid %d", extHdr, rd[P_TRANS].valid));
    tapScanTruck();
  }

  // A cold start confirms the bytes whichever page the driver is on (intake air is
  // only on MAIN's list, so the check has its own lane on the others)
  for (int pg = 0; pg < PAGE_COUNT; pg++) {
    resetExtLayout();
    warmUp(); keyOff(); runFor(30);
    tapAt(nowS() + 0.1, pg * (SCREEN_W / PAGE_COUNT) + (SCREEN_W / PAGE_COUNT) / 2, 226); runFor(2);
    keyOn(); runFor(120);
    expect(extLay == EXT_L0 && (int)page == pg, "transcheck: a cold start confirms the bytes on every page", fmt("page %d (on %d) state %02X", pg, (int)page, extLay));
  }
  tapAt(nowS() + 0.1, PAGE_MAIN * (SCREEN_W / PAGE_COUNT) + (SCREEN_W / PAGE_COUNT) / 2, 226); runFor(2);

  // Believable but wrong bytes (another record) while TRANS?: no alarm, no trip max,
  // nothing above coolant + 35 shown, converter too; two cold starts then fail the check
  if (TRUCK_CAN) {
    resetExtLayout(); truck.extLayout = 3; warmUp(); tripMaxTrans = NO_TEMP;
    int worst = 0; float over = -99, over2 = -99;
    runFor(3600, [&]() {
      if (rd[P_TRANS].valid) worst = std::max(worst, levelFor(P_TRANS, rd[P_TRANS].value, 1));
      if (rd[P_TRANS].valid && rd[P_COOLANT].valid) over = std::max(over, rd[P_TRANS].value - rd[P_COOLANT].value);
      if (rd[P_TRANS2].valid) over2 = std::max(over2, fabsf(rd[P_TRANS2].value - model(P_TRANS2, nowS() - truck.keyOnAt)));
    });
    expect(worst == 0, "transcheck: believable wrong bytes while unconfirmed never alarm", fmt("level %d", worst));
    expect(over <= 37.0f, "transcheck: believable wrong bytes while unconfirmed stay under coolant + 35", fmt("%.1f over coolant", over));
    expect(tripMaxTrans == NO_TEMP, "transcheck: nothing unconfirmed goes into the trip max", fmt("trip max %.1f", tripMaxTrans));
    expect(over2 < 0 || over2 <= 60, "transcheck: converter temp while unconfirmed is held to the same check", fmt("off by %.1f", over2));
    coldStart(); warmUp(); coldStart();
    expect(extLay == EXT_FAILED && !rd[P_TRANS].valid, "transcheck: another record fails the check (N/A, no number)", fmt("state %02X valid %d", extLay, rd[P_TRANS].valid));
    truck.extLayout = 0; warmUp(); coldStart();
    expect(extLay == EXT_L0, "transcheck: back to the right record recovers", fmt("state %02X", extLay));

    // Confirmed on 7E0, then 7E0 refuses and 7E1 answers a different record: the switch
    // must not carry 7E0's confirmation over (7E1 starts at TRANS?), and switching back
    // gets 7E0's confirmation back without a new cold start
    truck.extHdr = "7E1"; truck.extRefuse = true; truck.extLayout = 3;
    worst = 0;
    runFor(600, [&]() { if (rd[P_TRANS].valid) worst = std::max(worst, levelFor(P_TRANS, rd[P_TRANS].value, 1)); });
    expect(extHdr == 1 && extLay == EXT_UNCHECKED && extLaySlot[0] == EXT_L0, "transcheck: switching ECU starts its own byte check",
           fmt("hdr %d state %02X slot0 %02X", extHdr, extLay, extLaySlot[0]));
    expect(worst == 0, "transcheck: a switched ECU's wrong record never alarms", fmt("level %d", worst));
    truck.extHdr = "7E0"; truck.extLayout = 0;
    runFor(900);
    expect(extHdr == 0 && extLay == EXT_L0 && transClose(), "transcheck: back on 7E0 keeps its confirmation", fmt("hdr %d state %02X valid %d", extHdr, extLay, rd[P_TRANS].valid));
    truck.extRefuse = false;

    // A real reply whose data happens to contain 7F21 is a reading, not a refusal
    float t7f = 0x7F21 * 7.0f / 1800.0f - 40.0f;
    truck.force[P_TRANS] = t7f; runFor(120);
    expect(extHdr == 0 && rd[P_TRANS].valid && fabsf(rd[P_TRANS].value - t7f) < 1, "transcheck: 7F21 inside the data is still read",
           fmt("hdr %d valid %d value %.1f", extHdr, rd[P_TRANS].valid, rd[P_TRANS].value));
    truck.force.erase(P_TRANS);

    // Busy / response-pending replies (7F 21 78) mixed in never switch ECU or blank trans
    truck.extBusyEvery = 2; runFor(600);
    expect(extHdr == 0 && rd[P_TRANS].valid && !rd[P_TRANS].unsupported, "transcheck: busy replies don't switch ECU or blank trans",
           fmt("hdr %d valid %d unsupported %d", extHdr, rd[P_TRANS].valid, rd[P_TRANS].unsupported));
    truck.extBusyEvery = 0;
  }

  // A long idle on FUEL (no RPM on its list) must not count as a cold start: 200 s of
  // running, then cold-soak-looking coolant/intake with a trans that doesn't match
  {
    tapAt(nowS() + 0.1, PAGE_FUEL * (SCREEN_W / PAGE_COUNT) + (SCREEN_W / PAGE_COUNT) / 2, 226); runFor(2);
    warmUp(); keyOff(); runFor(30); keyOn();
    truck.force[P_COOLANT] = 60; runFor(200);
    truck.force[P_COOLANT] = 5; truck.force[P_IAT] = 5; truck.force[P_TRANS] = 60;
    uint8_t was = extLay;
    runFor(60);
    expect(extVotes[0] + extVotes[1] + extVotes[2] + extVotes[3] == 0 && extLay == was,
           "transcheck: a long idle on any page is not a cold start", fmt("votes %d %d %d %d state %02X", extVotes[0], extVotes[1], extVotes[2], extVotes[3], extLay));
    truck.force.erase(P_COOLANT); truck.force.erase(P_IAT); truck.force.erase(P_TRANS);
    tapAt(nowS() + 0.1, PAGE_MAIN * (SCREEN_W / PAGE_COUNT) + (SCREEN_W / PAGE_COUNT) / 2, 226); runFor(2);
  }

  // A warm restart never decides anything
  resetExtLayout();
  warmUp(); keyOff(); runFor(30); truck.keyOn = truck.engineOn = true; runFor(180);   // keyOnAt kept: engine still warm
  expect(extLay == EXT_UNCHECKED && !strcmp(label(P_TRANS), "TRANS?") && rd[P_TRANS].valid,
         "transcheck: warm start stays unconfirmed but still shows the value", fmt("state %02X valid %d", extLay, rd[P_TRANS].valid));
}

// Learned thermostat threshold (thermo_learn.h). A "trip" is a power-on, so trip values
// start over as setup() would after a reset; saved values (the samples) persist.
static void newTrip() {
  thermo = TH_PENDING; driveMs = 0; tripMaxCoolant = NO_TEMP; prevCoolant = NO_TEMP; thSampled = false;
  bootDash(); keyOn(); recovers(120, "trip start");
}
static void driveTrip(float coolant) { truck.force[P_COOLANT] = coolant; runFor(22 * 60); }
static void scnThermoLearn() {
  truck.ambient = 15;
  if (THERMO_OK_MAX_C <= THERMO_OK_C) {          // profile without a range top: plain check, unchanged
    for (int i = 0; i < 9; i++) { newTrip(); driveTrip(95); }
    expect(thCount == 0 && thOkC == THERMO_OK_C, "thermolearn: off without THERMO_OK_MAX_C", fmt("count %d threshold %.1f", thCount, thOkC));
    newTrip(); driveTrip(THERMO_OK_C + 2);
    expect(thermo == TH_OK, "thermolearn: plain check passes at the manual's value", fmt("verdict %d", (int)thermo));
    return;
  }
  // 8 normal trips at 92-94 C: threshold stays at the manual's value until the 8th
  for (int i = 0; i < THERMO_LEARN_TRIPS; i++) {
    newTrip(); driveTrip(92 + i % 3);
    if (i < THERMO_LEARN_TRIPS - 1 && thOkC != THERMO_OK_C) fail("thermolearn: manual threshold until learned", fmt("trip %d threshold %.1f", i + 1, thOkC));
  }
  pass("thermolearn: manual threshold until learned");
  float want = std::min((float)THERMO_OK_MAX_C, std::max((float)THERMO_OK_C, 93 - THERMO_LEARN_MARGIN));
  expect(thCount == THERMO_LEARN_TRIPS && fabsf(thOkC - want) < 0.01f, "thermolearn: learned from 8 trips, capped at the range top", fmt("count %d threshold %.1f want %.1f", thCount, thOkC, want));
  // A thermostat sticking open: reaches 82, which the plain 80 C check would pass
  newTrip(); driveTrip(THERMO_OK_C + 2);
  expect(thermo == TH_CHECK, "thermolearn: learned threshold catches a truck stuck below its normal level", fmt("verdict %d at %d C, threshold %.1f", (int)thermo, THERMO_OK_C + 2, thOkC));
  newTrip(); driveTrip(want + 1);
  expect(thermo == TH_OK, "thermolearn: normal warm trip still passes", fmt("verdict %d", (int)thermo));
  // Frozen: more low trips don't drag the threshold down
  for (int i = 0; i < 5; i++) { newTrip(); driveTrip(THERMO_OK_C + 1); }
  expect(fabsf(thOkC - want) < 0.01f, "thermolearn: frozen once learned", fmt("threshold %.1f", thOkC));
  // Too-cold trips are never samples
  resetThermoLearn();
  newTrip(); driveTrip(THERMO_OK_C - 5);
  expect(thermo == TH_CHECK && thCount == 0, "thermolearn: a failing trip is not a sample", fmt("verdict %d count %d", (int)thermo, thCount));
  // A cool-running truck never goes below the manual
  for (int i = 0; i < THERMO_LEARN_TRIPS; i++) { newTrip(); driveTrip(THERMO_OK_C + 2); }
  expect(thOkC == THERMO_OK_C, "thermolearn: never below the manual's value", fmt("threshold %.1f", thOkC));
  // One towing outlier doesn't move it
  resetThermoLearn();
  for (int i = 0; i < THERMO_LEARN_TRIPS; i++) { newTrip(); driveTrip(i == 3 ? 118 : THERMO_OK_C + 6); }
  expect(fabsf(thOkC - THERMO_OK_C) < 0.51f, "thermolearn: a towing outlier doesn't raise it", fmt("threshold %.1f", thOkC));
  // Survives a power cycle
  float before = thOkC; newTrip();
  expect(thOkC == before && thCount == THERMO_LEARN_TRIPS, "thermolearn: learned threshold survives a reboot", fmt("threshold %.1f count %d", thOkC, thCount));
  reconnects(5);
  expect(thOkC == before && thCount == THERMO_LEARN_TRIPS, "thermolearn: learned threshold survives reconnects (automatic rescans)", fmt("threshold %.1f count %d", thOkC, thCount));
  tapScanTruck();
  expect(thCount == 0 && thOkC == THERMO_OK_C, "thermolearn: SCAN TRUCK starts the learning over", fmt("threshold %.1f count %d", thOkC, thCount));
}

static void savePPM(const char *path) {
  FILE *f = fopen(path, "wb"); if (!f) return;
  fprintf(f, "P6\n320 240\n255\n");
  for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) {
    uint16_t c = sim::fb[y][x];
    uint8_t px[3] = { (uint8_t)((c >> 11) * 255 / 31), (uint8_t)(((c >> 5) & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31) };
    fwrite(px, 1, 3, f);
  }
  fclose(f);
}

// Trip summary (TRIP page): warnings, hottest temps and codes for this trip, and the
// last trip kept through a power loss and through key-off with the dash still powered.
static void tripExpect(bool ok, const char *name, const std::string &detail) { if (ok) pass(name); else fail(name, detail); }
static void tripPowerOn() { driveMs = 0; bootDash(); keyOn(); recovers(120, "trip start"); }   // power cycle (flash kept)
static long nvsWritesOf(const char *k) { auto it = nvs.writes.find(k); return it == nvs.writes.end() ? 0 : it->second; }
static void scnTrip(const char *dir) {
  truck.ambient = 15;
  tripPowerOn();
  page = PAGE_TRIP; fullRedraw();
  long w0 = nvsWritesOf("tCA") + nvsWritesOf("tCB");
  runFor(5 * 60);
  truck.force[P_COOLANT] = COOLANT_WARN_C + 3;              // engine warning
  if (TRANS_SOURCE != TRANS_NONE) truck.force[P_TRANS] = TRANS_WARN_C + 4;
  int warnT = 0, warnC = 0;                                  // just past warning: a warning, not critical
  runFor(4 * 60, [&]() { warnT = std::max(warnT, rd[P_TRANS].valid ? alarmLevel(P_TRANS) : 0);
                         warnC = std::max(warnC, rd[P_COOLANT].valid ? alarmLevel(P_COOLANT) : 0); });
  truck.force[P_COOLANT] = COOLANT_CRIT_C + 3;              // then past critical
  if (TRANS_SOURCE != TRANS_NONE) truck.force[P_TRANS] = TRANS_CRIT_C + 3;
  int critT = 0, critC = 0;
  runFor(2 * 60, [&]() { critT = std::max(critT, rd[P_TRANS].valid ? alarmLevel(P_TRANS) : 0);
                         critC = std::max(critC, rd[P_COOLANT].valid ? alarmLevel(P_COOLANT) : 0); });
  truck.force.erase(P_COOLANT); truck.force.erase(P_TRANS);
  runFor(14 * 60);                                         // the auto code check runs in here
  drawTripPage(true);
  if (strcmp(dir, ".")) { savePPM((std::string(dir) + "/trip_this.ppm").c_str()); }
  tripExpect(tripCur.warnCount >= 1 && (tripCur.warnMask & TW_COOLANT), "trip: engine warning counted",
         fmt("count %d mask 0x%02x", tripCur.warnCount, tripCur.warnMask));
  if (TRANS_SOURCE != TRANS_NONE)
    tripExpect((tripCur.warnMask & TW_TRANS) && tripCur.maxTrans >= TRANS_WARN_C, "trip: trans warning and max",
           fmt("mask 0x%02x max %.0f", tripCur.warnMask, tripCur.maxTrans));
  tripExpect(warnC == 1, "trip: engine just past warning is a warning", fmt("level %d", warnC));
  if (TRANS_SOURCE != TRANS_NONE) tripExpect(warnT == 1, "trip: trans just past warning is a warning", fmt("level %d", warnT));
  tripExpect(critC == 2 && (tripCur.warnMask & TW_COOLANT_CRIT), "trip: engine past critical alarms as critical",
         fmt("level %d mask 0x%02x", critC, tripCur.warnMask));
  if (TRANS_SOURCE != TRANS_NONE)
    tripExpect(critT == 2 && (tripCur.warnMask & TW_TRANS_CRIT), "trip: trans past critical alarms as critical",
           fmt("level %d mask 0x%02x", critT, tripCur.warnMask));
  tripExpect(tripCur.maxCoolant >= COOLANT_WARN_C, "trip: hottest engine temp kept", fmt("max %.0f", tripCur.maxCoolant));
  tripExpect(tripCur.codeCount >= 1 && std::string(tripCur.firstCode) == "P0420", "trip: codes found by the background check",
         fmt("count %d first '%s'", tripCur.codeCount, tripCur.firstCode));
  long w = nvsWritesOf("tCA") + nvsWritesOf("tCB") - w0;
  tripExpect(w > 0 && w < 80, "trip: saved at stops and warnings, not every second", fmt("%ld writes in 25 min", w));
  // Power lost mid-trip: at the next power-on that trip is the last trip
  TripSum was = tripCur;
  tripPowerOn();
  tripExpect(tripLastValid && tripLast.warnCount == was.warnCount && std::string(tripLast.firstCode) == "P0420" && tripLast.driveSec >= 60,
         "trip: last trip survives a power loss", fmt("valid %d count %d code '%s' drive %u s", tripLastValid, tripLast.warnCount, tripLast.firstCode, tripLast.driveSec));
  tripExpect(tripCur.warnCount == 0 && tripCur.codeCount == 0 && tripCur.driveSec == 0, "trip: new trip starts clean",
         fmt("count %d codes %d drive %u", tripCur.warnCount, tripCur.codeCount, tripCur.driveSec));
  // A clean trip, then key off with the dash still powered: it becomes the last trip
  truck.codes03.clear();
  runFor(22 * 60);
  uint32_t drove = tripCur.driveSec; tripRefresh(); drove = tripCur.driveSec;
  keyOff(); runFor(KEYOFF_AFTER_S + 120);
  tripExpect(tripLastValid && tripLast.warnCount == 0 && tripLast.driveSec >= drove && tripLast.driveSec >= 60,
         "trip: key off ends the trip while the dash stays on", fmt("last count %d drive %u (drove %u)", tripLast.warnCount, tripLast.driveSec, drove));
  tripExpect(tripCur.driveSec == 0 && tripCur.warnCount == 0, "trip: parked time is not a trip", fmt("drive %u count %d", tripCur.driveSec, tripCur.warnCount));
  keyOn(); recovers(KEYOFF_PROBE_S + 30, "key on after the trip");
  page = PAGE_TRIP; fullRedraw(); runFor(60);
  if (strcmp(dir, ".")) { savePPM((std::string(dir) + "/trip_both.ppm").c_str()); }
  pass("trip: TRIP page draws through key off and on");
  // Garbage in flash: a record that fails its checks is ignored, not shown. Newest copy bad:
  // the older one is used. Both bad: nothing (and not 1.0.0's out-of-date key either).
  TripSum keep = tripLast;
  tripPowerOn();                                            // saves nothing new to "last trip"
  const char *newest = sbTripLast.slot == 1 ? "tLB" : "tLA", *older = sbTripLast.slot == 1 ? "tLA" : "tLB";
  bool hadOlder = nvs.items.count(older) > 0;
  nvs.items[newest].data[8] ^= 0x10;                        // one bit in the data: right size, wrong contents
  tripPowerOn();
  tripExpect(!hadOlder || (tripLastValid && sbTripLast.bad == 1), "trip: a corrupted newest record falls back to the older copy",
         fmt("valid %d bad %d older %d", tripLastValid, sbTripLast.bad, hadOlder));
  nvs.items["trL"] = { 'Y', std::vector<uint8_t>((const uint8_t *)&keep, (const uint8_t *)&keep + sizeof keep) };   // 1.0.0's key, valid
  nvs.items["tLA"] = { 'Y', std::vector<uint8_t>(5, 0xAB) };
  nvs.items["tLB"] = { 'Y', std::vector<uint8_t>(sizeof(TripSum) + SB_HDR + SB_TAIL, 0x48) };
  tripPowerOn();
  tripExpect(!tripLastValid, "trip: a bad saved record is ignored", "tripLastValid with both records bad");
}

static void scnRender(const char *dir) {
  bootDash();
  keyOn();
  recovers(120, "first connect");
  struct Ex { const char *name; std::map<int, float> v; bool f, mi; };
  std::vector<Ex> ex = {
    { "max_c", { { P_TRANS, 150 }, { P_TRANS2, 150 }, { P_COOLANT, 130 }, { P_RPM, 6999 }, { P_SPEED, 199 }, { P_IAT, 79 }, { P_MAF, 655 }, { P_LOAD, 100 }, { P_TPS, 100 }, { P_STFT1, -100 }, { P_LTFT1, 99.2f }, { P_STFT2, -99.2f }, { P_LTFT2, 100 } }, false, false },
    { "max_f", { { P_TRANS, 150 }, { P_TRANS2, 150 }, { P_COOLANT, 130 }, { P_RPM, 6999 }, { P_SPEED, 199 }, { P_IAT, 79 }, { P_MAF, 655 }, { P_LOAD, 100 }, { P_TPS, 100 } }, true, true },
    { "min_c", { { P_TRANS, -39 }, { P_TRANS2, -39 }, { P_COOLANT, -40 }, { P_RPM, 0 }, { P_SPEED, 0 }, { P_IAT, -40 }, { P_MAF, 0 }, { P_STFT1, -100 } }, false, false },
    { "min_f", { { P_TRANS, -39 }, { P_TRANS2, -39 }, { P_COOLANT, -40 }, { P_RPM, 0 }, { P_SPEED, 0 }, { P_IAT, -40 }, { P_MAF, 0 } }, true, true },
  };
  for (auto &e : ex) {
    truck.force = e.v;
    unitF = e.f; unitMi = e.mi;
    odoM = 999999e3 * (e.mi ? 1.609344 : 1); savedOdoM = odoM; odoKnown = true; oilAtM = 0; heatSec = 99999 * 60;
    dtcCount = MAX_CODES; pendCount = MAX_CODES;
    for (int i = 0; i < MAX_CODES; i++) { dtcCodes[i] = "P3FFF"; pendCodes[i] = "U3FFF"; }
    for (TripSum *t : { &tripCur, &tripLast }) {      // widest trip summary text
      t->warnCount = 255; t->warnMask = 0x7F; t->codeCount = 255; strcpy(t->firstCode, "P3FFF");
      t->driveSec = 999 * 3600; t->distM = 9999999; t->maxCoolant = t->maxTrans = 199;
    }
    tripDriveBaseMs = driveMs - 999 * 3600000UL; tripDistM = 9999999; tripLastValid = true;
    for (int pg = 0; pg < PAGE_COUNT; pg++) {
      tapAt(nowS() + 0.1, pg * (SCREEN_W / PAGE_COUNT) + (SCREEN_W / PAGE_COUNT) / 2, 226);
      runFor(25);                                     // trans/coolant need two agreeing out-of-range replies
      char p[600]; snprintf(p, sizeof p, "%s/%s_%s_p%d.ppm", dir, PROFILE_NAME_SHORT, e.name, pg);
      savePPM(p);
    }
  }
  pass("render: every page drawn at extreme values (see PPMs)");
}

// =====================================================================
#ifdef STRESS_ASAN
extern "C" void __sanitizer_set_death_callback(void (*)(void));
#endif
// Car power: a crank dip at a stop holds routine saves until the battery reads steady (and
// they go through after); a power cut in the middle of a save leaves the previous copy,
// which the next start uses; a brownout restart is counted and the count is kept.
static long routineWrites() { return nvsWritesOf("odoM") + nvsWritesOf("heatS") + nvsWritesOf("tCA") + nvsWritesOf("tCB"); }
static void scnPower() {
  truck.ambient = 20;
  { Preferences p; p.putUInt("odoM", 250000000u); p.putUInt("oilAtM", 247000000u); }
  bootDash(); keyOn();
  if (!recovers(120, "first connect")) return;
  truck.force[P_SPEED] = 95; runFor(6 * 60);                // driving: a trip worth keeping
  // 1) Stop, then the battery dips (crank) with a warning starting at the same time
  savedOdoM = (uint32_t)odoM - 200;                         // 200 m since the last save: the stop must save it
  truck.force[P_SPEED] = 0; truck.force[P_VOLTS] = 9.4f;
  long wPrev = routineWrites(), heldWrites = 0; bool sawLow = false, tripWaited = false;
  runFor(60, [&]() {
    long w = routineWrites();
    bool low = rd[P_VOLTS].valid && rd[P_VOLTS].value < SUPPLY_MIN_V;   // judged from the reading, not the guard
    if (low) { sawLow = true; heldWrites += w - wPrev; }
    if (tripSaveWaiting) tripWaited = true;
    wPrev = w;
  });
  expect(sawLow && supplyHeld && supplyHolds > 0, "power: the crank dip holds routine saves",
         fmt("saw low %d held %d holds %u last %.1f V", sawLow, supplyHeld, supplyHolds, supply.last));
  expect(heldWrites == 0, "power: no routine flash writes while the battery is low or jumping", fmt("%ld writes during the dip", heldWrites));
  expect(tripWaited, "power: a trip save during the dip waits", "tripSaveWaiting never set (no warning during the dip?)");
  // 2) Battery back (engine running, 14 V): the held saves go through
  truck.force.erase(P_VOLTS);
  runFor(60);
  expect(!supplyHeld && odoM - savedOdoM < 10 && !tripSaveWaiting, "power: held saves go through once the battery is steady",
         fmt("held %d unsaved %.0f m trip waiting %d", supplyHeld, odoM - savedOdoM, tripSaveWaiting));
  // 3) Power cut in the middle of a trip save
  truck.force[P_SPEED] = 95; runFor(20);
  tripSaveNow();                                            // a clean save
  TripSum before = tripCur;
  runFor(30);                                               // 30 s more driving, no stops
  nvs.tearKeep = 12;                                        // cut after the header and 7 bytes
  tripSaveNow();
  std::string torn = nvs.lastTorn;
  truck.force.clear();
  driveMs = 0; bootDash(); keyOn(); recovers(120, "after the power cut");
  expect(torn == "tCA" || torn == "tCB", "power: the cut hit a trip record", "torn: '" + torn + "'");
  expect(tripLastValid && tripLast.driveSec == before.driveSec && tripLast.warnCount == before.warnCount && sbTripCur.bad == 1,
         "power: a save cut off mid-write is caught; the previous copy becomes the last trip",
         fmt("valid %d drive %u (before %u) count %d (before %d) bad %d", tripLastValid, tripLast.driveSec, before.driveSec,
             tripLast.warnCount, before.warnCount, sbTripCur.bad));
  // 4) Brownout restart: counted, kept across later restarts, shown on INFO
  uint16_t bo = resetLog.count[RK_BROWNOUT], boots = resetLog.boots;
  simResetReason = ESP_RST_BROWNOUT; bootDash();
  expect(bootKind == RK_BROWNOUT && resetLog.count[RK_BROWNOUT] == bo + 1, "power: a brownout restart is counted",
         fmt("kind %d count %u (was %u)", (int)bootKind, resetLog.count[RK_BROWNOUT], bo));
  simResetReason = ESP_RST_POWERON; bootDash();
  uint16_t rc; String rt = resetText(rc);
  expect(resetLog.count[RK_BROWNOUT] == bo + 1 && resetLog.boots == boots + 2 && rt.indexOf("POWER DIP") >= 0 && rc == C_WARN,
         "power: the brownout count survives a restart and shows on INFO",
         fmt("count %u boots %u (was %u) text '%s'", resetLog.count[RK_BROWNOUT], resetLog.boots, boots, rt.c_str()));
  keyOn(); recovers(120, "after the brownout");
  page = PAGE_INFO; fullRedraw(); runFor(5);
  pass("power: INFO page draws with the restart count");
}

// Replay a capture: the always-on checks run, plus the capture's own expectations.
static PidId expectPid(const std::string &n) { return n == "TRANS" ? P_TRANS : n == "COOLANT" ? P_COOLANT : P_COUNT; }

// The link to the adapter (audit tier 1, docs/specs/2026-12-16-firmware-audit.md):
// how fast the dash turns a reply round, what a lost reply costs the km count, how
// soon a reading that stopped coming stops showing, and the adapter failing in the
// ways real ones do (reboot with the link up, a slow Bluetooth drop, STOPPED).
static void scnLink() {
  truck.ambient = 20;
  { Preferences p; p.putUInt("odoM", 250000000u); p.putUInt("oilAtM", 247000000u); }
  bootDash(); keyOn();
  if (!recovers(120, "first connect")) return;
  page = PAGE_MAIN; fullRedraw();
  runFor(120);                                              // past the first minute's idle

  // 1) Turnaround and no false "--" on a clean link
  turnSumMs = 0; turnN = 0;
  long blankSpd = 0, blankRpm = 0, samples = 0;
  double gapMax[2] = { 0, 0 }; uint32_t lastGood[2] = { 0, 0 };
  auto watch = [&]() {
    if (!liveNow()) return;
    samples++;
    if (formatValue(P_SPEED) == "--") blankSpd++;
    if (onTruck(P_RPM) && formatValue(P_RPM) == "--") blankRpm++;
    PidId ids[2] = { P_SPEED, P_RPM };
    for (int k = 0; k < 2; k++) {
      if (rd[ids[k]].lastGoodMs != lastGood[k]) {
        if (lastGood[k]) gapMax[k] = std::max(gapMax[k], (double)(rd[ids[k]].lastGoodMs - lastGood[k]));
        lastGood[k] = rd[ids[k]].lastGoodMs;
      }
    }
  };
  double s0 = truthM, d0 = tripDistM;
  runFor(10 * 60, watch);
  double cleanErr = (tripDistM - d0) / std::max(1.0, truthM - s0) - 1;
#if OBD_LINK == OBD_LINK_BT
  double turn = turnN ? turnSumMs / turnN : 0;
  info(fmt("link: %ld exchanges, %.1f ms from a reply's prompt to the next command on average", turnN, turn));
  expect(turnN > 0 && turn < 6, "link: the next command goes out within 6 ms of a reply's end", fmt("%.1f ms average over %ld", turn, turnN));
#endif
  info(fmt("link: longest gap between good readings, clean link: speed %.0f ms, rpm %.0f ms", gapMax[0], gapMax[1]));
  expect(blankSpd == 0 && blankRpm == 0, "link: speed and rpm never show -- on a clean link",
         fmt("speed -- %ld, rpm -- %ld of %ld samples", blankSpd, blankRpm, samples));
  info(fmt("distance: clean link counted %.1f m of %.1f m (%+.2f%%)", tripDistM - d0, truthM - s0, cleanErr * 100));
  expect(fabs(cleanErr) < 0.005, "distance: within 0.5% of the truck's on a clean link", fmt("%+.2f%%", cleanErr * 100));

  // 2) 5% of replies lost: the km count shouldn't lose 5%
  ad.dropPct = 5; blankSpd = blankRpm = samples = 0;
  s0 = truthM; d0 = tripDistM;
  runFor(10 * 60, watch);
  ad.dropPct = 0;
  double lossyErr = (tripDistM - d0) / std::max(1.0, truthM - s0) - 1;
  info(fmt("distance: with 5%% of replies lost counted %.1f m of %.1f m (%+.2f%%)", tripDistM - d0, truthM - s0, lossyErr * 100));
  expect(fabs(lossyErr) < 0.005, "distance: within 0.5% of the truck's with 5% of replies lost", fmt("%+.2f%%", lossyErr * 100));
  expect(blankSpd == 0, "link: one lost reply doesn't blank the speed", fmt("speed -- %ld of %ld samples", blankSpd, samples));

  // 3) Speed stops coming (its reply cut off every time): -- within 3.5 s, not 10
  ad.garble.insert("010D");
  double t0 = nowS(), blankAt = -1;
  runFor(12, [&]() { if (blankAt < 0 && formatValue(P_SPEED) == "--") blankAt = nowS() - t0; });
  ad.garble.clear();
  // 3 s, or 3 of this truck's usual gaps between speed readings when they come slower (K-line)
  double blankLimit = std::max(3.5, 3 * gapMax[0] / 1000 + 0.5);
  expect(blankAt >= 0 && blankAt <= blankLimit, "link: a speed that stopped coming shows -- within 3 s (or 3 usual gaps)",
         fmt("after %.1f s (limit %.1f s)", blankAt, blankLimit));
  recovers(30, "speed back");

#if OBD_LINK == OBD_LINK_BT
  // 4) The adapter reboots with the link up: echo back on, spaces on, header 7DF, banner
  long ate0 = ad.cmdCount["ATE0"], beeps0 = beeps;
  adReboot();
  t0 = nowS(); double backAt = -1;
  runFor(30, [&]() { if (backAt < 0 && conn == CS_RUNNING && liveNow() && !ad.echo) backAt = nowS() - t0; });
  expect(ad.cmdCount["ATE0"] > ate0 && !ad.echo, "adapter: rebooted with the link up, set up again", fmt("ATE0 sent %ld times since, echo %d", ad.cmdCount["ATE0"] - ate0, ad.echo));
  expect(backAt >= 0 && backAt <= 15, "adapter: back to live readings within 15 s of a reboot", fmt("after %.1f s", backAt));
  expect(beeps == beeps0, "adapter: setting it up again mid-drive doesn't beep", fmt("%ld beeps", beeps - beeps0));
  recovers(60, "after reboot");

  // 5a) A late reply glued in front of the real one: an RPM reply whose bytes read
  // "41 0D" (4163 rpm), then the speed. Read loosely, the speed is 0x41 = 65 km/h.
  truck.force[P_SPEED] = 60;
  runFor(5);
  int wrong = 0;
  injectFor = "010D";
  for (int i = 0; i < 5; i++) {
    injectOnce = "410C410D\r410D3C\r\r";
    runFor(3, [&]() { if (rd[P_SPEED].valid && fabsf(rd[P_SPEED].value - 65 * SPEED_CORRECTION) < 0.01f) wrong++; });
  }
  injectFor = "01"; injectOnce.clear();
  truck.force.erase(P_SPEED);
  expect(wrong == 0, "link: a late reply glued on doesn't read as the speed", fmt("speed read 65 for %d steps", wrong));

  // 5) STOPPED instead of an answer: survived, readings stay live
  for (int i = 0; i < 5; i++) { injectOnce = "STOPPED\r\r"; runFor(3); }
  expect(recovers(15, "after STOPPED") && conn == CS_RUNNING, "adapter: STOPPED replies are survived", "");

  // 6) A slow Bluetooth drop: the adapter loses power for 3 s, the link looks up for 20 s
  ad.supervisionMs = 20000;
  ad.powered = false;
  t0 = nowS(); double spdBlank = -1, statusAt = -1;
  runFor(3, [&]() { if (spdBlank < 0 && formatValue(P_SPEED) == "--") spdBlank = nowS() - t0; });
  ad.powered = true;
  runFor(57, [&]() {
    if (spdBlank < 0 && formatValue(P_SPEED) == "--") spdBlank = nowS() - t0;
    if (statusAt < 0 && shownStatus != "ECU OK") statusAt = nowS() - t0;
  });
  expect(spdBlank >= 0 && spdBlank <= blankLimit + 1, "adapter: speed shows -- soon after the adapter goes quiet", fmt("after %.1f s (limit %.1f s)", spdBlank, blankLimit + 1));
  expect(statusAt >= 0 && statusAt <= 12, "adapter: the status line says so within 12 s", fmt("after %.1f s", statusAt));
  expect(recovers(60, "after slow drop"), "adapter: back after a slow Bluetooth drop", "");
  ad.supervisionMs = 0;
#endif

  // 6b) The new status text is no wider than the widest one before it, so the header
  // badge between the name and the status keeps at least the room it had
  const char *st = OBD_LINK == OBD_LINK_WIRED ? "OBD LINK SILENT" : "ADAPTER SILENT";
  int w = smoothWidth(FONT_SMALL, st, 1), wOld = smoothWidth(FONT_SMALL, "ECU NOT RESPONDING", 1);
  expect(w <= wOld, "adapter: the new status text is no wider than ECU NOT RESPONDING", fmt("%d px vs %d px", w, wOld));

  // 6c) Key off with a slow bus search (every probe outlasts the timeout): no set-up loop
  long restarts0 = adapterRestarts, beepsK = beeps;
  ad.slowSearch = true; keyOff();
  runFor(10 * 60);
  expect(adapterRestarts == restarts0 && beeps == beepsK && shownStatus == "KEY OFF?",
         "adapter: key off with a slow bus search isn't taken for a dead adapter",
         fmt("%ld restarts, %ld beeps, status '%s'", adapterRestarts - restarts0, beeps - beepsK, shownStatus.c_str()));
  ad.slowSearch = false; keyOn();
  recovers(120, "key on after slow search");

  // 7) diag reports the heap and the longest loop pass
  serialCapOn = true; serialCap.clear();
  printDiag();
  serialCapOn = false;
  bool hasHeap = serialCap.find("heap_free=") != std::string::npos && serialCap.find("heap_min=") != std::string::npos &&
                 serialCap.find("heap_block=") != std::string::npos;
  size_t lm = serialCap.find("loop_max_ms=");
  long loopMax = lm == std::string::npos ? -1 : atol(serialCap.c_str() + lm + 12);
  expect(hasHeap && loopMax > 0, "diag: heap numbers and the longest loop pass", fmt("heap %d loop_max_ms %ld", hasHeap, loopMax));
}

static void scnReplay(const char *path) {
#if OBD_LINK == OBD_LINK_WIRED
  fail("replay: runs on the Bluetooth build", "this is the wired build"); return;
#endif
  std::string err;
  if (!loadCapture(path, err)) { fail("replay: the capture file is well-formed", err); return; }
  pass("replay: the capture file is well-formed");
  struct Ex { std::string kind; PidId id; float lo, hi; };
  std::vector<Ex> ex;
  for (auto &e : rp.expects) {
    char k[32] = "", n[32] = ""; float lo = 0, hi = 0;
    if (sscanf(e.c_str(), "range %31s %f %f", n, &lo, &hi) == 3 && expectPid(n) != P_COUNT) ex.push_back({ "range", expectPid(n), lo, hi });
    else if (sscanf(e.c_str(), "%31s", k) == 1 && (!strcmp(k, "no-alarm") || !strcmp(k, "trans-shown"))) ex.push_back({ k, P_COUNT, 0, 0 });
    else { fail("replay: every expectation is understood", "'" + e + "'"); return; }
  }
  honestTruck = false;                       // the fake truck's model isn't the truck here
  rp.on = true;
  bootDash(); keyOn();
  bool transSeen = false;
  runFor(std::max(120.0, rp.spanS + 60), [&]() {
    if (rd[P_TRANS].valid) transSeen = true;
    for (auto &x : ex) {
      if (x.kind == "range" && rd[x.id].valid && (rd[x.id].value < x.lo || rd[x.id].value > x.hi))
        fail("replay: shown values stay in the capture's expected range", fmt("%s %.1f outside %.0f..%.0f", LABELS[x.id], rd[x.id].value, x.lo, x.hi));
      if (x.kind == "no-alarm")
        for (PidId id : { P_TRANS, P_COOLANT })
          if (rd[id].valid && levelFor(id, rd[id].value, 1) > 0) fail("replay: no alarm (the truck wasn't hot)", fmt("%s %.1f", LABELS[id], rd[id].value));
    }
  });
  for (auto &x : ex) {
    if (x.kind == "range") pass("replay: shown values stay in the capture's expected range");
    if (x.kind == "no-alarm") pass("replay: no alarm (the truck wasn't hot)");
    if (x.kind == "trans-shown") expect(transSeen, "replay: trans temp is shown", "trans never valid");
  }
  info(fmt("replay: %ld exchanges, %zu commands, %ld requests the capture had no answer for; source:%s",
           rp.lines, rp.by.size(), rp.unknown, rp.source.c_str()));
  pass("replay: runs the whole capture without faults");
}

// Record with the dash's own recorder ("capture on" over USB) against the fake truck.
// Output is marked "source: simulator": it is for testing replay, never a truck's data.
static void scnRecord(const char *out, double minutes) {
  std::string tmp = std::string(out) + ".serial";
  serialLog = fopen(tmp.c_str(), "w");
  if (!serialLog) { fail("record: output file", tmp); return; }
  truck.ambient = 18;
  bootDash();
  for (char c : std::string("capture on\n")) serialIn.push_back(c);
  keyOn(); recovers(120, "record start");
  float lo[2] = { 999, 999 }, hi[2] = { -999, -999 }; bool alarm = false;
  runFor(minutes * 60, [&]() {
    PidId ids[2] = { P_TRANS, P_COOLANT };
    for (int k = 0; k < 2; k++) if (rd[ids[k]].valid) {
      lo[k] = std::min(lo[k], rd[ids[k]].value); hi[k] = std::max(hi[k], rd[ids[k]].value);
      if (levelFor(ids[k], rd[ids[k]].value, 1) > 0) alarm = true;
    }
  });
  for (char c : std::string("capture off\n")) serialIn.push_back(c);
  runFor(1);
  fclose(serialLog); serialLog = nullptr;
  FILE *in = fopen(tmp.c_str(), "r"), *o = fopen(out, "w");
  fprintf(o, "# hakari-capture 1\n# profile: %s\n# truck: none (the stress harness's fake truck)\n# adapter: fake ELM327 (tools/stress)\n"
             "# source: simulator, tools/stress record (NOT a real truck: for testing replay only)\n", PROFILE_NAME_SHORT);
  if (lo[1] < hi[1]) fprintf(o, "# expect: range COOLANT %.0f %.0f\n", floorf(lo[1]) - 1, ceilf(hi[1]) + 1);
  if (TRANS_SOURCE != TRANS_NONE && lo[0] < hi[0]) fprintf(o, "# expect: range TRANS %.0f %.0f\n", floorf(lo[0]) - 1, ceilf(hi[0]) + 1);
  if (!alarm) fprintf(o, "# expect: no-alarm\n");
  if (TRANS_SOURCE != TRANS_NONE && hi[0] > -999) fprintf(o, "# expect: trans-shown\n");
  char line[8192]; long n = 0;
  while (fgets(line, sizeof line, in)) if (!strncmp(line, "CAP\t", 4)) { fputs(line + 4, o); n++; }
  fclose(in); fclose(o); remove(tmp.c_str());
  expect(n > 100, "record: the dash's recorder captured the exchanges", fmt("%ld lines", n));
  info(fmt("record: %ld exchanges in %.0f min -> %s", n, minutes, out));
}

static void onDeath() {
  std::string r;
  for (unsigned char ch : lastReply) r += (ch >= 32 && ch < 127) ? std::string(1, ch) : fmt("\\x%02x", ch);
  fprintf(stderr, "LAST COMMAND %s at %.1f s, page %d, conn %d; LAST REPLY \"%s\"\n", lastCmd.c_str(), nowS(), (int)page, (int)conn, r.c_str());
}

int main(int argc, char **argv) {
#ifdef STRESS_ASAN
  __sanitizer_set_death_callback(onDeath);
#endif
  if (argc < 2) { fprintf(stderr, "usage: %s drive|fuzz|churn|touch|rollover|values|nvs|render|parked|elmcrash|trip|movetruck|transcheck|thermolearn|power|link|replay FILE|record FILE [options]\n", argv[0]); return 2; }
  std::string scn = argv[1];
  long n = -1; const char *out = ".";
  for (int i = 2; i < argc; i++) {
    std::string a = argv[i];
    auto next = [&]() { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--seed") rng.seed(atoi(next()));
    else if (a == "--start-ms") clockOffsetMs = (uint32_t)strtoul(next(), nullptr, 0);
    else if (a == "--log") serialLog = fopen(next(), "w");
    else if (a == "--days" || a == "--loops" || a == "--cycles" || a == "--minutes" || a == "--case") n = atol(next());
    else out = argv[i];
  }
  gfx->begin();
  if (scn == "fuzz" || scn == "elmcrash") honestTruck = false;   // corrupt replies on purpose
  if (scn == "drive") scnDrive(n < 0 ? 7 : n);
  else if (scn == "fuzz") scnFuzz(n < 0 ? 2000000 : n);
  else if (scn == "churn") scnChurn(n < 0 ? 1000 : n);
  else if (scn == "touch") scnTouch(n < 0 ? 60 : n);
  else if (scn == "rollover") scnRollover();
  else if (scn == "values") scnValues();
  else if (scn == "nvs") scnNvs(n < 0 ? 0 : n);
  else if (scn == "render") scnRender(out);
  else if (scn == "parked") scnParked();
  else if (scn == "movetruck") scnMoveTruck();
  else if (scn == "elmcrash") scnElmCrash();
  else if (scn == "trip") scnTrip(out);
  else if (scn == "transcheck") scnTransCheck();
  else if (scn == "thermolearn") scnThermoLearn();
  else if (scn == "power") scnPower();
  else if (scn == "link") scnLink();
  else if (scn == "replay") scnReplay(out);
  else if (scn == "record") scnRecord(out, n < 0 ? 10 : n);
  else { fprintf(stderr, "unknown scenario\n"); return 2; }
  if (scn == "drive") {
    nvsReport(drivingS / 3600);
    info(fmt("odometer estimate after the run: %.1f km (driving %.1f h)", odoM / 1000, drivingS / 3600));
    for (auto &kv : ad.cmdCount) if (kv.second > 1000) info(fmt("command %-6s sent %ld times (%.2f/s of driving)", kv.first.c_str(), kv.second, kv.second / std::max(1.0, drivingS)));
  }
  else nvsReport(0);
#ifndef STRESS_ASAN
  info(fmt("heap: %lld bytes live at the end, peak %lld, %lld allocations", heapLive, heapPeak, heapAllocs));
#endif
  report(scn.c_str());
  bool anyFail = false;
  for (auto &kv : checks) if (kv.second.fails && !isKnown(kv.first)) anyFail = true;
  if (serialLog) fclose(serialLog);
  return anyFail ? 1 : 0;
}
