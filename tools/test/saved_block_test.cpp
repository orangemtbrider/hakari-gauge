// Unit tests for FourRunnerDash/saved_block.h (checked records with a last-good copy).
//   c++ -std=c++17 -I FourRunnerDash tools/test/saved_block_test.cpp -o /tmp/sbt && /tmp/sbt
#include "saved_block.h"
#include <stdio.h>
#include <map>
#include <string>
#include <vector>

static int fails = 0, runs = 0;
#define CHECK(cond) do { runs++; if (!(cond)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

// A store like Preferences. tear = the next put keeps only the first `tear` bytes of the
// new record and the rest of the old one (or zeros): a cut-off write that is still the
// right length, the case NVS's own checks can't see from our side.
struct FakeStore {
  std::map<std::string, std::vector<uint8_t>> m;
  long tear = -1;
  size_t getBytesLength(const char *k) { auto i = m.find(k); return i == m.end() ? 0 : i->second.size(); }
  size_t getBytes(const char *k, void *b, size_t n) {
    auto i = m.find(k); if (i == m.end() || i->second.size() > n) return 0;
    memcpy(b, i->second.data(), i->second.size()); return i->second.size();
  }
  size_t putBytes(const char *k, const void *d, size_t n) {
    std::vector<uint8_t> v((const uint8_t *)d, (const uint8_t *)d + n);
    if (tear >= 0) {
      std::vector<uint8_t> old = m.count(k) ? m[k] : std::vector<uint8_t>();
      for (size_t i = (size_t)tear; i < n; i++) v[i] = i < old.size() ? old[i] : 0;
      tear = -1;
    }
    m[k] = v; return n;
  }
  bool remove(const char *k) { return m.erase(k) > 0; }
  bool isKey(const char *k) { return m.count(k) > 0; }
};

struct Rec { uint32_t a, b; uint8_t c[8]; };

int main() {
  // CRC-32 known value ("123456789" -> CBF43926)
  CHECK(sbCrc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);

  // Round trip; slots alternate; nothing saved yet = -1
  {
    FakeStore s; SavedBlock b = SAVED_BLOCK("tA", "tB", 1);
    Rec r = { 1, 2, { 3 } }, o;
    CHECK(!sbExists(s, b));
    CHECK(sbLoad(s, b, &o, sizeof o) == -1 && b.slot == -1);
    CHECK(sbSave(s, b, &r, sizeof r) && b.slot == 0 && s.isKey("tA") && !s.isKey("tB"));
    r.a = 10; CHECK(sbSave(s, b, &r, sizeof r) && b.slot == 1);
    r.a = 20; CHECK(sbSave(s, b, &r, sizeof r) && b.slot == 0);
    SavedBlock fresh = SAVED_BLOCK("tA", "tB", 1);
    CHECK(sbExists(s, fresh));
    CHECK(sbLoad(s, fresh, &o, sizeof o) == (int)sizeof o && o.a == 20 && fresh.slot == 0 && fresh.bad == 0);
  }

  // Every single-byte change anywhere in the newest record is caught (falls back to the older copy)
  {
    FakeStore s; SavedBlock b = SAVED_BLOCK("tA", "tB", 1);
    Rec r = { 111, 0, { 0 } }, o;
    sbSave(s, b, &r, sizeof r); r.a = 222; sbSave(s, b, &r, sizeof r);   // B is newest
    std::vector<uint8_t> good = s.m["tB"];
    int missed = 0;
    for (size_t i = 0; i < good.size(); i++) for (int bit = 0; bit < 8; bit++) {
      s.m["tB"] = good; s.m["tB"][i] ^= (uint8_t)(1 << bit);
      SavedBlock l = SAVED_BLOCK("tA", "tB", 1);
      int n = sbLoad(s, l, &o, sizeof o);
      if (!(n == (int)sizeof o && o.a == 111 && l.slot == 0 && l.bad == 1)) missed++;
    }
    CHECK(missed == 0);
  }

  // Torn write: the new record keeps the right length but half of it is the old bytes.
  // The load uses the previous good copy, and the next save goes back over the torn slot.
  {
    FakeStore s; SavedBlock b = SAVED_BLOCK("tA", "tB", 1);
    Rec r = { 5, 5, { 5 } }, o;
    sbSave(s, b, &r, sizeof r);                 // A, seq 0
    r.a = 6; sbSave(s, b, &r, sizeof r);        // B, seq 1
    r.a = 7; s.tear = 9; sbSave(s, b, &r, sizeof r);   // A torn (header + 4 data bytes new)
    SavedBlock l = SAVED_BLOCK("tA", "tB", 1);
    CHECK(sbLoad(s, l, &o, sizeof o) == (int)sizeof o && o.a == 6 && l.slot == 1 && l.bad == 1);
    r.a = 8; CHECK(sbSave(s, l, &r, sizeof r) && l.slot == 0);   // rewrites the torn slot
    SavedBlock l2 = SAVED_BLOCK("tA", "tB", 1);
    CHECK(sbLoad(s, l2, &o, sizeof o) == (int)sizeof o && o.a == 8 && l2.bad == 0);
  }

  // Both slots bad: -1 (caller uses defaults), but the block still "exists" so the
  // caller doesn't go back to an out-of-date old key
  {
    FakeStore s; SavedBlock b = SAVED_BLOCK("tA", "tB", 1);
    Rec r = { 1, 1, { 1 } }, o;
    sbSave(s, b, &r, sizeof r); sbSave(s, b, &r, sizeof r);
    s.m["tA"][6] ^= 1; s.m["tB"].pop_back();
    SavedBlock l = SAVED_BLOCK("tA", "tB", 1);
    CHECK(sbLoad(s, l, &o, sizeof o) == -1 && l.bad == 2 && sbExists(s, l));
  }

  // Wrong layout version, wrong length, too long for the caller, junk: all refused
  {
    FakeStore s; SavedBlock v1 = SAVED_BLOCK("tA", "tB", 1), v2 = SAVED_BLOCK("tA", "tB", 2);
    Rec r = { 1, 2, { 3 } }, o; uint8_t small[4];
    sbSave(s, v1, &r, sizeof r);
    CHECK(sbLoad(s, v2, &o, sizeof o) == -1);
    CHECK(sbLoad(s, v1, small, sizeof small) == -1);
    s.m["tA"] = std::vector<uint8_t>(5, 0xAB);
    CHECK(sbLoad(s, v1, &o, sizeof o) == -1);
    s.m["tA"] = std::vector<uint8_t>(200, 0x48);
    CHECK(sbLoad(s, v1, &o, sizeof o) == -1);
  }

  // Variable length (thermostat samples): the length saved comes back
  {
    FakeStore s; SavedBlock b = SAVED_BLOCK("tA", "tB", 1);
    uint8_t d[8] = { 90, 91, 92 }, o[8] = { 0 };
    sbSave(s, b, d, 3);
    SavedBlock l = SAVED_BLOCK("tA", "tB", 1);
    CHECK(sbLoad(s, l, o, sizeof o) == 3 && o[2] == 92);
  }

  // Sequence wrap: 255 -> 0 is still "newer"
  {
    CHECK(sbNewer(0, 255) && !sbNewer(255, 0) && sbNewer(1, 0) && !sbNewer(7, 7));
    FakeStore s; SavedBlock b = SAVED_BLOCK("tA", "tB", 1);
    Rec r = { 0, 0, { 0 } }, o;
    for (int i = 0; i < 300; i++) { r.a = (uint32_t)i; sbSave(s, b, &r, sizeof r); }
    SavedBlock l = SAVED_BLOCK("tA", "tB", 1);
    CHECK(sbLoad(s, l, &o, sizeof o) == (int)sizeof o && o.a == 299);
  }

  // Remove forgets both slots
  {
    FakeStore s; SavedBlock b = SAVED_BLOCK("tA", "tB", 1);
    Rec r = { 1, 1, { 1 } }, o;
    sbSave(s, b, &r, sizeof r); sbSave(s, b, &r, sizeof r); sbRemove(s, b);
    CHECK(!sbExists(s, b) && sbLoad(s, b, &o, sizeof o) == -1);
  }

  printf("saved_block: %d checks, %d failed\n", runs, fails);
  return fails ? 1 : 0;
}
