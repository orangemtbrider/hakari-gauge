// Host tests for the wired OBD link (FourRunnerDash/src/wired), built by run_tests.sh
// with the stress harness's Arduino stand-in. Checks:
//  - the read-only allowlist is exactly the expected set (a new request type fails here)
//  - every request the sketch can send is in the allowlist (dash_requests.inc, pulled
//    from FourRunnerDash.ino by run_tests.sh)
//  - refused requests and unknown commands never reach either bus
//  - K-line checksum, ELM text formatting of AT replies
#include "wired_elm.h"
#include <set>
#include <string>
#include <vector>

uint64_t simUs = 0;
uint32_t millis() { return (uint32_t)(simUs / 1000); }
void delay(uint32_t ms) { simUs += (uint64_t)ms * 1000; }
size_t HardwareSerialStub::write(uint8_t) { return 1; }
int HardwareSerialStub::available() { return 0; }
int HardwareSerialStub::read() { return -1; }
HardwareSerialStub Serial;

static int fails = 0;
static void check(bool ok, const std::string &what) {
  if (!ok) fails++;
  printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
}

// Ports that record anything that would reach the truck. No ECU: nothing answers.
struct SpyK : wired::KLinePort {
  long touched = 0;
  void uartBegin(uint32_t) override { touched++; }
  void uartEnd() override {}
  void txLevel(bool) override { touched++; }
  void write(uint8_t) override { touched++; }
  int available() override { return 0; }
  int read() override { return -1; }
};
struct SpyCan : wired::CanPort {
  long sent = 0; bool on = false;
  bool start() override { on = true; return true; }
  void stop() override { on = false; }
  bool send(uint32_t, const uint8_t *, uint8_t) override { sent++; return true; }
  bool receive(uint32_t &, uint8_t *, uint8_t &) override { return false; }
  bool healthy() override { return on; }
};

static std::string run(wired::WiredElm &e, const char *cmd) {
  for (const char *p = cmd; *p; p++) e.write((uint8_t)*p);
  e.write('\r');
  std::string out;
  while (e.available()) out += (char)e.read();
  return out;
}

static std::vector<std::string> dashRequests = {
#include "dash_requests.inc"
};

int main() {
  using namespace wired;
  // --- 1. The allowlist is exactly this set (every first byte, every length, both protocols) ---
  {
    std::set<std::string> want = {
      "CAN7DF 01xx", "CAN7DF 02xxxx", "CAN7DF 03", "CAN7DF 04", "CAN7DF 07",
      "CAN7E0 01xx", "CAN7E0 02xxxx", "CAN7E0 03", "CAN7E0 04", "CAN7E0 07", "CAN7E0 21D9",
      "K 01xx", "K 02xxxx", "K 03", "K 04", "K 07",
    };
    std::set<std::string> got;
    struct P { uint8_t proto; uint32_t hdr; const char *name; } ps[] = {
      { PR_CAN11_500, 0x7DF, "CAN7DF" }, { PR_CAN11_500, 0x7E0, "CAN7E0" }, { PR_CAN11_500, 0x7E1, "CAN7E1" },
      { PR_CAN11_500, 0x700, "CAN700" }, { PR_ISO9141, 0x7DF, "K" }, { PR_KWP_FAST, 0x7DF, "K" } };
    for (auto &p : ps)
      for (int b0 = 0; b0 < 256; b0++)
        for (int n = 1; n <= 7; n++) {
          uint8_t d[7] = { (uint8_t)b0, 0xD9, 0x00, 0, 0, 0, 0 };
          // for 21: only D9 is allowed; probe another PID too
          for (int alt = 0; alt < 2; alt++) {
            d[1] = alt ? 0x0C : 0xD9;
            if (!requestAllowed(p.proto, p.hdr, d, (uint8_t)n)) continue;
            char k[32];
            if (b0 == 0x21) snprintf(k, sizeof k, "%s 21%02X", p.name, d[1]);
            else snprintf(k, sizeof k, "%s %02X%s", p.name, b0, n == 2 ? "xx" : n == 3 ? "xxxx" : n == 1 ? "" : "?");
            got.insert(k);
          }
        }
    for (auto &k : got) check(want.count(k), "allowlist: '" + k + "' is an expected request");
    for (auto &k : want) check(got.count(k), "allowlist: '" + k + "' is allowed");
  }
  // --- 2. Every request the sketch sends is allowed somewhere ---
  check(dashRequests.size() >= 15, "sketch requests found: " + std::to_string(dashRequests.size()));
  for (auto r : dashRequests) {
    if (r.size() & 1) r.pop_back();                     // "010C1": the trailing 1 is a reply count
    std::vector<uint8_t> d;
    for (size_t i = 0; i + 1 < r.size(); i += 2) d.push_back((uint8_t)strtol(r.substr(i, 2).c_str(), nullptr, 16));
    bool ok = requestAllowed(PR_ISO9141, 0x7DF, d.data(), (uint8_t)d.size()) ||
              requestAllowed(PR_CAN11_500, 0x7DF, d.data(), (uint8_t)d.size()) ||
              requestAllowed(PR_CAN11_500, 0x7E0, d.data(), (uint8_t)d.size());
    check(ok, "sketch request " + r + " is in the allowlist");
  }
  // --- 3. Refused and unknown commands never touch the wires ---
  {
    SpyK k; SpyCan c;
    WiredElm e(k, c);
    run(e, "ATZ"); run(e, "ATE0"); run(e, "ATS0");
    const char *bad[] = { "0902", "1001", "2E0101", "3101", "27011", "14", "0401", "2101", "21D9", "ATMA", "ATSH7E1", "ATSH18DA10F1", "ATCRA7E8", "ATBRD08", "XYZ", "01", "0", "" };
    for (auto b : bad) {
      std::string o = run(e, b);
      check(o.find('?') != std::string::npos && o.size() >= 3 && o.substr(o.size() - 3) == "\r\r>",
            std::string("'") + b + "' answers ? with a prompt");
    }
    check(k.touched == 0 && c.sent == 0, "refused commands: no K-line activity and no CAN frames");
    check(e.blocked >= 9, "refused requests are counted: " + std::to_string(e.blocked));
    // ATSH7E0 then 21D9 is allowed in principle, but only on CAN: with nothing connected
    // the search runs and fails, and the protocol is never K-line here
    std::string o = run(e, "0100");
    check(o.find("UNABLE TO CONNECT") != std::string::npos, "no truck: 0100 gives UNABLE TO CONNECT");
    check(c.sent >= 1 && k.touched > 0, "no truck: the search tried CAN and K-line");
  }
  // --- 4. AT replies in ELM327 format ---
  {
    SpyK k; SpyCan c;
    WiredElm e(k, c, []() { return 12.64f; });
    check(run(e, "ATE0") == "ATE0\rOK\r\r>", "ATE0 echoes once, then OK");
    check(run(e, "ATRV") == "12.6V\r\r>", "ATRV gives volts");
    check(run(e, "AT DPN") == "A0\r\r>", "ATDPN before a search: A0");
    check(run(e, "ATSP6") == "OK\r\r>" && run(e, "ATDPN") == "6\r\r>", "ATSP6 then ATDPN: 6");
    check(run(e, "ATSH7E0") == "OK\r\r>", "ATSH7E0 accepted");
    WiredElm n(k, c);
    run(n, "ATE0");
    check(run(n, "ATRV") == "?\r\r>", "ATRV with no battery divider: ?");
  }
  // --- 5. K-line checksum ---
  {
    const uint8_t req[] = { 0x68, 0x6A, 0xF1, 0x01, 0x0C };
    check(kSum(req, 5) == 0xD0, "K-line checksum of 68 6A F1 01 0C is D0");
    const uint8_t sc[] = { 0xC1, 0x33, 0xF1, 0x81 };
    check(kSum(sc, 4) == 0x66, "KWP StartCommunication checksum is 66");
  }
  printf("%d failure(s)\n", fails);
  return fails ? 1 : 0;
}
