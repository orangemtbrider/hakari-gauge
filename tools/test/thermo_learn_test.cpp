// Unit tests for FourRunnerDash/thermo_learn.h (learned thermostat threshold).
//   c++ -std=c++17 -I FourRunnerDash tools/test/thermo_learn_test.cpp -o /tmp/tlt && /tmp/tlt
#include "thermo_learn.h"
#include <stdio.h>
#include <math.h>

static int fails = 0, runs = 0;
#define CHECK(cond) do { runs++; if (!(cond)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)
#define NEAR(a, b) (fabsf((a) - (b)) < 0.01f)

int main() {
  uint8_t warm[8] = { 92, 93, 94, 92, 93, 94, 92, 93 };
  // Not enough trips yet: the manual's value
  CHECK(NEAR(thermoThreshold(warm, 7, 8, 80, 84, 6), 80));
  // Normal truck at ~93: 93 - 6 = 87, capped at the manual's 84
  CHECK(NEAR(thermoThreshold(warm, 8, 8, 80, 84, 6), 84));
  // Truck running at ~88: 82
  uint8_t mid[8] = { 88, 88, 87, 89, 88, 88, 88, 125 };   // one towing outlier
  CHECK(NEAR(thermoMedian(mid, 8), 88));
  CHECK(NEAR(thermoThreshold(mid, 8, 8, 80, 84, 6), 82));
  // Cool-running truck (or a thermostat already failing when learning began): never below the manual
  uint8_t cool[8] = { 83, 82, 83, 84, 83, 82, 83, 83 };
  CHECK(NEAR(thermoThreshold(cool, 8, 8, 80, 84, 6), 80));
  // Profile without a range top: learning off
  CHECK(NEAR(thermoThreshold(warm, 8, 8, 80, 80, 6), 80));
  // Median: odd and even, input unchanged
  uint8_t odd[3] = { 90, 70, 80 };
  CHECK(NEAR(thermoMedian(odd, 3), 80) && odd[0] == 90 && odd[1] == 70);
  uint8_t two[2] = { 80, 90 };
  CHECK(NEAR(thermoMedian(two, 2), 85));
  CHECK(NEAR(thermoMedian(two, 0), 0));
  // Samples
  CHECK(thermoGoodSample(80, 80) && thermoGoodSample(95, 80));
  CHECK(!thermoGoodSample(79.5f, 80) && !thermoGoodSample(131, 80));
  printf("%d of %d checks passed\n", runs - fails, runs);
  return fails ? 1 : 0;
}
