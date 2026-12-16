// Car power: when it's safe to write flash, and a log of why the board restarted.
//
// The dash runs off the truck through a USB adapter. Cranking pulls the battery down
// to 9-10 V for a second or two, and a dying battery sags slowly; either can reset
// the ESP32 (brownout) or cut power in the middle of a flash write. So routine saves
// (odometer, heat time, the trip at a stop) wait while the truck's battery reading is
// low or has just jumped; they go through at the next steady reading. Saves the owner
// asks for (a setting, an odometer entry) are never held back.
//
// Pure logic, no Arduino calls, so tools/test can check it on the Mac.
#pragma once
#include <stdint.h>
#include <math.h>

#ifndef SUPPLY_MIN_V
#define SUPPLY_MIN_V     11.0f    // below this: cranking or a flat battery
#endif
#ifndef SUPPLY_STEP_V
#define SUPPLY_STEP_V    1.0f     // a jump this big between two readings: crank, start or load dump
#endif
#ifndef SUPPLY_STALE_MS
#define SUPPLY_STALE_MS  30000    // older readings say nothing about now
#endif
#ifndef SUPPLY_LOW_HOLD_MS
#define SUPPLY_LOW_HOLD_MS 300000 // ...except a low one: the adapter often drops out in a deep
#endif                            // crank or on a dying battery, so silence after "low" isn't "fine"

struct SupplyGuard {
  float last = NAN, prev = NAN;
  uint32_t lastMs = 0;
  void feed(float v, uint32_t nowMs) {
    if (isnan(v) || isinf(v)) return;
    prev = last; last = v; lastMs = nowMs;
  }
  // Safe to write flash now? No reading (wired board without a divider) or only an
  // old one: yes, because holding saves forever would lose more than it protects.
  // A low last reading holds for longer (SUPPLY_LOW_HOLD_MS) before it counts as old.
  bool steady(uint32_t nowMs) const {
    if (isnan(last)) return true;
    uint32_t age = nowMs - lastMs;
    if (last < SUPPLY_MIN_V) return age > SUPPLY_LOW_HOLD_MS;
    if (age > SUPPLY_STALE_MS) return true;
    if (!isnan(prev) && fabsf(last - prev) >= SUPPLY_STEP_V) return false;
    return true;
  }
};

// ---- Reset log (saved as a checked record, see saved_block.h) ----
enum ResetKind : uint8_t { RK_POWERON = 0, RK_BROWNOUT, RK_FREEZE, RK_CRASH, RK_SOFTWARE, RK_OTHER, RK_COUNT };
static const char *const RESET_KIND_NAMES[RK_COUNT] = { "power-on", "brownout", "freeze", "crash", "software", "other" };
#define RESET_LOG_LAST 8

struct ResetLog {
  uint16_t boots;                  // every start, any reason
  uint16_t count[RK_COUNT];        // per kind (stop at 65535)
  uint8_t  last[RESET_LOG_LAST];   // most recent kinds, newest at head - 1
  uint8_t  head;                   // next write position in last[]
  uint8_t  pad;
};

// esp_reset_reason_t values as numbers (ESP-IDF 5.x esp_system.h), so this runs on the
// Mac. The sketch checks them against the real enum at compile time (static_assert).
#define RST_POWERON 1
#define RST_SW 3
#define RST_PANIC 4
#define RST_INT_WDT 5
#define RST_TASK_WDT 6
#define RST_WDT 7
#define RST_BROWNOUT 9
#define RST_PWR_GLITCH 14
#define RST_CPU_LOCKUP 15
inline ResetKind resetKindOf(int espReason) {
  switch (espReason) {
    case RST_POWERON:  return RK_POWERON;
    case RST_BROWNOUT: case RST_PWR_GLITCH: return RK_BROWNOUT;    // supply dipped
    case RST_INT_WDT: case RST_TASK_WDT: case RST_WDT: return RK_FREEZE;
    case RST_PANIC: case RST_CPU_LOCKUP: return RK_CRASH;
    case RST_SW:       return RK_SOFTWARE;
    default:           return RK_OTHER;   // unknown, external pin, deep sleep, SDIO, USB, JTAG, efuse
  }
}

inline void resetLogAdd(ResetLog &l, ResetKind k) {
  if (l.boots < 0xFFFF) l.boots++;
  if (k >= RK_COUNT) k = RK_OTHER;
  if (l.count[k] < 0xFFFF) l.count[k]++;
  if (l.head >= RESET_LOG_LAST) l.head = 0;
  l.last[l.head] = (uint8_t)k;
  l.head = (uint8_t)((l.head + 1) % RESET_LOG_LAST);
}
