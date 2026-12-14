// =====================================================================
//  boot_player.h: plays a custom boot video at power-on
// =====================================================================
// The video is rendered on a Mac by tools/bootvideo/render.py, which writes
// boot_video_data.h (one per dash, not shared on GitHub). Each frame holds
// only the strips of the screen that changed, stored as small JPEGs. They are
// decoded by the ESP32's built-in JPEG decoder (in ROM, no library needed) and
// dithered from 24-bit to the screen's 16-bit colour, so gradients stay smooth.
// The Mac preview uses the same dither, so it shows what the screen shows.
//
// RAM while it plays: about 14 KB, freed when it ends. Frames are paced to
// the video's frame rate; if decoding is slower, the video simply runs a
// little longer (no frame is skipped, because each frame builds on the last).
// ---------------------------------------------------------------------
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <rom/tjpgd.h>

namespace bootvid {

typedef void     (*PushFn)(int x, int y, uint16_t *pix, int w, int h);
typedef uint32_t (*MillisFn)();
typedef void     (*IdleFn)();

static const int POOL_BYTES = 4096;     // decoder working memory
static const int MAX_W = 320, MAX_ROWS = 16;
// 4x4 ordered dither; must match BAYER in tools/bootvideo/render.py
static const uint8_t DITHER[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

struct Src {
  const uint8_t *p; uint32_t left;      // JPEG bytes still to read
  int ox, oy, w;                        // where this strip goes on screen, its width
  uint16_t *rows;                       // one row of decoded blocks
  PushFn push;
};

static UINT jpgIn(JDEC *jd, BYTE *buf, UINT n) {
  Src *s = (Src *)jd->device;
  if (n > s->left) n = s->left;
  if (buf) memcpy(buf, s->p, n);
  s->p += n; s->left -= n;
  return n;
}

// Called per 8x8 block, left to right, top to bottom. Blocks are collected
// into one row and sent to the screen when the row is complete.
static UINT jpgOut(JDEC *jd, void *bitmap, JRECT *r) {
  Src *s = (Src *)jd->device;
  int bw = r->right - r->left + 1, bh = r->bottom - r->top + 1;
  if (bh > MAX_ROWS || r->right >= s->w) return 0;
  const uint8_t *c = (const uint8_t *)bitmap;      // RGB888
  for (int y = 0; y < bh; y++) {
    int sy = s->oy + r->top + y;
    uint16_t *dst = s->rows + y * s->w + r->left;
    for (int x = 0; x < bw; x++, c += 3) {
      uint8_t d = DITHER[((sy & 3) << 2) | ((s->ox + r->left + x) & 3)];
      int R = c[0] + (d >> 1), G = c[1] + (d >> 2), B = c[2] + (d >> 1);
      if (R > 255) R = 255;
      if (G > 255) G = 255;
      if (B > 255) B = 255;
      dst[x] = (uint16_t)(((R & 0xF8) << 8) | ((G & 0xFC) << 3) | (B >> 3));
    }
  }
  if (r->right == s->w - 1) s->push(s->ox, s->oy + r->top, s->rows, s->w, bh);
  return 1;
}

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

// Play the video. Returns frames shown, -1 if memory is short or the data is
// not a boot video (then nothing was drawn), -2 if the data is cut short.
inline int play(const uint8_t *v, uint32_t len, PushFn push, MillisFn ms, IdleFn idle) {
  if (len < 12 || memcmp(v, "HKV1", 4) != 0) return -1;
  int fps = rd16(v + 8), frames = rd16(v + 10);
  if (rd16(v + 4) > MAX_W || fps < 1) return -1;
  void *pool = malloc(POOL_BYTES);
  uint16_t *rows = (uint16_t *)malloc(sizeof(uint16_t) * MAX_W * MAX_ROWS);
  if (!pool || !rows) { free(pool); free(rows); return -1; }
  uint32_t pos = 12, start = ms();
  int shown = 0, result = 0;
  for (int f = 0; f < frames && result == 0; f++) {
    uint32_t due = start + (uint32_t)f * 1000u / (uint32_t)fps;
    while ((int32_t)(ms() - due) < 0) idle();
    if (pos + 2 > len) { result = -2; break; }
    int nr = rd16(v + pos); pos += 2;
    for (int i = 0; i < nr; i++) {
      if (pos + 8 > len) { result = -2; break; }
      int x = rd16(v + pos), y = rd16(v + pos + 2);
      uint32_t n = rd32(v + pos + 4);
      pos += 8;
      if (n > len - pos) { result = -2; break; }
      Src s = { v + pos, n, x, y, 0, rows, push };
      JDEC jd;
      if (jd_prepare(&jd, jpgIn, pool, POOL_BYTES, &s) == JDR_OK && x + (int)jd.width <= MAX_W) {
        s.w = jd.width;
        jd_decomp(&jd, jpgOut, 0);
      }
      pos += n;
    }
    shown++;
    idle();
  }
  free(pool); free(rows);
  return result ? result : shown;
}

}  // namespace bootvid
