// Unit tests for FourRunnerDash/power_guard.h (flash writes wait for steady power; reset log).
//   c++ -std=c++17 -I FourRunnerDash tools/test/power_guard_test.cpp -o /tmp/pgt && /tmp/pgt
#include "power_guard.h"
#include <stdio.h>
#include <string.h>

static int fails = 0, runs = 0;
#define CHECK(cond) do { runs++; if (!(cond)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

int main() {
  // No reading at all: never blocks (wired board without a divider)
  { SupplyGuard g; CHECK(g.steady(0) && g.steady(123456)); }
  // Running truck, steady 14.1 V: writes allowed
  { SupplyGuard g; g.feed(14.0f, 1000); g.feed(14.1f, 2000); CHECK(g.steady(2500)); }
  // Resting 12.4 V: allowed
  { SupplyGuard g; g.feed(12.4f, 1000); g.feed(12.5f, 4000); CHECK(g.steady(4100)); }
  // Crank dip to 9.6 V: held
  { SupplyGuard g; g.feed(12.4f, 1000); g.feed(9.6f, 2000); CHECK(!g.steady(2100)); }
  // Just under the line (10.9 V): held; on the line (11.0 V, no jump): allowed
  { SupplyGuard g; g.feed(11.2f, 1000); g.feed(10.9f, 2000); CHECK(!g.steady(2100)); g.feed(11.0f, 3000); CHECK(g.steady(3100)); }
  // Jump of 1 V or more (engine just started 12.5 -> 14.1): held for that reading, then allowed
  { SupplyGuard g; g.feed(12.5f, 1000); g.feed(14.1f, 2000); CHECK(!g.steady(2100)); g.feed(14.2f, 3000); CHECK(g.steady(3100)); }
  // Jump just under 1 V: allowed
  { SupplyGuard g; g.feed(12.5f, 1000); g.feed(13.4f, 2000); CHECK(g.steady(2100)); }
  // Slow sag: each step small, but once under 11 V it's held
  { SupplyGuard g; float v = 12.6f; uint32_t t = 0; bool heldAbove = false;
    for (; v > 10.0f; v -= 0.1f, t += 1000) { g.feed(v, t); if (v >= 11.05f && !g.steady(t)) heldAbove = true; }
    CHECK(!heldAbove && !g.steady(t)); }
  // a low reading followed by silence (adapter dropped out): held for SUPPLY_LOW_HOLD_MS, not 30 s
  { SupplyGuard g; g.feed(9.0f, 1000); CHECK(!g.steady(1001 + SUPPLY_STALE_MS)); CHECK(!g.steady(1000 + SUPPLY_LOW_HOLD_MS)); CHECK(g.steady(1001 + SUPPLY_LOW_HOLD_MS)); }
  // a jump followed by silence: an old reading, fine after SUPPLY_STALE_MS
  { SupplyGuard g; g.feed(14.0f, 1000); g.feed(12.5f, 2000); CHECK(!g.steady(2000 + SUPPLY_STALE_MS)); CHECK(g.steady(2001 + SUPPLY_STALE_MS)); }
  // millis() wrap: a reading just before the wrap is still fresh just after it
  { SupplyGuard g; g.feed(9.0f, 0xFFFFFF00u); CHECK(!g.steady(0x00000100u)); }
  // NaN / inf readings are ignored
  { SupplyGuard g; g.feed(9.0f, 1000); g.feed(NAN, 1500); g.feed(INFINITY, 1600); CHECK(!g.steady(1700)); }

  // Reset kinds (numbers as in ESP-IDF 5.x esp_system.h): brownout (9) and power glitch (14)
  // are supply dips; the three watchdogs are freezes; panic and CPU lock-up are crashes
  CHECK(resetKindOf(9) == RK_BROWNOUT && resetKindOf(14) == RK_BROWNOUT);
  CHECK(resetKindOf(1) == RK_POWERON);
  CHECK(resetKindOf(5) == RK_FREEZE && resetKindOf(6) == RK_FREEZE && resetKindOf(7) == RK_FREEZE);
  CHECK(resetKindOf(4) == RK_CRASH && resetKindOf(15) == RK_CRASH && resetKindOf(3) == RK_SOFTWARE);
  CHECK(resetKindOf(0) == RK_OTHER && resetKindOf(2) == RK_OTHER && resetKindOf(8) == RK_OTHER && resetKindOf(99) == RK_OTHER);

  // Reset log: counts and the last-8 ring
  { ResetLog l; memset(&l, 0, sizeof l);
    resetLogAdd(l, RK_POWERON); resetLogAdd(l, RK_BROWNOUT); resetLogAdd(l, RK_BROWNOUT);
    CHECK(l.boots == 3 && l.count[RK_BROWNOUT] == 2 && l.count[RK_POWERON] == 1);
    CHECK(l.last[(l.head + RESET_LOG_LAST - 1) % RESET_LOG_LAST] == RK_BROWNOUT);
    for (int i = 0; i < 20; i++) resetLogAdd(l, RK_CRASH);
    CHECK(l.head < RESET_LOG_LAST && l.count[RK_CRASH] == 20 && l.boots == 23);
    l.head = 200; resetLogAdd(l, RK_FREEZE);                       // a bad head from flash is reset, not overrun
    CHECK(l.last[0] == RK_FREEZE && l.head == 1);
    l.count[RK_OTHER] = 0xFFFF; resetLogAdd(l, (ResetKind)77);     // out-of-range kind, saturating count
    CHECK(l.count[RK_OTHER] == 0xFFFF);
  }

  printf("power_guard: %d checks, %d failed\n", runs, fails);
  return fails ? 1 : 0;
}
