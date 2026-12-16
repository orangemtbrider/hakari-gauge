// Unit tests for FourRunnerDash/obd_capture.h (the "capture on" recorder).
//   c++ -std=c++17 -I tools/stress/stubs -I FourRunnerDash tools/test/obd_capture_test.cpp -o /tmp/oct && /tmp/oct
#include "obd_capture.h"
#include <stdio.h>
#include <string>

static int fails = 0, runs = 0;
#define CHECK(cond) do { runs++; if (!(cond)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

// The adapter: replies are queued by the test; what the dash sends is kept
struct FakeLink : public Stream {
  std::string in, sent;
  size_t write(uint8_t c) override { sent += (char)c; return 1; }
  int available() override { return (int)in.size(); }
  int read() override { if (in.empty()) return -1; int c = (uint8_t)in[0]; in.erase(0, 1); return c; }
};
struct Out : public Print {
  std::string s;
  size_t write(uint8_t c) override { s += (char)c; return 1; }
};
static uint32_t now = 1000;
static uint32_t clk() { return now; }

static void exchange(CaptureStream &cap, FakeLink &l, const std::string &cmd, const std::string &reply, uint32_t ms) {
  cap.write((const uint8_t *)cmd.data(), cmd.size());
  now += ms;
  l.in += reply;
  while (cap.available()) cap.read();
}

int main() {
  FakeLink link; Out out; CaptureStream cap;
  cap.link = &link; cap.out = &out; cap.clock = clk;

  // Off: everything passes through, nothing is printed
  exchange(cap, link, "ATZ\r", "ELM327 v1.5\r\r>", 5);
  CHECK(link.sent == "ATZ\r" && out.s.empty());

  // On: syncs at the first '\r', then one CAP line per exchange
  cap.start(true);
  exchange(cap, link, "\r", "?\r\r>", 5);                          // the sync point
  exchange(cap, link, "01 0C\r", "41 0C 1A F8 \r\r>", 40);
  CHECK(out.s == "CAP\t1010\t010C\t40\t41 0C 1A F8 \\r\\r\t\n");
  CHECK(link.sent.substr(link.sent.size() - 6) == "01 0C\r");     // sent unchanged

  // A reply longer than the recorder keeps is marked, not passed off as whole
  out.s.clear();
  exchange(cap, link, "03\r", std::string(300, 'A') + std::string(100, '\r') + ">", 20);
  CHECK(out.s.size() > 10 && out.s.substr(out.s.size() - 11) == "\ttruncated\n");
  // ...and the next exchange is whole again
  out.s.clear();
  exchange(cap, link, "0105\r", "41 05 7B\r\r>", 30);
  CHECK(out.s.size() > 2 && out.s.substr(out.s.size() - 2) == "\t\n");

  // A command longer than the recorder keeps is marked too
  out.s.clear();
  exchange(cap, link, std::string(30, 'B') + "\r", "?\r\r>", 5);
  CHECK(out.s.size() > 10 && out.s.substr(out.s.size() - 11) == "\ttruncated\n");

  // No '>' before the next command: the first exchange is flagged as a timeout
  out.s.clear();
  exchange(cap, link, "010D\r", "NO DATA\r", 4000);
  exchange(cap, link, "010C\r", "41 0C 0F A0\r\r>", 40);
  CHECK(out.s.find("\t010D\t") != std::string::npos && out.s.find("\ttimeout\n") != std::string::npos);

  // Off again: nothing more printed
  cap.start(false); out.s.clear();
  exchange(cap, link, "010C\r", "41 0C 0F A0\r\r>", 40);
  CHECK(out.s.empty());

  printf("obd_capture: %d checks, %d failed\n", runs, fails);
  return fails ? 1 : 0;
}
