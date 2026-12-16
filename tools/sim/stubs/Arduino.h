// Mac-side stand-in for the Arduino core, just enough for the dash simulator
// (tools/sim). Nothing here runs on the board.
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

uint32_t millis();                       // the simulator sets the clock
inline unsigned long micros() { return millis() * 1000UL; }
inline void delay(uint32_t) {}
inline void yield() {}
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
inline int  digitalRead(int) { return 0; }
inline int  analogRead(int) { return 0; }
inline void analogSetPinAttenuation(int, int) {}
inline void tone(int, int, int = 0) {}
inline bool ledcAttach(int, int, int) { return true; }
inline void ledcWrite(int, int) {}
// ESP.getFreeHeap() and friends (diag): fixed numbers on the Mac
struct EspStub {
  uint32_t getFreeHeap() { return 150000; }
  uint32_t getMinFreeHeap() { return 120000; }
  uint32_t getMaxAllocHeap() { return 100000; }
};
static EspStub ESP;
inline long map(long x, long a, long b, long c, long d) { return (x - a) * (d - c) / (b - a) + c; }

// Stream as in the real core: what the dash hands to ELMduino
class Stream : public Print {
 public:
  virtual int available() = 0;
  virtual int read() = 0;
  virtual int peek() { return -1; }
  virtual void flush() {}
};

struct HardwareSerialStub : public Print {
  void begin(long) {}
  size_t write(uint8_t) override { return 1; }
  int printf(const char *, ...) { return 0; }
  int available() { return 0; }   // nothing typed on the simulator's serial port
  int read() { return -1; }
};
extern HardwareSerialStub Serial;
