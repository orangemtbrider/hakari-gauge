// Thermostat check, learned threshold.
//
// The plain check passes a trip once coolant reaches THERMO_OK_C (the start of the
// thermostat's opening range in the repair manual). A truck that normally runs at
// 90+ C but now only reaches 81 C has a thermostat sticking open, and the plain
// check misses it. So the dash learns this truck's normal warm coolant level:
//
//  - Each trip that passes the plain check gives one sample: its max coolant after
//    THERMO_DRIVE_MIN minutes of driving.
//  - After THERMO_LEARN_TRIPS samples, the threshold becomes their median minus
//    THERMO_LEARN_MARGIN, clamped to THERMO_OK_C .. THERMO_OK_MAX_C, and is frozen.
//
// Never below THERMO_OK_C, so learning can't make the check weaker than the manual.
// Never above THERMO_OK_MAX_C (the top of the manual's opening range): a healthy
// thermostat in winter can sit near there, so higher would give false CHECKs.
// Frozen once learned, so a thermostat that fails slowly can't drag it down.
// A profile that doesn't set THERMO_OK_MAX_C keeps the plain check (max = min).
//
// Pure logic, no Arduino calls, so tools/test can check it on the Mac.
#pragma once
#include <stdint.h>

#ifndef THERMO_LEARN_TRIPS
#define THERMO_LEARN_TRIPS  8      // good trips before the threshold is learned (max 16)
#endif
#ifndef THERMO_LEARN_MARGIN
#define THERMO_LEARN_MARGIN 6.0f   // C below the truck's normal warm level
#endif

// Median of n samples (whole C), without changing them. n <= 16.
inline float thermoMedian(const uint8_t *s, uint8_t n) {
  uint8_t t[16];
  if (n == 0) return 0;
  if (n > 16) n = 16;
  for (uint8_t i = 0; i < n; i++) t[i] = s[i];
  for (uint8_t i = 1; i < n; i++)                  // insertion sort: n is tiny
    for (uint8_t j = i; j > 0 && t[j - 1] > t[j]; j--) { uint8_t x = t[j]; t[j] = t[j - 1]; t[j - 1] = x; }
  return (n & 1) ? t[n / 2] : (t[n / 2 - 1] + t[n / 2]) / 2.0f;
}

// The threshold to use: okMin until `need` samples are in, then the learned value.
inline float thermoThreshold(const uint8_t *s, uint8_t n, uint8_t need, float okMin, float okMax, float margin) {
  if (okMax <= okMin || n < need || need == 0) return okMin;
  float t = thermoMedian(s, need) - margin;
  if (t < okMin) t = okMin;
  if (t > okMax) t = okMax;
  return t;
}

// Does this trip count as a learning sample? It passed the plain check, and the
// value is a sane coolant temperature.
inline bool thermoGoodSample(float tripMax, float okMin) {
  return tripMax >= okMin && tripMax <= 130;
}
