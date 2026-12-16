// Checked records in flash (NVS), with a last-good copy.
//
// ESP-IDF's NVS already checksums each entry and keeps the old value until a new one
// is complete, so a single number (odometer, a setting) can't come back half-written.
// A multi-byte record can still come back complete but wrong: a struct from an older
// layout of the same size, a bit gone bad, a bug that saved half an update. So every
// multi-byte record (trips, PID mask, thermostat samples, reset log) is saved as:
//
//   [0] 'H'  [1] layout version  [2] sequence  [3..4] length (LE)  [5..] data  [last 4] CRC-32 (LE)
//
// in two slots (keyA, keyB). Each save writes the slot that doesn't hold the newest
// good copy, so a save that is cut off leaves the previous copy intact. Load takes the
// newest slot whose CRC, version and length check out, else the other slot, else
// nothing (the caller uses the old 1.0.0 key if no checked record was ever saved,
// or its defaults if one was).
//
// Pure logic over any store with Preferences' getBytesLength/getBytes/putBytes/
// remove/isKey, so tools/test can check it on the Mac.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define SB_MAGIC   0x48            // 'H'
#define SB_HDR     5
#define SB_TAIL    4
#define SB_MAX_DATA 64             // largest record (TripSum is 32 bytes)

inline uint32_t sbCrc32(const uint8_t *d, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
  }
  return ~c;
}

// a is newer than b (sequence numbers wrap at 255)
inline bool sbNewer(uint8_t a, uint8_t b) { return a != b && (uint8_t)(a - b) < 128; }

// Builds a record in out (size >= SB_HDR + len + SB_TAIL); returns its size
inline size_t sbEncode(uint8_t *out, uint8_t ver, uint8_t seq, const void *data, uint16_t len) {
  out[0] = SB_MAGIC; out[1] = ver; out[2] = seq; out[3] = (uint8_t)len; out[4] = (uint8_t)(len >> 8);
  memcpy(out + SB_HDR, data, len);
  uint32_t c = sbCrc32(out, SB_HDR + len);
  for (int i = 0; i < 4; i++) out[SB_HDR + len + i] = (uint8_t)(c >> (8 * i));
  return SB_HDR + len + SB_TAIL;
}

// Checks a record; on success copies its data to out and returns the data length,
// else -1. A record is good only if every byte is accounted for: right magic and
// version, a length that matches the record's size and fits out, and the CRC.
inline int sbDecode(const uint8_t *rec, size_t n, uint8_t ver, void *out, size_t maxLen, uint8_t &seq) {
  if (n < SB_HDR + SB_TAIL || rec[0] != SB_MAGIC || rec[1] != ver) return -1;
  size_t len = rec[3] | (rec[4] << 8);
  if (len > maxLen || n != SB_HDR + len + SB_TAIL) return -1;
  uint32_t c = 0;
  for (int i = 0; i < 4; i++) c |= (uint32_t)rec[SB_HDR + len + i] << (8 * i);
  if (c != sbCrc32(rec, SB_HDR + len)) return -1;
  memcpy(out, rec + SB_HDR, len);
  seq = rec[2];
  return (int)len;
}

struct SavedBlock {
  const char *keyA, *keyB;   // NVS keys (15 characters at most)
  uint8_t ver;               // layout version: a record with another version is ignored
  int8_t  slot;              // slot holding the newest good copy: 0 = A, 1 = B, -1 = none
  uint8_t seq;               // its sequence number
  uint8_t bad;               // slots that held a record that failed its checks (last load)
};
#define SAVED_BLOCK(a, b, v) { a, b, v, -1, 0, 0 }

// Was a checked record ever saved under this block? (If so the old key is out of date.)
template <class P> bool sbExists(P &p, const SavedBlock &b) { return p.isKey(b.keyA) || p.isKey(b.keyB); }

// Loads the newest good copy into out (maxLen bytes at most). Returns its length,
// or -1 if neither slot holds a good record.
template <class P> int sbLoad(P &p, SavedBlock &b, void *out, size_t maxLen) {
  if (maxLen > SB_MAX_DATA) maxLen = SB_MAX_DATA;
  uint8_t rec[SB_HDR + SB_MAX_DATA + SB_TAIL], data[2][SB_MAX_DATA];
  int len[2] = { -1, -1 }; uint8_t seq[2] = { 0, 0 };
  b.bad = 0;
  for (int s = 0; s < 2; s++) {
    const char *k = s ? b.keyB : b.keyA;
    if (!p.isKey(k)) continue;
    size_t n = p.getBytesLength(k);
    if (n > 0 && n <= sizeof rec && p.getBytes(k, rec, n) == n) len[s] = sbDecode(rec, n, b.ver, data[s], maxLen, seq[s]);
    if (len[s] < 0) b.bad++;
  }
  int s = len[0] >= 0 && (len[1] < 0 || !sbNewer(seq[1], seq[0])) ? 0 : len[1] >= 0 ? 1 : -1;
  b.slot = (int8_t)s;
  if (s < 0) return -1;
  b.seq = seq[s];
  memcpy(out, data[s], len[s]);
  return len[s];
}

// Saves data to the slot that doesn't hold the newest good copy. True if the store
// took the whole record.
template <class P> bool sbSave(P &p, SavedBlock &b, const void *data, uint16_t len) {
  if (len > SB_MAX_DATA) return false;
  uint8_t rec[SB_HDR + SB_MAX_DATA + SB_TAIL];
  uint8_t seq = b.slot < 0 ? 0 : (uint8_t)(b.seq + 1);
  int target = b.slot == 0 ? 1 : 0;
  size_t n = sbEncode(rec, b.ver, seq, data, len);
  if (p.putBytes(target ? b.keyB : b.keyA, rec, n) != n) return false;
  b.slot = (int8_t)target; b.seq = seq;
  return true;
}

// Forgets the record (both slots)
template <class P> void sbRemove(P &p, SavedBlock &b) {
  if (p.isKey(b.keyA)) p.remove(b.keyA);
  if (p.isKey(b.keyB)) p.remove(b.keyB);
  b.slot = -1; b.seq = 0;
}
