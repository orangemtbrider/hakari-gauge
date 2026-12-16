// Unit tests for FourRunnerDash/trans_check.h (the trans byte-layout self-check).
//   c++ -std=c++17 -I FourRunnerDash tools/test/trans_check_test.cpp -o /tmp/tct && /tmp/tct
#include "trans_check.h"
#include <stdio.h>

static int fails = 0, runs = 0;
#define CHECK(cond) do { runs++; if (!(cond)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

int main() {
  // Cold soak detection
  CHECK(extIsColdSoak(12, 10, 0));            // parked overnight, key on, engine off
  CHECK(extIsColdSoak(-25, -22, 60000));      // winter, engine just started
  CHECK(!extIsColdSoak(55, 20, 0));           // still warm from the last drive
  CHECK(!extIsColdSoak(38, 20, 0));           // cooling down: coolant far above intake air
  CHECK(!extIsColdSoak(12, 10, 300000));      // engine already ran 5 min
  CHECK(!extIsColdSoak(NAN, 10, 0));

  // Verdicts
  CHECK(extColdVerdict(12, true, 14, true, 184) == EXT_L0);
  CHECK(extColdVerdict(12, true, 199, true, 11) == EXT_L1);
  CHECK(extColdVerdict(12, true, 199, true, 184) == EXT_V_NONE);
  CHECK(extColdVerdict(12, true, 13, true, 15) == EXT_V_BOTH);
  CHECK(extColdVerdict(12, false, 12, true, 12) == EXT_L1);    // L0 didn't decode
  CHECK(extColdVerdict(12, false, 0, false, 0) == EXT_V_NONE);
  CHECK(extColdVerdict(12, true, 20.5f, true, 200) == EXT_V_NONE);   // 8.5 C off: not a match
  // Tie broken by the converter: only a tie changes
  CHECK(extColdVerdictTc(12, true, 13, true, 11, true, 15, true, 150) == EXT_L0);
  CHECK(extColdVerdictTc(12, true, 13, true, 150, true, 15, true, 12) == EXT_L1);
  CHECK(extColdVerdictTc(12, true, 13, true, 11, true, 15, true, 14) == EXT_V_BOTH);   // both converters match
  CHECK(extColdVerdictTc(12, true, 13, false, 0, true, 15, false, 0) == EXT_V_BOTH);  // no converter: still a tie
  CHECK(extColdVerdictTc(12, true, 13, true, 99, true, 15, true, 150) == EXT_V_BOTH); // neither converter matches
  CHECK(extColdVerdictTc(12, true, 14, true, 150, true, 184, true, 12) == EXT_L0);    // not a tie: converter ignored
  CHECK(extColdVerdictTc(12, true, 199, true, 12, true, 184, true, 12) == EXT_V_NONE);

  // State machine
  uint8_t m = 0;
  CHECK(extNextState(EXT_UNCHECKED, m, EXT_L0) == EXT_L0 && m == 0);
  CHECK(extNextState(EXT_L0, m, EXT_V_BOTH) == EXT_L0 && m == 0);       // no conclusion: unchanged
  CHECK(extNextState(EXT_L0, m, EXT_L1) == EXT_L1);                     // dash moved trucks
  m = 0;
  CHECK(extNextState(EXT_L1, m, EXT_V_NONE) == EXT_UNCHECKED && m == 1); // one miss: unconfirmed
  CHECK(extNextState(EXT_UNCHECKED, m, EXT_V_NONE) == EXT_FAILED && m == 2);
  CHECK(extNextState(EXT_FAILED, m, EXT_V_NONE) == EXT_FAILED && m == 3);
  CHECK(extNextState(EXT_FAILED, m, EXT_L0) == EXT_L0 && m == 0);       // recovers
  m = 255;
  CHECK(extNextState(EXT_FAILED, m, EXT_V_NONE) == EXT_FAILED && m == 255);   // no wrap

  // Saved values
  CHECK(extSanitize(EXT_L0) == EXT_L0 && extSanitize(EXT_L1) == EXT_L1 && extSanitize(EXT_FAILED) == EXT_FAILED);
  CHECK(extSanitize(7) == EXT_UNCHECKED && extSanitize(EXT_UNCHECKED) == EXT_UNCHECKED);

  // Unconfirmed layout (TRANS?): a reading is shown only if it is a believable trans temp
  CHECK(extUnconfPlausible(85, -40, 215, true, 80, 110));     // near coolant: shown
  CHECK(extUnconfPlausible(115, -40, 215, true, 80, 110));    // 35 above coolant: still shown
  CHECK(!extUnconfPlausible(116, -40, 215, true, 80, 110));   // further above coolant: hidden
  CHECK(extUnconfPlausible(20, -40, 215, true, 80, 110));     // low always passes
  CHECK(extUnconfPlausible(100, -40, 215, false, NAN, 110));  // no coolant reading: below warning shown
  CHECK(!extUnconfPlausible(110, -40, 215, false, NAN, 110)); // no coolant reading: at warning hidden
  CHECK(!extUnconfPlausible(180, -40, 215, false, NAN, 110)); // no coolant reading: can't raise an alarm
  CHECK(!extUnconfPlausible(NAN, -40, 215, true, 80, 110));
  CHECK(!extUnconfPlausible(-41, -40, 215, true, 80, 110) && !extUnconfPlausible(216, -40, 215, true, 80, 110));

  printf("%d of %d checks passed\n", runs - fails, runs);
  return fails ? 1 : 0;
}
