// Mac-side stand-in for the Arduino core, for the stress harness (tools/stress).
// Like tools/sim/stubs/Arduino.h, plus: a simulated clock that delay() and
// busy-waiting advance, a Stream class (so the real ELMduino library compiles),
// and recorders for the LED, backlight and speaker. Nothing here runs on the board.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <cctype>
#include <cstdarg>
#include <strings.h>
#include <string>
#include <algorithm>
#include "WString.h"
#include "Print.h"

using std::min; using std::max;
typedef uint8_t byte;
typedef bool boolean;
class __FlashStringHelper;
#define PROGMEM
#define F(s) (s)
#define pgm_read_byte(a) (*(const uint8_t *)(a))
#define pgm_read_word(a) (*(const uint16_t *)(a))
#define pgm_read_dword(a) (*(const uint32_t *)(a))
#define pgm_read_ptr(a) (*(void * const *)(a))
#define HIGH 1
#define LOW 0
#define OUTPUT 1
#define INPUT 0
#define DEC 10
#define HEX 16
#define ADC_0db 0
#define PI 3.14159265358979323846
#define constrain(a, lo, hi) ((a) < (lo) ? (lo) : ((a) > (hi) ? (hi) : (a)))

// ---- simulated time (stress.cpp owns it) ----
extern uint64_t simUs;                   // microseconds since the harness started
uint32_t millis();                       // (uint32_t)(simUs / 1000 + offset): wraps like the board
inline unsigned long micros() { return (unsigned long)simUs; }
void delay(uint32_t ms);
inline void delayMicroseconds(uint32_t us) { simUs += us; }
inline void yield() {}

inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
inline int  digitalRead(int) { return 0; }
int  analogRead(int pin);                // the light sensor: stress.cpp sets it
uint32_t analogReadMilliVolts(int pin);  // the wired board's battery divider: stress.cpp
inline void analogSetPinAttenuation(int, int) {}
void tone(int pin, int freq, int ms = 0); // recorded (beep counting)
inline void noTone(int) {}
inline bool ledcAttach(int, int, int) { return true; }
void ledcWrite(int pin, int duty);        // recorded (LED colour, backlight)
// ESP.getFreeHeap() and friends (diag): fixed numbers on the Mac
struct EspStub {
  uint32_t getFreeHeap() { return 150000; }
  uint32_t getMinFreeHeap() { return 120000; }
  uint32_t getMaxAllocHeap() { return 100000; }
};
static EspStub ESP;
inline long map(long x, long a, long b, long c, long d) { return (x - a) * (d - c) / (b - a) + c; }

class Stream : public Print {
 public:
  virtual int available() = 0;
  virtual int read() = 0;
  virtual int peek() { return -1; }
  virtual void flush() {}
  using Print::write;
};

// USB serial: output goes to the harness log (if on); input can be scripted
struct HardwareSerialStub : public Stream {
  void begin(long) {}
  size_t write(uint8_t c) override;
  int printf(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
  int available() override;
  int read() override;
};
extern HardwareSerialStub Serial;
