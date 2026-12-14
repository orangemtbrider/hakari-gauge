// Trans temp self-check (TRANS_TOYOTA_EXT trucks: GX470, 4th-gen 4Runner V8 and V6).
//
// On 2003-04 trucks (ISO/KWP, mode 01 PID B4) there's only one candidate, so the same
// cold-start test simply confirms or rejects the B4 reading. The rest of this note is
// about 2005+ CAN trucks.
//
// Which bytes of the 21D9 reply hold the pan temp isn't settled (see
// TRANS_TOYOTA_EXT in the sketch): the owner write-ups say bytes 4-5, one ScanGauge
// variant reads one byte earlier. Reading the wrong bytes gives a number that
// looks real but isn't, which is worse than no number. So the dash decodes both
// layouts and lets the truck tell it which one is right:
//
// After a cold soak (parked for hours) the trans fluid, coolant and intake air are
// all at about the outside temperature. On such a start the right layout reads
// within COLD_MATCH_C of coolant; the wrong one reads half of one sensor and half
// of another, which lands far away. One match confirms that layout (saved). No
// match on EXT_FAIL_AFTER cold starts in a row and the trans tile shows N/A.
//
// Pure logic, no Arduino calls, so tools/test can check it on the Mac.
#pragma once
#include <stdint.h>
#include <math.h>

// Saved state ("extLay" in flash)
#define EXT_L0        0      // the configured bytes (TOYOTA_EXT_PAN_BYTE / _TC_BYTE): confirmed
#define EXT_L1        1      // one byte earlier: confirmed
#define EXT_FAILED    0xFE   // neither matched on a cold start, twice: trans shows N/A
#define EXT_UNCHECKED 0xFF   // no cold start seen yet: shown as "TRANS?"

#ifndef EXT_COLD_MAX_C
#define EXT_COLD_MAX_C   40.0f   // coolant at or below this counts as a cold engine
#endif
#ifndef EXT_COLD_IAT_GAP
#define EXT_COLD_IAT_GAP 6.0f    // ...and within this of intake air (soaked, not just cooling down)
#endif
#ifndef EXT_COLD_RUN_MS
#define EXT_COLD_RUN_MS  120000  // ...with the engine running at most this long (0 = not running)
#endif
#ifndef EXT_MATCH_C
#define EXT_MATCH_C      8.0f    // a layout matches when its pan temp is this close to coolant
#endif
#ifndef EXT_FAIL_AFTER
#define EXT_FAIL_AFTER   2       // cold starts in a row with no match before N/A
#endif

// Cold-start verdicts
#define EXT_V_NOT_COLD  -1   // not a cold soak: no conclusion
#define EXT_V_BOTH      -2   // both layouts matched: no conclusion
#define EXT_V_NONE      -3   // neither matched

// Is this a cold soak? Coolant and intake air both fresh, both cold, close together,
// and the engine either off or only just started.
inline bool extIsColdSoak(float coolant, float iat, uint32_t engineRunMs) {
  if (isnan(coolant) || isnan(iat)) return false;
  return coolant <= EXT_COLD_MAX_C && fabsf(coolant - iat) <= EXT_COLD_IAT_GAP && engineRunMs <= EXT_COLD_RUN_MS;
}

// Which layout read like the coolant? ok0/ok1 = that layout decoded a pan temp.
inline int extColdVerdict(float coolant, bool ok0, float pan0, bool ok1, float pan1) {
  bool m0 = ok0 && !isnan(pan0) && fabsf(pan0 - coolant) <= EXT_MATCH_C;
  bool m1 = ok1 && !isnan(pan1) && fabsf(pan1 - coolant) <= EXT_MATCH_C;
  if (m0 && m1) return EXT_V_BOTH;
  if (m0) return EXT_L0;
  if (m1) return EXT_L1;
  return EXT_V_NONE;
}

// The next saved state after a verdict. misses = cold starts in a row with no match.
// A match always wins (also out of FAILED, or switching layouts if the dash moved
// to another truck). A miss on a confirmed layout drops back to UNCHECKED first, so
// one odd start can't blank a truck that has worked; EXT_FAIL_AFTER misses in a row fail.
inline uint8_t extNextState(uint8_t state, uint8_t &misses, int verdict) {
  if (verdict == EXT_L0 || verdict == EXT_L1) { misses = 0; return (uint8_t)verdict; }
  if (verdict != EXT_V_NONE) return state;
  if (misses < 255) misses++;
  if (misses >= EXT_FAIL_AFTER) return EXT_FAILED;
  return (state == EXT_FAILED) ? EXT_FAILED : EXT_UNCHECKED;
}

// Anything read back from flash that isn't a known state counts as unchecked.
inline uint8_t extSanitize(uint8_t s) {
  return (s == EXT_L0 || s == EXT_L1 || s == EXT_FAILED) ? s : EXT_UNCHECKED;
}
