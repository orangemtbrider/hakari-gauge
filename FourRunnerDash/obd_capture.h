// OBD capture: records what the truck and adapter said, for replay in the stress
// harness (docs/obd-capture-format.md).
//
// Every byte between the ELM code and the adapter passes straight through. With
// capture on ("capture on" over USB) each exchange is also printed on USB serial as one
// line: "CAP<TAB>t_ms<TAB>command<TAB>latency_ms<TAB>reply<TAB>flags". It only listens:
// nothing it does changes what is sent to the truck or what the dash reads back.
#pragma once
#include <Arduino.h>

class CaptureStream : public Stream {
 public:
  Stream *link = nullptr;          // the real link (Bluetooth or the wired interpreter)
  Print  *out = nullptr;           // where CAP lines go (USB serial)
  uint32_t (*clock)() = nullptr;
  uint32_t lines = 0;              // exchanges printed since capture on

  // Recording starts at the next command boundary, so a command half-sent when it's
  // turned on isn't recorded as a shorter, different command.
  void start(bool on) { on_ = on; synced_ = false; cmdLen_ = nextLen_ = 0; replyLen_ = 0; waiting_ = false; cut_ = nextCut_ = false; lines = 0; }
  bool capturing() const { return on_; }

  using Print::write;
  size_t write(uint8_t c) override { tx(c); return link->write(c); }
  size_t write(const uint8_t *b, size_t n) override { for (size_t i = 0; i < n; i++) tx(b[i]); return link->write(b, n); }
  int available() override { return link->available(); }
  int read() override { int c = link->read(); if (c >= 0) rx((uint8_t)c); return c; }
  int peek() override { return link->peek(); }
  void flush() override { link->flush(); }

 private:
  bool on_ = false, waiting_ = false, synced_ = false, cut_ = false, nextCut_ = false;   // cut = didn't fit
  char cmd_[24], next_[24], reply_[400];
  uint8_t cmdLen_ = 0, nextLen_ = 0;
  uint16_t replyLen_ = 0;
  uint32_t sentMs_ = 0;

  void tx(uint8_t c) {
    if (!on_) return;
    if (c == '\r') {
      if (!synced_) { synced_ = true; nextLen_ = 0; return; }
      if (waiting_) emit("timeout");               // a new command before the last one's '>'
      memcpy(cmd_, next_, nextLen_); cmdLen_ = nextLen_; cmd_[cmdLen_] = 0;
      cut_ = nextCut_; nextCut_ = false;
      nextLen_ = 0; replyLen_ = 0; reply_[0] = 0;
      sentMs_ = clock ? clock() : 0;
      waiting_ = cmdLen_ > 0;
    } else if (c != ' ' && c != '\n') {
      if (nextLen_ < sizeof(next_) - 1) next_[nextLen_++] = (char)toupper(c); else nextCut_ = true;
    }
  }
  void rx(uint8_t c) {
    if (!on_ || !waiting_) return;
    if (c == '>') { emit(""); waiting_ = false; return; }
    char e[5];
    if (c == '\r') strcpy(e, "\\r");
    else if (c == '\n') strcpy(e, "\\n");
    else if (c == '\\') strcpy(e, "\\\\");
    else if (c >= 32 && c < 127) { e[0] = (char)c; e[1] = 0; }
    else snprintf(e, sizeof e, "\\x%02X", c);
    size_t n = strlen(e);
    if (replyLen_ + n < sizeof(reply_)) { memcpy(reply_ + replyLen_, e, n + 1); replyLen_ += n; } else cut_ = true;
  }
  void emit(const char *flag) {
    if (!out) return;
    char b[sizeof(reply_) + 80];
    uint32_t now = clock ? clock() : 0;
    // A command or reply too long for the buffers is marked, never passed off as whole
    snprintf(b, sizeof b, "CAP\t%lu\t%s\t%lu\t%s\t%s\n", (unsigned long)sentMs_, cmd_, (unsigned long)(now - sentMs_), reply_, cut_ ? "truncated" : flag);
    out->print(b);
    lines++;
    cut_ = false;
  }
};
