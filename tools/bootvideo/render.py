#!/usr/bin/env python3
"""Render a Hakari Gauge boot screen as a short film and pack it for the dash.

Each scene is rendered on the Mac at 3x resolution with real blur, bloom and
motion blur, then scaled down to the screen's 320x240. The dash plays the
frames back from flash (JPEG, decoded by the ESP32's built-in decoder) and
dithers them to its 16-bit colour, so gradients stay smooth.

Usage (any Python with numpy, scipy and Pillow):
  render.py SCENE --name NAME [--line1 TEXT] [--line2 TEXT] --out DIR [--install]

  SCENE: skyline | topo | crawler | annoyed | chrome
  --out DIR     writes DIR/preview.mp4 (what the screen shows, smoothly
                enlarged), DIR/poster.png, DIR/sheet.png and DIR/boot_video_data.h
  --install     also copies boot_video_data.h into FourRunnerDash/, so the
                next upload plays it (that file is not shared on GitHub)

Fonts: Montserrat (SIL Open Font License 1.1). Pass --font-dir if yours live
somewhere other than ~/Library/Fonts.
"""
import argparse, io, math, os, shutil, struct, subprocess, sys, tempfile
import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy import ndimage

W, H, SS = 320, 240, 3          # screen size, supersampling
SW, SH = W * SS, H * SS
FPS, DUR = 15, 4.6              # frames per second stored, seconds
HERE = os.path.dirname(os.path.abspath(__file__))
SKETCH = os.path.join(HERE, "..", "..", "FourRunnerDash")

# pixel-centre coordinates in screen px (0..320, 0..240), at supersampled resolution
_yy, _xx = np.mgrid[0:SH, 0:SW].astype(np.float32)
X = (_xx + 0.5) / SS
Y = (_yy + 0.5) / SS
FONTS = {}


# ---------------------------------------------------------------- basics
def rgb(h):
    return np.array([(h >> 16) & 255, (h >> 8) & 255, h & 255], np.float32) / 255.0


def sat(v):
    return np.clip(v, 0.0, 1.0)


def span(t, a, b):
    return float(min(max((t - a) / (b - a), 0.0), 1.0))


def smooth(x):
    x = min(max(x, 0.0), 1.0)
    return x * x * (3 - 2 * x)


def out_expo(x):
    x = min(max(x, 0.0), 1.0)
    return 1.0 if x >= 1 else 1 - 2 ** (-10 * x)


def in_out_cubic(x):
    x = min(max(x, 0.0), 1.0)
    return 4 * x ** 3 if x < 0.5 else 1 - (-2 * x + 2) ** 3 / 2


def out_back(x, s=1.9):
    x = min(max(x, 0.0), 1.0)
    u = x - 1
    return 1 + (s + 1) * u ** 3 + s * u ** 2


def hashf(i):
    return math.modf(math.sin(i * 12.9898 + 78.233) * 43758.5453)[0] % 1.0


def canvas(c=(0, 0, 0)):
    img = np.empty((SH, SW, 3), np.float32)
    img[:] = c
    return img


def vgrad(stops):
    """Vertical gradient from [(y, colour), ...] (y in screen px)."""
    ys = np.array([s[0] for s in stops], np.float32)
    cs = np.array([s[1] for s in stops], np.float32)
    out = np.empty((SH, SW, 3), np.float32)
    col = np.stack([np.interp(Y[:, 0], ys, cs[:, k]) for k in range(3)], -1)
    out[:] = col[:, None, :]
    return out


def over(img, mask, colour, alpha=1.0):
    m = (mask * alpha)[..., None]
    img *= 1 - m
    img += m * colour
    return img


def add(img, mask, colour, k=1.0):
    img += (mask * k)[..., None] * colour
    return img


def blur(a, sigma):
    """Gaussian blur, sigma in screen px; large blurs run at quarter size."""
    s = sigma * SS
    if s < 0.3:
        return a
    if s < 6:
        sig = (s, s, 0) if a.ndim == 3 else (s, s)
        return ndimage.gaussian_filter(a, sig, mode="nearest")
    f = 4
    if a.ndim == 3:
        small = a.reshape(SH // f, f, SW // f, f, a.shape[2]).mean((1, 3))
        small = ndimage.gaussian_filter(small, (s / f, s / f, 0), mode="nearest")
        return ndimage.zoom(small, (f, f, 1), order=1)
    small = a.reshape(SH // f, f, SW // f, f).mean((1, 3))
    small = ndimage.gaussian_filter(small, s / f, mode="nearest")
    return ndimage.zoom(small, f, order=1)


def bloom(img, thr=0.6, layers=((4, 0.6), (14, 0.35))):
    bright = np.clip(img - thr, 0, None)
    out = img.copy()
    for sigma, k in layers:
        out += k * blur(bright, sigma)
    return out


def shift(m, dx, dy):
    """Move a mask by dx, dy screen px (no wrap)."""
    sx, sy = int(round(dx * SS)), int(round(dy * SS))
    out = np.zeros_like(m)
    ys = slice(max(sy, 0), SH + min(sy, 0)); yd = slice(max(-sy, 0), SH + min(-sy, 0))
    xs = slice(max(sx, 0), SW + min(sx, 0)); xd = slice(max(-sx, 0), SW + min(-sx, 0))
    out[ys, xs] = m[yd, xd]
    return out


# ---------------------------------------------------------------- shapes
def _pil_mask():
    return Image.new("L", (SW, SH), 0)


def poly(pts, soft=0.0):
    im = _pil_mask()
    ImageDraw.Draw(im).polygon([(x * SS, y * SS) for x, y in pts], fill=255)
    m = np.asarray(im, np.float32) / 255.0
    return blur(m, soft) if soft else m


def lines(pts, width, soft=0.0, closed=False):
    im = _pil_mask()
    p = [(x * SS, y * SS) for x, y in pts]
    if closed:
        p = p + [p[0]]
    ImageDraw.Draw(im).line(p, fill=255, width=max(1, int(round(width * SS))), joint="curve")
    m = np.asarray(im, np.float32) / 255.0
    return blur(m, soft) if soft else m


def disc(cx, cy, r):
    return sat((r - np.hypot(X - cx, Y - cy)) * SS + 0.5)


def glow(cx, cy, r, power=2.0):
    return sat(1 - np.hypot(X - cx, Y - cy) / r) ** power


def ellipse(cx, cy, rx, ry):
    d = np.hypot((X - cx) / rx, (Y - cy) / ry)
    return sat((1 - d) * min(rx, ry) * SS + 0.5)


def font(name, px):
    key = (name, px)
    if key not in FONTS:
        FONTS[key] = ImageFont.truetype(os.path.join(FONT_DIR, name), int(round(px * SS)))
    return FONTS[key]


def text_width(s, f, track):
    return sum(f.getlength(ch) for ch in s) + track * SS * max(len(s) - 1, 0)


def text_mask(s, face, px, x, y, align="l", track=0.0, shear=0.0, max_w=None):
    """Mask of text with its baseline at y. track = extra px between letters."""
    if not s:
        return np.zeros((SH, SW), np.float32)
    f = font(face, px)
    w = text_width(s, f, track) / SS
    if max_w and w > max_w:            # too long: smaller, so it fits
        px = px * max_w / w
        track = track * max_w / w
        f = font(face, px)
        w = text_width(s, f, track) / SS
    x0 = x if align == "l" else (x - w / 2 if align == "m" else x - w)
    im = _pil_mask()
    d = ImageDraw.Draw(im)
    pen = x0 * SS
    for ch in s:
        d.text((pen, y * SS), ch, font=f, fill=255, anchor="ls")
        pen += f.getlength(ch) + track * SS
    if shear:
        im = im.transform(im.size, Image.AFFINE, (1, shear, -shear * y * SS, 0, 1, 0), Image.BICUBIC)
    return np.asarray(im, np.float32) / 255.0


def reveal_text(img, s, face, px, x, y, colour, p, align="l", track=0.0, max_w=None, rise=4.0):
    """Modern reveal: fades in while rising and coming into focus."""
    if p <= 0 or not s:
        return img
    e = out_expo(p)
    m = text_mask(s, face, px, x, y + (1 - e) * rise, align, track, max_w=max_w)
    if e < 1:
        m = blur(m, (1 - e) * 2.5)
    return over(img, m, colour, min(1.0, p * 1.4))


# ---------------------------------------------------------------- trucks
# Side views facing right. Model units: 100 = bumper to bumper, y up from
# the ground. Original outlines from general proportions.
T3_BODY = [(1.0, 14.5), (0.0, 15.5), (0.0, 21.0), (1.4, 22.0), (1.7, 35.0), (2.5, 41.8), (4.0, 43.9), (6.2, 44.6),
           (54.0, 44.8), (56.6, 44.1), (67.0, 34.9), (69.2, 34.2), (90.0, 32.6), (95.4, 31.6), (97.4, 29.6), (98.0, 24.6),
           (102.0, 24.0), (102.6, 17.6), (100.2, 15.0), (95.0, 15.0),
           (94.2, 15.0), (91.9, 19.5), (87.9, 22.4), (83.0, 23.4), (78.1, 22.4), (74.1, 19.5), (71.8, 15.0),
           (71.0, 16.0), (39.0, 16.0),
           (37.2, 15.0), (34.9, 19.5), (30.9, 22.4), (26.0, 23.4), (21.1, 22.4), (17.1, 19.5), (14.8, 15.0),
           (3.0, 14.5)]
T3_GLASS = [[(44.6, 42.8), (54.4, 42.9), (63.8, 35.6), (44.6, 35.4)],
            [(28.6, 42.8), (42.6, 42.8), (42.6, 35.4), (28.6, 35.4)],
            [(5.0, 42.3), (26.6, 42.8), (26.6, 35.3), (4.3, 35.0)]]
TRUCK3 = dict(body=T3_BODY, glass=T3_GLASS, wr=9.5, rx=26.0, fx=83.0, wy=9.5, head=(97.2, 27.6), tail=(0.9, 29.0))


def to_screen(pose, m, mx, my):
    sx, sy, ang, s = pose
    rx, ry = mx - m["rx"], my - m["wy"]
    c, sn = math.cos(ang), math.sin(ang)
    return sx + s * (rx * c - ry * sn), sy - s * (rx * sn + ry * c)


def truck_masks(m, pose, roll=0.0):
    pts = lambda P: [to_screen(pose, m, x, y) for x, y in P]
    body = poly(pts(m["body"]))
    glass = np.zeros_like(body)
    for g in m["glass"]:
        glass = np.maximum(glass, poly(pts(g)))
    wr = m["wr"] * pose[3]
    wheels = np.zeros_like(body)
    rims = np.zeros_like(body)
    lugs = np.zeros_like(body)
    centres = []
    for wx in (m["rx"], m["fx"]):
        cx, cy = to_screen(pose, m, wx, m["wy"])
        centres.append((cx, cy))
        wheels = np.maximum(wheels, disc(cx, cy, wr))
        rims = np.maximum(rims, disc(cx, cy, wr * 0.58))
        for k in range(6):
            a = roll + k * math.pi / 3
            lugs = np.maximum(lugs, disc(cx + math.cos(a) * wr * 0.36, cy + math.sin(a) * wr * 0.36, wr * 0.09))
    return dict(body=body, glass=glass * body, wheels=wheels, rims=rims, lugs=lugs * rims, centres=centres, wr=wr)


def wheel_y(ground, x, r):
    dx = np.linspace(-r, r, 17)
    return float(np.min(ground(x + dx) - np.sqrt(np.maximum(r * r - dx * dx, 0))))


def pose_on_ground(m, xr, s, ground):
    L, r, ang = (m["fx"] - m["rx"]) * s, m["wr"] * s, 0.0
    yr = wheel_y(ground, xr, r)
    for _ in range(5):
        xf = xr + L * math.cos(ang)
        ang = math.atan2(yr - wheel_y(ground, xf, r), xf - xr)
    return (xr, yr, ang, s)


# ================================================================ scenes
# Each scene: setup(text) once, then frame(t, text) -> float RGB (SH, SW, 3).

# ---------------------------------------------------------------- SKYLINE
class Skyline:
    """A mountain range plasma-cut from black steel; dawn through the cut."""
    CUT = [(28, 172), (44, 150), (52, 155), (67, 131), (77, 143), (87, 136), (98, 151), (107, 145),
           (118, 128), (128, 118), (137, 104), (160, 68), (170, 85), (177, 81), (192, 106), (203, 117),
           (213, 110), (225, 100), (236, 115), (244, 119), (256, 108), (268, 126), (278, 121), (294, 172)]
    T0, T1, TDROP = 0.45, 2.25, 2.35

    def setup(self, tx):
        rng = np.random.default_rng(7)
        n = rng.normal(size=(SH, SW // 16)).astype(np.float32)
        n = ndimage.gaussian_filter(n, (1.2, 2.0))
        n = ndimage.zoom(n, (1, 16), order=1)
        n += 0.35 * ndimage.gaussian_filter(rng.normal(size=(SH, SW)).astype(np.float32), (1.0, 10))
        self.brush = n / n.std()
        pts = self.CUT + [self.CUT[0]]
        seg = [math.dist(pts[i], pts[i + 1]) for i in range(len(pts) - 1)]
        self.cum = np.concatenate([[0], np.cumsum(seg)])
        self.total = self.cum[-1]
        self.pts = np.array(pts, np.float32)
        self.cut = poly(self.CUT)
        # far ridges seen through the window
        xs = np.linspace(0, W, 81)
        self.r1 = poly([(x, 150 + 7 * math.sin(x * 0.05 + 1) + 4 * math.sin(x * 0.13)) for x in xs] + [(W, H), (0, H)], 0.4)
        self.r2 = poly([(x, 161 + 5 * math.sin(x * 0.07 + 3) + 3 * math.sin(x * 0.19 + 1)) for x in xs] + [(W, H), (0, H)], 0.3)

    def at(self, s):
        s = min(max(s, 0), self.total)
        i = int(np.searchsorted(self.cum, s, side="right") - 1)
        i = min(i, len(self.pts) - 2)
        u = (s - self.cum[i]) / max(self.cum[i + 1] - self.cum[i], 1e-3)
        return self.pts[i] + (self.pts[i + 1] - self.pts[i]) * u

    def steel(self, t, dy=0.0):
        b = self.brush if not dy else np.roll(self.brush, int(dy * SS), axis=0)
        base = 0.068 + 0.008 * b
        band = np.exp(-((X * 0.85 + Y * 0.55 - 150) ** 2) / (2 * 60 ** 2))
        spec = band * (0.085 + 0.025 * np.clip(b, -1, 3))
        vign = 1 - 0.35 * sat(np.hypot(X - 160, Y - 110) / 230)
        v = (base + spec) * vign
        return np.stack([v * 0.93, v * 0.97, v * 1.06], -1)

    def sky(self, t):
        rise = out_expo(span(t, self.TDROP, 4.2))
        img = vgrad([(60, rgb(0x0a1030) * (0.7 + 0.3 * rise)), (110, rgb(0x3b2156)), (150, rgb(0xb2475a)), (172, rgb(0xff8a3d))])
        sx, sy = 163, 176 - 20 * rise
        img = add(img, glow(sx, sy, 90, 2.2), rgb(0xff9a55), 0.55 * (0.4 + 0.6 * rise))
        img = add(img, glow(sx, sy, 30, 1.6), rgb(0xffd49a), 0.7)
        img = over(img, disc(sx, sy, 8.5), rgb(0xfff4dc))
        for i in range(3):              # thin lit cloud streaks
            cy = 104 + i * 13
            m = blur(np.exp(-((Y - cy) / 1.1) ** 2) * sat(1 - np.abs(X - (120 + 50 * i + 6 * t)) / (60 + 20 * i)), 1.2)
            img = add(img, m, rgb(0xff9fb0), 0.35 * (0.5 + 0.5 * rise))
        img = over(img, self.r1, rgb(0x5a2e55) * 0.9 + rgb(0xff8a3d) * 0.1 * rise)
        img = over(img, self.r2, rgb(0x2a1530))
        for i in range(18):             # last stars
            stx, sty = 40 + hashf(i * 3 + 1) * 240, 72 + hashf(i * 7 + 2) * 40
            img = add(img, glow(stx, sty, 1.6, 2), np.ones(3, np.float32), (1 - rise) * 0.8)
        return img

    def frame(self, t, tx):
        fade = out_expo(span(t, 0, 0.5))
        img = self.steel(t) * fade
        drop = span(t, self.TDROP, self.TDROP + 0.7)
        if drop > 0:
            win = self.cut
            img = over(img, win, self.sky(t))
            # the cut piece falls away and darkens
            d = (drop ** 2) * 70
            piece = shift(self.cut, 0, d) * self.cut
            pc = self.steel(t, d) * (1 - drop)
            img = over(img, piece, pc, 1 - smooth(drop))
            # plate thickness: dark inner wall along the top edges, warm lit lower edges
            wall = sat(self.cut - shift(self.cut, 0, 2.2)) * self.cut
            img = over(img, wall, rgb(0x050506), 0.9 * drop)
            lip = sat(shift(self.cut, 0, -0.8) - self.cut)
            img = add(img, blur(lip, 0.3), rgb(0xffb070), 0.5 * drop)
        # emissive layer: kerf, head and sparks
        em = Image.new("RGB", (SW, SH))
        dr = ImageDraw.Draw(em)
        head = self.total * in_out_cubic(span(t, self.T0, self.T1))
        cool = 1 - span(t, self.TDROP + 0.1, self.TDROP + 1.0)
        if t > self.T0 and cool > 0:
            n = max(2, int(head / 2))
            for i in range(n):
                s0, s1 = head * i / n, head * (i + 1) / n
                tc = self.T0 + (self.T1 - self.T0) * (s1 / self.total)
                age = max(t - tc, 0)
                e = math.exp(-age * 1.7) * cool
                if age < 0.12:
                    c = (1.0, 0.95, 0.85)
                elif age < 0.5:
                    k = (age - 0.12) / 0.38
                    c = (1.0, 0.95 - 0.45 * k, 0.85 - 0.7 * k)
                else:
                    c = (0.85, 0.22, 0.05)
                p0, p1 = self.at(s0), self.at(s1)
                col = tuple(int(255 * min(1, v * (0.35 + 0.65 * e))) for v in c)
                wpx = max(1, int(SS * (0.7 + 1.2 * e)))
                dr.line([(p0[0] * SS, p0[1] * SS), (p1[0] * SS, p1[1] * SS)], fill=col, width=wpx)
        rng = np.random.default_rng(3)
        for i in range(220):
            ts = self.T0 + (self.T1 - self.T0) * (i + 0.5) / 220
            life = 0.25 + rng.random() * 0.45
            vx, vy = (rng.random() - 0.5) * 170, -40 - rng.random() * 110
            age = t - ts
            if age < 0 or age > life:
                continue
            p = self.at(self.total * in_out_cubic((ts - self.T0) / (self.T1 - self.T0)))
            g = 520
            def pos(a):
                return p[0] + vx * a, p[1] + vy * a + 0.5 * g * a * a
            a0 = max(age - 0.045, 0)
            k = 1 - age / life
            c = (255, int(150 + 100 * k), int(60 + 120 * k * k))
            dr.line([(pos(a0)[0] * SS, pos(a0)[1] * SS), (pos(age)[0] * SS, pos(age)[1] * SS)],
                    fill=tuple(int(v * (0.4 + 0.6 * k)) for v in c), width=max(1, int(SS * 0.7)))
        emf = np.asarray(em, np.float32) / 255.0
        img += emf * 1.4
        if self.T0 < t < self.T1 + 0.05:
            hx, hy = self.at(head)
            img = add(img, glow(hx, hy, 34, 2.4), rgb(0xff8a30), 0.9)
            img = add(img, glow(hx, hy, 6, 1.5), np.ones(3, np.float32), 1.6)
            streak = np.exp(-((Y - hy) / 0.7) ** 2) * sat(1 - np.abs(X - hx) / 60) ** 2   # anamorphic streak
            img = add(img, streak, rgb(0xffc080), 0.8)
        # three amber marker lights (his grille lights)
        for k in range(3):
            t0 = 2.95 + k * 0.14
            on = span(t, t0, t0 + 0.05)
            if t0 < t < t0 + 0.22:
                on *= 0.35 if (int(t * 60) + k) % 3 == 0 else 1.0
            cx, cy = 126 + 34 * k, 38
            pill = sat(1 - (np.hypot(np.maximum(np.abs(X - cx) - 5, 0), Y - cy) - 2.2) * SS * 0.5)
            img = over(img, pill, rgb(0x1a1006) * fade + rgb(0xffb347) * on * 0.9)
            img = add(img, glow(cx, cy, 30, 2.2), rgb(0xff9a1f), 0.55 * on)
            img = add(img, pill * glow(cx - 2, cy - 1, 6, 1), np.ones(3, np.float32), 0.6 * on)
        img = bloom(img, 0.55, ((3, 0.7), (12, 0.45), (30, 0.25)))
        # name and place
        p = span(t, 3.3, 4.0)
        if p > 0:
            m = text_mask(tx.name, "Montserrat-SemiBold.ttf", 22, 160, 214 + (1 - out_expo(p)) * 4, "m", 9, max_w=296)
            m = blur(m, (1 - out_expo(p)) * 2.5) if p < 1 else m
            metal = vgrad([(194, rgb(0xf4f6f8)), (204, rgb(0xb8bec6)), (214, rgb(0x7d848e))])
            img = over(img, shift(m, 0, 1.2), rgb(0x000000), 0.8 * min(1, p * 1.4))
            img = over(img, m, metal, min(1, p * 1.4))
        img = reveal_text(img, tx.line1, "Montserrat-Medium.ttf", 8.5, 160, 232, rgb(0xffb15e), span(t, 3.6, 4.3),
                          "m", 3.0, max_w=290, rise=2)
        return img


# ---------------------------------------------------------------- TOPO
class Topo:
    """Tilted 3D topo map slowly orbiting; contours rise, a route lights up."""
    HILLS = [(0.55, -0.15, 1.0, 0.32), (-0.35, -0.45, 0.65, 0.28), (-0.7, 0.35, 0.5, 0.3), (0.95, 0.65, 0.45, 0.3),
             (0.1, 0.55, 0.38, 0.22), (0.25, 0.15, 0.42, 0.17), (-1.2, -0.9, 0.4, 0.35), (1.3, -0.8, 0.5, 0.3),
             (-0.1, -1.1, 0.55, 0.3), (0.8, -1.3, 0.6, 0.35)]
    ROUTE = [(-1.05, 1.25), (-0.85, 1.0), (-0.62, 0.92), (-0.45, 0.72), (-0.3, 0.62), (-0.1, 0.48), (0.08, 0.38),
             (0.2, 0.22), (0.12, 0.08), (0.3, 0.02), (0.42, -0.04), (0.36, -0.12), (0.52, -0.14)]
    STEP = 0.06
    F, HC, PITCH = 260.0, 1.35, 0.95

    def height(self, u, v):
        h = np.zeros_like(u)
        for cx, cy, a, s in self.HILLS:
            h += a * np.exp(-((u - cx) ** 2 + (v - cy) ** 2) / (2 * s * s))
        return h + 0.03 * np.sin(u * 7 + 1) * np.cos(v * 6) + 0.015 * np.sin((u + v) * 15)

    def cam(self, t):
        k = 1 - (1 - min(1.0, t / 3.2)) ** 3      # orbit eases to a stop, so the hold is cheap to store
        return dict(yaw=-0.42 + 0.34 * k, cx=0.05 - 0.1 * k, cz=-0.05 + 0.25 * k, hc=self.HC - 0.12 * k)

    def ground(self, c):
        """Map coordinates and distance for every pixel."""
        sx = (X - 160) / self.F
        sy = -(Y - 100) / self.F
        cp, sp = math.cos(self.PITCH), math.sin(self.PITCH)
        dy = sy * cp - sp
        dz = sy * sp + cp
        valid = dy < -1e-3
        tt = np.where(valid, -c["hc"] / np.where(valid, dy, -1), 1e3)
        u, v = tt * sx, tt * dz
        cy, sy2 = math.cos(c["yaw"]), math.sin(c["yaw"])
        mu = u * cy - v * sy2 + c["cx"]
        mv = u * sy2 + v * cy + c["cz"]
        return mu, mv, tt, valid

    def project(self, c, mu, mv):
        u, v = mu - c["cx"], mv - c["cz"]
        cy, sy2 = math.cos(c["yaw"]), math.sin(c["yaw"])
        wx = u * cy + v * sy2
        wz = -u * sy2 + v * cy
        wy = -c["hc"]
        cp, sp = math.cos(self.PITCH), math.sin(self.PITCH)
        camy = cp * wy + sp * wz
        camz = -sp * wy + cp * wz
        return 160 + self.F * wx / camz, 100 - self.F * camy / camz

    def setup(self, tx):
        pass

    def frame(self, t, tx):
        c = self.cam(t)
        mu, mv, dist, valid = self.ground(c)
        h = self.height(mu, mv)
        val = h / self.STEP
        gy, gx = np.gradient(val)
        fw = np.abs(gx) + np.abs(gy) + 1e-4                     # change per sub-pixel
        frac = np.abs(val - np.round(val))
        k = np.round(val)
        major = (np.mod(k, 5) == 0)
        width = np.where(major, 1.25, 0.8) * SS * 0.5
        line = sat(1 - (frac / fw - width) / 1.2)
        line *= sat(2.2 - fw * 3.5)                              # fade where lines get too dense
        appear = sat((t - 0.25 - k * 0.06) / 0.35)
        fresh = sat(1 - (t - 0.25 - k * 0.06) / 0.6) * (appear > 0)
        fog = sat((dist - 1.2) / 3.2)
        # base: relief shading and atmospheric fog toward the horizon
        hy, hx = np.gradient(h)
        shade = sat(0.55 - (hx * 0.8 + hy * 0.6) * 160)
        base = (rgb(0x06121a)[None, None] * (0.55 + 0.9 * shade[..., None]))
        hz = rgb(0x0e2733)
        img = base * (1 - fog[..., None]) + hz * fog[..., None]
        elev = sat(h / 1.05)[..., None]
        col = rgb(0x1a8f8a) * (1 - elev) + rgb(0xbff5e1) * elev
        col = col * (1 - (elev > 0.8)) + rgb(0xfff1d6) * (elev > 0.8)
        lw = line * appear * (1 - fog * 0.85) * valid * np.where(major, 1.0, 0.55)
        img += (lw[..., None] * col) * 0.95 + (lw * fresh)[..., None] * rgb(0xbffcff) * 0.8
        # sky above the horizon
        sky = vgrad([(0, rgb(0x02060a)), (40, rgb(0x0b1d27))])
        img = np.where(valid[..., None], img, sky)
        img *= out_expo(span(t, 0, 0.6))
        # route with light pulses, then the waypoint beacon
        rp = [self.project(c, u, v) for u, v in self.ROUTE]
        dense = []
        for i in range(len(rp) - 1):
            for j in range(8):
                a = j / 8
                dense.append((rp[i][0] + (rp[i + 1][0] - rp[i][0]) * a, rp[i][1] + (rp[i + 1][1] - rp[i][1]) * a))
        dense.append(rp[-1])
        prog = in_out_cubic(span(t, 1.0, 2.4))
        n = max(2, int(len(dense) * prog))
        if prog > 0:
            path = dense[:n]
            img = add(img, lines(path, 1.1), rgb(0xff7a1a), 1.0)
            img = add(img, lines(path, 3.5, soft=1.5), rgb(0xff6a10), 0.35)
            hx, hy = path[-1]
            if t < 2.5:
                img = add(img, glow(hx, hy, 14, 2), rgb(0xffb070), 1.2)
            for q in range(3):           # pulses running along the finished route
                ph = (t * 0.55 + q / 3) % 1.0
                if t > 2.4:
                    i = int(ph * (len(dense) - 1))
                    img = add(img, glow(dense[i][0], dense[i][1], 6, 2), rgb(0xffd2a0), 0.8 * span(t, 2.4, 2.8))
        wx, wy = rp[-1]
        b = span(t, 2.35, 2.75)
        if b > 0:
            beam = sat(1 - np.abs(X - wx) / 1.2) * sat((wy - Y) / 70) ** 0.3 * sat(1 - (wy - Y) / 70) * (Y < wy)
            img = add(img, blur(beam, 0.6), rgb(0xffa060), 0.9 * b)
            for q in range(2):
                pr = ((t - 2.35) * 0.8 + q * 0.5) % 1.0
                ring = [self.project(c, self.ROUTE[-1][0] + math.cos(a) * 0.06 * (1 + 3 * pr),
                                     self.ROUTE[-1][1] + math.sin(a) * 0.06 * (1 + 3 * pr)) for a in np.linspace(0, 6.283, 40)]
                img = add(img, lines(ring, 0.9, closed=True), rgb(0xff8a3a), b * (1 - pr))
            img = add(img, glow(wx, wy, 18, 2), rgb(0xff8a3a), 0.9 * b)
            img = over(img, disc(wx, wy, 2.4), rgb(0xfff2e0), b)
        img = bloom(img, 0.5, ((2.5, 0.6), (10, 0.35)))
        # legibility band, HUD and type
        band = sat((Y - 168) / 50) ** 1.5 * out_expo(span(t, 2.4, 3.0))
        img *= (1 - 0.8 * band)[..., None]
        hud = span(t, 2.5, 3.0)
        if hud > 0:
            ca = c["yaw"]                # compass tick turns with the map
            cx0, cy0 = 20, 22
            img = add(img, sat(1 - np.abs(np.hypot(X - cx0, Y - cy0) - 9) * SS * 0.6), rgb(0x7fbfc0), 0.5 * hud)
            tip = (cx0 + math.sin(-ca) * 9, cy0 - math.cos(-ca) * 9)
            img = over(img, disc(*tip, 1.8), rgb(0xff8a3a), hud)
            img = over(img, text_mask("N", "Montserrat-SemiBold.ttf", 7, cx0, cy0 + 2.6, "m"), rgb(0xd8efe8), hud)
            s = tx.line2
            settle = span(t, 2.6, 3.4)
            shown = "".join(ch if (not ch.isdigit() or hashf(i * 31 + 7) < settle) else str(int(hashf(i * 17 + int(t * 30)) * 10))
                            for i, ch in enumerate(s))
            img = over(img, text_mask(shown, "Montserrat-Medium.ttf", 7, 308, 25, "r", 1.6, max_w=200), rgb(0x9fd4d0), hud)
        lw2 = out_expo(span(t, 2.8, 3.4)) * 26
        if lw2 > 0:
            img = over(img, sat(1 - np.abs(Y - 194) * SS * 0.5) * (X > 18) * (X < 18 + lw2), rgb(0xff7a1a))
        img = reveal_text(img, tx.name, "Montserrat-SemiBold.ttf", 22, 17, 218, rgb(0xf3f6f4), span(t, 2.9, 3.6),
                          track=7, max_w=284)
        img = reveal_text(img, tx.line1, "Montserrat-Medium.ttf", 8.5, 18, 233, rgb(0x8fd0c4), span(t, 3.2, 3.9),
                          track=2.8, max_w=284, rise=2)
        return img


# ---------------------------------------------------------------- CRAWLER
class Crawler:
    """Sunset over layered ridges; a lifted 3rd gen crawls up a rock ledge."""
    S = 1.22

    def ground(self, x):
        x = np.asarray(x, np.float32)
        g = 206 - 23 * np.clip((x - 108) / 22, 0, 1) ** 2 * (3 - 2 * np.clip((x - 108) / 22, 0, 1))
        return g + 1.3 * np.sin(x * 0.19) * np.sin(x * 0.047 + 1)

    def ridge(self, i, x):
        a = [(118, 9, 0.016, 1.0, 5, 0.041), (134, 10, 0.021, 2.4, 5, 0.057),
             (150, 9, 0.026, 4.0, 4, 0.072), (166, 8, 0.031, 0.7, 4, 0.09)][i]
        return a[0] + a[1] * np.sin(x * a[2] + a[3]) + a[4] * np.sin(x * a[5] + 0.5 * i)

    def setup(self, tx):
        rng = np.random.default_rng(11)
        n = ndimage.gaussian_filter(rng.normal(size=(SH, SW)).astype(np.float32), 2.0)
        self.grain = n / n.std()

    def xr(self, t):
        return -125 + 290 * smooth(span(t, 0.15, 3.05))

    def frame(self, t, tx):
        pan = 6 * in_out_cubic(t / DUR)
        img = vgrad([(0, rgb(0x050a1a)), (70, rgb(0x1d1a3d)), (112, rgb(0x6a3550)), (148, rgb(0xf08a48)), (160, rgb(0xffb070))])
        sx, sy = 252 - pan * 0.2, 136
        img = add(img, glow(sx, sy, 160, 2.5), rgb(0xff8a50), 0.45)
        img = add(img, glow(sx, sy, 26, 1.4), rgb(0xffd9a0), 0.9)
        img = over(img, disc(sx, sy, 11), rgb(0xfff2d8))
        ang = np.arctan2(Y - sy, X - sx)               # soft god rays
        rays = (0.5 + 0.5 * np.sin(ang * 23 + 1.3) * np.sin(ang * 7 - t * 0.2)) * glow(sx, sy, 210, 1.2)
        img = add(img, rays * (Y < 160), rgb(0xffb47a), 0.12)
        cols = [(0x8a5a78, 0.55), (0x5a3a62, 0.4), (0x33264a, 0.25), (0x1a1428, 0.1)]
        for i in range(4):
            xs = np.linspace(-10, W + 10, 120)
            par = pan * (0.3 + 0.35 * i)
            yv = self.ridge(i, xs + par)
            m = poly(list(zip(xs, yv)) + [(W + 10, H), (-10, H)], 0.3)
            ry = self.ridge(i, X + par)
            haze = sat((Y - ry) / 26)[..., None]
            lit = rgb(cols[i][0]) * (1 - cols[i][1]) + rgb(0xf3894a) * cols[i][1]
            col = lit * (1 - haze) + rgb(cols[i][0]) * haze
            img = over(img, m, col)
            fogy = self.ridge(i, X + par) + 10                    # drifting fog at each ridge foot
            fogm = np.exp(-((Y - fogy) / 5.5) ** 2) * (0.6 + 0.4 * np.sin(X * 0.03 + t * 0.6 + i))
            img = add(img, fogm, rgb(0xffb68a), 0.10 * (1 - i * 0.2))
        # rock ledge with a warm rim along the top
        xs = np.linspace(-4, W + 4, 160)
        gpts = list(zip(xs, self.ground(xs)))
        gm = poly(gpts + [(W + 4, H), (-4, H)])
        rock = (0.028 + 0.010 * self.grain + 0.012 * np.sin(Y * 1.1 + np.sin(X * 0.08) * 3))[..., None] * np.array([1.0, 0.85, 0.95], np.float32)
        img = over(img, gm, rock)
        rim = sat(gm - shift(gm, -0.6, 1.4))
        img = add(img, blur(rim, 0.4), rgb(0xff9a5a), 0.7)
        # truck
        xr = self.xr(t)
        pose = pose_on_ground(TRUCK3, xr, self.S, self.ground)
        pose = (pose[0], pose[1] + 1.5, pose[2], pose[3])        # tyres settle into the ledge edge
        tm = truck_masks(TRUCK3, pose, roll=xr / (TRUCK3["wr"] * self.S))
        for cx, cy in tm["centres"]:                              # contact shadow kills the edge glow
            img = over(img, blur(ellipse(cx, cy + tm["wr"] - 0.5, tm["wr"] * 1.3, 2.2), 1.2), rgb(0x050407), 0.85)
        sil = np.maximum(tm["body"], tm["wheels"])
        img = over(img, sil, rgb(0x07070c))
        img = over(img, tm["glass"], vgrad([(120, rgb(0x3a2440)), (170, rgb(0x1a1222))]), 0.95)
        img = over(img, tm["rims"], rgb(0x15151b))
        img = over(img, tm["lugs"], rgb(0x07070c))
        rim = sat(sil - shift(sil, -1.0, 0.9))                    # rim light from the sun (upper right)
        img = add(img, blur(rim, 0.35), rgb(0xffb070), 1.1)
        # backlit dust as each tyre climbs
        dust = np.zeros((SH, SW), np.float32)
        for i in range(34):
            ts = 0.75 + i * 0.05
            age = t - ts
            if age < 0 or age > 1.1:
                continue
            p0 = pose_on_ground(TRUCK3, self.xr(ts), self.S, self.ground)
            w = 0 if i % 2 else 1
            cx, cy = to_screen(p0, TRUCK3, (TRUCK3["rx"], TRUCK3["fx"])[w], TRUCK3["wy"])
            if not 96 < cx < 140:
                continue
            k = age / 1.1
            dust += glow(cx - 8 - age * 22 + (hashf(i) - 0.5) * 12, cy + 6 - age * 16, 6 + 16 * k, 1.5) * (1 - k)
        img = add(img, blur(dust, 1.0), rgb(0xffa36a), 0.45)
        # headlights come on: beam, flare, anamorphic streak
        on = span(t, 3.15, 3.35)
        if t < 3.35:
            on *= 1.0 if (int(t * 40) % 4) else 0.3
        hx, hy = to_screen(pose, TRUCK3, *TRUCK3["head"])
        tlx, tly = to_screen(pose, TRUCK3, *TRUCK3["tail"])
        if on > 0:
            ax, ay = to_screen(pose, TRUCK3, 230, 38)
            bx, by = to_screen(pose, TRUCK3, 230, -12)
            beam = poly([(hx, hy - 1.5), (ax, ay), (bx, by), (hx, hy + 1.5)])
            beam *= sat(1 - (X - hx) / 150)
            img = add(img, blur(beam, 3), rgb(0xfff0d0), 0.22 * on)
            img = add(img, glow(hx, hy, 22, 2), rgb(0xfff4dc), 0.9 * on)
            streak = np.exp(-((Y - hy) / 0.6) ** 2) * sat(1 - np.abs(X - hx) / 90) ** 1.5
            img = add(img, streak, rgb(0xbfd6ff), 0.9 * on)
            img = over(img, disc(hx, hy, 1.8), np.ones(3, np.float32), on)
        img = add(img, glow(tlx, tly, 9, 2), rgb(0xff2a2a), 0.4 + 0.5 * on)
        img *= out_expo(span(t, 0, 0.6))
        img = bloom(img, 0.6, ((3, 0.5), (14, 0.35)))
        img = reveal_text(img, tx.name, "Montserrat-SemiBold.ttf", 22, 17, 46, rgb(0xfff3e6), span(t, 3.3, 4.0),
                          track=8, max_w=286)
        img = reveal_text(img, tx.line1, "Montserrat-Medium.ttf", 8.5, 18, 62, rgb(0xffb27a), span(t, 3.55, 4.25),
                          track=2.6, max_w=286, rise=2)
        return img


# ---------------------------------------------------------------- ANNOYED
class Annoyed:
    """Cel-shaded anime: impact frame, kinetic captions, a very slow truck."""
    S, GROUND = 1.3, 186
    INK = rgb(0x0b0614)

    def setup(self, tx):
        # screentone dots, larger toward the corners
        r = sat((np.hypot(X - 160, Y - 120) - 120) / 90)
        gx, gy = (X % 4.0) - 2, (Y % 4.0) - 2
        self.tone = sat((r * 1.7 - np.hypot(gx, gy)) * SS * 0.6)

    def xr(self, t):
        return -62 + 150 * span(t, 0.9, 4.2)

    def banner(self, img, s, y, t0, t, from_left, fill, ink):
        p = span(t, t0, t0 + 0.35)
        if p <= 0 or not s:
            return img
        e = out_back(p, 1.4)
        f = font("Montserrat-SemiBold.ttf", 10)
        w = min(text_width(s, f, 0.8) / SS, 280)
        off = (1 - e) * (-340 if from_left else 340)
        cx = 160 + off
        x0, x1, y0, y1, sk = cx - w / 2 - 12, cx + w / 2 + 12, y - 12, y + 6, 5
        shadow = poly([(x0 + sk + 3, y0 + 3), (x1 + sk + 3, y0 + 3), (x1 + 3, y1 + 3), (x0 + 3, y1 + 3)])
        img = over(img, shadow, rgb(0xff3d7f))
        box = poly([(x0 + sk, y0), (x1 + sk, y0), (x1, y1), (x0, y1)])
        img = over(img, np.maximum(box, 0), ink)
        inner = poly([(x0 + sk + 1.4, y0 + 1.4), (x1 + sk - 1.4, y0 + 1.4), (x1 - 1.4, y1 - 1.4), (x0 + 1.4, y1 - 1.4)])
        img = over(img, inner, fill)
        m = text_mask(s, "Montserrat-SemiBold.ttf", 10, cx + 2, y + 1.5, "m", 0.8, shear=-0.18, max_w=280)
        return over(img, m, ink)

    def frame(self, t, tx):
        shake = 0.0
        if 0.1 < t < 0.45:
            shake = math.sin(t * 90) * 3 * (1 - span(t, 0.1, 0.45))
        img = canvas(rgb(0x1e1240))
        img = over(img, self.tone, rgb(0x2c1a5c))
        img = over(img, disc(236 + shake, 70, 46), rgb(0x2a1856))      # flat moon disc, cel style
        # focus lines: loud, then they lose interest
        loud = 1 - span(t, 1.2, 2.2) * 0.85
        im = Image.new("L", (SW, SH))
        d = ImageDraw.Draw(im)
        fr = int(t * 12)
        for i in range(90):
            a = i * 2 * math.pi / 90 + (hashf(i) - 0.5) * 0.05
            rin = 88 + hashf(i * 7 + fr * 13) * 40
            wd = 0.004 + hashf(i * 3) * 0.014
            cx, cy = 160 + shake, 116
            pts = [(cx + math.cos(a) * rin, cy + math.sin(a) * rin),
                   (cx + math.cos(a - wd) * 300, cy + math.sin(a - wd) * 300),
                   (cx + math.cos(a + wd) * 300, cy + math.sin(a + wd) * 300)]
            d.polygon([(x * SS, y * SS) for x, y in pts], fill=255)
        lm = np.asarray(im, np.float32) / 255.0
        img = over(img, lm, rgb(0xf4eeff), 0.85 * loud * span(t, 0.08, 0.2))
        # ground and lazy dust clouds
        img = over(img, sat(Y - self.GROUND) * 1.0, rgb(0x140b2c))
        img = over(img, sat(1 - np.abs(Y - self.GROUND) * SS * 0.45), self.INK)
        xr = self.xr(t)
        bob = 0.6 * math.sin(t * 19)
        pose = (xr, self.GROUND - TRUCK3["wr"] * self.S + bob, 0.0, self.S)
        for i in range(9):
            ts = 1.1 + i * 0.36
            age = t - ts
            if age < 0 or age > 1.2:
                continue
            p0 = (self.xr(ts), self.GROUND - TRUCK3["wr"] * self.S, 0.0, self.S)
            ex, ey = to_screen(p0, TRUCK3, -1, 15)
            k = age / 1.2
            cx, cy, r = ex - 5 - age * 16, ey - age * 9, 3 + 5 * k
            puff = np.maximum.reduce([disc(cx, cy, r), disc(cx - r * 0.8, cy + r * 0.3, r * 0.7), disc(cx + r * 0.7, cy + r * 0.35, r * 0.65)])
            outline = sat(ndimage.maximum_filter(puff, size=int(SS * 1.6) * 2 + 1) - puff)
            img = over(img, outline, self.INK, 1 - k)
            img = over(img, puff, rgb(0xe9e2ff), 1 - k)
        # the truck, cel-shaded with an ink outline
        tm = truck_masks(TRUCK3, pose, roll=xr / (TRUCK3["wr"] * self.S))
        sil = np.maximum(tm["body"], tm["wheels"])
        ink = ndimage.maximum_filter(sil, size=int(SS * 1.8) * 2 + 1)
        img = over(img, ink, self.INK)
        img = over(img, tm["wheels"], rgb(0x1a1230))
        img = over(img, tm["rims"], rgb(0xb9aee0))
        img = over(img, tm["lugs"], rgb(0x1a1230))
        _, belt = to_screen(pose, TRUCK3, 50, 25.5)
        body = np.where((Y > belt)[..., None], rgb(0xb6aadc), rgb(0xf6f3ff))
        img = over(img, tm["body"], body)
        _, sl = to_screen(pose, TRUCK3, 50, 34.0)
        img = over(img, tm["body"] * sat(1 - np.abs(Y - sl) * SS * 0.5), rgb(0x8d82b8))
        g = tm["glass"]
        stripes = ((X - Y * 0.9) % 30.0)
        gl = np.where(((stripes > 4) & (stripes < 8)) | ((stripes > 10) & (stripes < 11.5)), 1.0, 0.0)
        img = over(img, g, rgb(0x2a1f55))
        img = over(img, g * gl, rgb(0x8f84d6))
        # the eye: half shut
        ex, ey = to_screen(pose, TRUCK3, 92.0, 28.3)
        er = 3.3 * self.S
        img = over(img, ellipse(ex, ey, er + 1.2, er * 0.85 + 1.2), self.INK)
        img = over(img, ellipse(ex, ey, er, er * 0.85), np.ones(3, np.float32))
        img = over(img, disc(ex + er * 0.3, ey + er * 0.3, er * 0.45), self.INK)
        img = over(img, disc(ex + er * 0.12, ey + er * 0.12, er * 0.15), np.ones(3, np.float32))
        lid = poly([(ex - er - 2, ey - er - 3), (ex + er + 2, ey - er - 3), (ex + er + 2, ey + er * 0.1), (ex - er - 2, ey - er * 0.25)])
        img = over(img, lid * ellipse(ex, ey, er + 1.2, er * 0.85 + 1.2), rgb(0xf6f3ff))
        img = over(img, lines([(ex - er - 0.5, ey - er * 0.25), (ex + er + 0.8, ey + er * 0.08)], 1.4), self.INK)
        # name on the door
        nx, ny = to_screen(pose, TRUCK3, 50, 27.5)
        img = over(img, text_mask(tx.name, "Montserrat-SemiBold.ttf", 8, nx, ny + 4, "m", 2.2, max_w=48), rgb(0x3b2f7a),
                   span(t, 1.3, 1.8))
        # anger mark and sweat drop
        k = out_back(span(t, 3.15, 3.4))
        if k > 0:
            ax, ay = to_screen(pose, TRUCK3, 66, 56)
            for q in range(4):
                sx, sy = (1 if q & 1 else -1), (1 if q & 2 else -1)
                pts = []
                for i in range(9):
                    u = i / 8
                    a = 1 - u
                    bx = a * a * 2.0 + 2 * a * u * 1.8 + u * u * 7.0
                    by = a * a * 7.0 + 2 * a * u * 1.8 + u * u * 2.0
                    pts.append((ax + sx * bx * k * 1.15, ay + sy * by * k * 1.15))
                img = over(img, lines(pts, 3.6 * k), self.INK)
                img = over(img, lines(pts, 2.2 * k), rgb(0xff3d7f))
        dp = span(t, 3.45, 3.7)
        if dp > 0:
            dx, dy = to_screen(pose, TRUCK3, 78, 48)
            dy += out_expo(span(t, 3.45, 4.4)) * 4
            drop = np.maximum(disc(dx, dy, 3.6), poly([(dx, dy - 8.5), (dx + 3.3, dy - 1), (dx - 3.3, dy - 1)]))
            ol = sat(ndimage.maximum_filter(drop, size=int(SS * 1.2) * 2 + 1) - drop)
            img = over(img, ol, self.INK, dp)
            img = over(img, drop, rgb(0x7fdcff), dp)
            img = over(img, disc(dx - 1.2, dy - 0.6, 1.0), np.ones(3, np.float32), dp)
        # impact flash at the start
        fl = 1 - span(t, 0.0, 0.22)
        img = img * (1 - fl) + fl
        img = self.banner(img, tx.line1, 28, 0.55, t, True, rgb(0xfdfbff), self.INK)
        img = self.banner(img, tx.line2, 220, 2.55, t, False, rgb(0xfdfbff), self.INK)
        return img


# ---------------------------------------------------------------- CHROME
class Chrome:
    """Modern ring gauge sweeps, collapses into a light line that opens on the name."""
    CX, CY, R = 160, 112, 66
    A0, A1 = math.radians(225), math.radians(-45)

    def setup(self, tx):
        self.ang = np.arctan2(-(Y - self.CY), X - self.CX)            # maths angle, y up
        self.rad = np.hypot(X - self.CX, Y - self.CY)
        # fraction along the dial (0 at 225 deg, clockwise to -45 deg)
        a = (self.A0 - self.ang) % (2 * math.pi)
        self.frac = a / (self.A0 - self.A1)
        rng = np.random.default_rng(5)
        n = ndimage.gaussian_filter(rng.normal(size=(SH, SW)).astype(np.float32), (0.5, 14))
        self.brush = n / n.std()

    def rpm(self, t):
        if t < 0.55:
            return 0.0
        if t < 1.25:
            return 8 * in_out_cubic(span(t, 0.55, 1.25))
        return 8 + (0.75 - 8) * out_expo(span(t, 1.25, 1.95))

    def frame(self, t, tx):
        img = canvas(rgb(0x060608))
        img = add(img, glow(160, 118, 230, 1.6), rgb(0x2a2c33), 0.9)
        img *= out_expo(span(t, 0, 0.5))
        ga = 1 - span(t, 2.0, 2.35)
        zoom = 1 - 0.08 * span(t, 2.0, 2.35)
        if ga > 0:
            r = self.R * zoom
            band = sat(1 - np.abs(self.rad - r) * SS * 0.45 / 1.4)
            arc = band * (self.frac <= 1)
            img = add(img, arc, rgb(0x2a2d35), 1.6 * ga * span(t, 0.1, 0.5))
            v = self.rpm(t) / 8
            fill = sat(1 - np.abs(self.rad - r) * SS * 0.45 / 2.0) * (self.frac <= v) * (self.frac <= 1)
            hue = sat((self.frac - 0.6) / 0.25)[..., None]
            col = rgb(0xe8eef6) * (1 - hue) + rgb(0xff3b30) * hue
            img = img + fill[..., None] * col * 1.1 * ga
            if v > 0.01:
                a = self.A0 - v * (self.A0 - self.A1)
                hx, hy = self.CX + math.cos(a) * r, self.CY - math.sin(a) * r
                img = add(img, glow(hx, hy, 16, 2), rgb(0xffffff) if v < 0.75 else rgb(0xff5a45), 1.2 * ga)
            for k in range(9):            # minute dots at every 1000 rpm
                a = self.A0 - k / 8 * (self.A0 - self.A1)
                img = add(img, disc(self.CX + math.cos(a) * (r - 9), self.CY - math.sin(a) * (r - 9), 0.9),
                          rgb(0x8b9099) if k < 7 else rgb(0xff4a4a), ga * span(t, 0.2 + k * 0.04, 0.4 + k * 0.04))
            num = str(int(round(self.rpm(t) * 1000 / 50) * 50))
            img = over(img, text_mask(num, "Montserrat-Medium.ttf", 20 * zoom, 160, self.CY + 7, "m", 1.0),
                       rgb(0xf2f4f8), ga * span(t, 0.3, 0.6))
            img = over(img, text_mask("RPM", "Montserrat-Medium.ttf", 6, 160, self.CY + 19, "m", 3.0),
                       rgb(0x80868f), ga * span(t, 0.3, 0.6))
        # light line opens on the name
        ll = out_expo(span(t, 2.05, 2.5))
        open_ = in_out_cubic(span(t, 2.45, 3.0))
        if ll > 0:
            half = 130 * ll
            gap = 17 * open_
            for yy in (122 - gap, 122 + gap):
                l = sat(1 - np.abs(Y - yy) * SS * 0.5) * sat((half - np.abs(X - 160)) / 30)
                img = add(img, l, rgb(0xffffff), 1.3 * (1 - 0.75 * open_))
            img = add(img, glow(160, 122, 120, 3) * sat(1 - np.abs(Y - 122) / 18), rgb(0xd0dcff), 0.25 * ll * (1 - open_))
        if open_ > 0:
            win = sat((17 * open_ - np.abs(Y - 122)) * SS * 0.5)
            m = text_mask(tx.name, "Montserrat-SemiBold.ttf", 34, 160, 134, "m", 7, max_w=296) * win
            v = sat((Y - 106) / 28)
            metal = (rgb(0xf7f9fc) * (1 - sat(v / 0.48))[..., None] + rgb(0x9aa3b0) * sat(v / 0.48)[..., None])
            dark = sat((v - 0.48) / 0.1)[..., None]
            metal = metal * (1 - dark) + (rgb(0x3a404b) * (1 - sat((v - 0.58) / 0.42)) [..., None] + rgb(0xc9d0da) * sat((v - 0.58) / 0.42)[..., None]) * dark
            metal = metal + (0.035 * self.brush)[..., None]
            pos = -80 + 480 * in_out_cubic(span(t, 3.2, 4.0))
            d = X + 0.5 * (Y - 120) - pos
            metal = metal + (np.exp(-(d / 14) ** 2) * 0.8)[..., None]
            img = over(img, shift(m, 0, 1.5), rgb(0x000000), 0.85)
            img = over(img, m, metal)
        img = bloom(img, 0.7, ((3, 0.5), (12, 0.3)))
        lw = out_expo(span(t, 3.0, 3.6))
        if lw > 0:
            for side in (-1, 1):
                x0 = 160 + side * 34
                l = sat(1 - np.abs(Y - 158.5) * SS * 0.6) * (side * (X - x0) > 0) * (side * (X - x0) < 46 * lw)
                img = add(img, l, rgb(0x6c727c), 1)
        img = reveal_text(img, tx.line1, "Montserrat-Medium.ttf", 7.5, 160, 161, rgb(0xc9ced6), span(t, 3.05, 3.7),
                          "m", 4.5, max_w=60, rise=2)
        img = reveal_text(img, tx.line2, "Montserrat-Medium.ttf", 7, 160, 185, rgb(0x80868f), span(t, 3.3, 4.0),
                          "m", 3, max_w=280, rise=2)
        return img


SCENES = {"skyline": Skyline, "topo": Topo, "crawler": Crawler, "annoyed": Annoyed, "chrome": Chrome}


# ================================================================ output
BAYER = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], np.int32)


def to_rgb565_dithered(rgb8, ox=0, oy=0):
    """What the dash shows: same ordered dither as the player in boot_player.h."""
    h, w = rgb8.shape[:2]
    d = np.tile(BAYER, (h // 4 + 2, w // 4 + 2))[oy % 4: oy % 4 + h, ox % 4: ox % 4 + w]
    r = np.minimum(255, rgb8[..., 0].astype(np.int32) + (d >> 1)) >> 3
    g = np.minimum(255, rgb8[..., 1].astype(np.int32) + (d >> 2)) >> 2
    b = np.minimum(255, rgb8[..., 2].astype(np.int32) + (d >> 1)) >> 3
    out = np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1)
    return out.astype(np.uint8)


def finish(img):
    """Soft highlight roll-off, then 3x3 supersample down to the screen."""
    img = np.where(img > 0.8, 0.8 + 0.2 * (1 - np.exp(-(img - 0.8) * 5)), img)
    img = img.reshape(H, SS, W, SS, 3).mean((1, 3))
    return (np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8)


def jpeg(arr, q):
    buf = io.BytesIO()
    Image.fromarray(arr).save(buf, "JPEG", quality=q, subsampling=0, optimize=True)
    return buf.getvalue()


def pack(frames, q=88, tile=16, thr=6, mean_thr=0.8):
    """Each frame stores only the strips that changed, as small JPEGs.
    Blob: 'HKV1', u16 w, u16 h, u16 fps, u16 frames; per frame u16 rects;
    per rect u16 x, u16 y, u32 bytes, JPEG data. Little-endian."""
    recon = np.zeros((H, W, 3), np.int16)   # what the screen shows (decoded JPEGs)
    sent = np.zeros((H, W, 3), np.int16)    # source pixels of what was last sent
    out = bytearray(b"HKV1" + struct.pack("<HHHH", W, H, FPS, len(frames)))
    shown = []
    for f in frames:
        # A tile is resent if any pixel is far off (edges, motion) or if the whole
        # tile has drifted a little (slow fades on dark gradients would otherwise
        # step in visible 16 px blocks). Compared with the source of what was last
        # sent, not the decoded screen, so JPEG noise never counts as change.
        d = np.abs(f.astype(np.int16) - sent).astype(np.float32)
        dt = d.reshape(H // tile, tile, W // tile, tile, 3)
        tiles = (dt.max((1, 3, 4)) > thr) | (dt.mean((1, 3, 4)) > mean_thr)
        rects = []
        for ty in range(H // tile):
            tx_ = 0
            while tx_ < W // tile:
                if tiles[ty, tx_]:
                    s = tx_
                    while tx_ < W // tile and tiles[ty, tx_]:
                        tx_ += 1
                    rects.append([s * tile, ty * tile, (tx_ - s) * tile, tile])
                else:
                    tx_ += 1
        merged = []                       # stack strips with the same columns
        for r in rects:
            for m in merged:
                if m[0] == r[0] and m[2] == r[2] and m[1] + m[3] == r[1]:
                    m[3] += r[3]
                    break
            else:
                merged.append(r)
        out += struct.pack("<H", len(merged))
        for x, y, w, h in merged:
            data = jpeg(f[y:y + h, x:x + w], q)
            out += struct.pack("<HHI", x, y, len(data)) + data
            dec = np.asarray(Image.open(io.BytesIO(data)).convert("RGB"), np.int16)
            recon[y:y + h, x:x + w] = dec
            sent[y:y + h, x:x + w] = f[y:y + h, x:x + w]
        shown.append(recon.astype(np.uint8).copy())
    return bytes(out), shown


def write_header(blob, path, scene, tx):
    lines_ = ["// Generated by tools/bootvideo/render.py - do not edit, not shared on GitHub.",
              f"// Scene: {scene}. {len(blob)} bytes.",
              "#pragma once",
              "#include <stdint.h>",
              f"#define BOOT_VIDEO_BYTES {len(blob)}",
              "static const uint8_t BOOT_VIDEO[] = {"]
    for i in range(0, len(blob), 32):
        lines_.append("  " + ",".join(str(b) for b in blob[i:i + 32]) + ",")
    lines_.append("};")
    with open(path, "w") as fh:
        fh.write("\n".join(lines_) + "\n")


class Txt:
    def __init__(self, name, line1, line2):
        self.name, self.line1, self.line2 = name.upper(), line1.upper(), line2.upper()


def main():
    global FONT_DIR
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("scene", choices=SCENES)
    ap.add_argument("--name", default="")
    ap.add_argument("--line1", default="")
    ap.add_argument("--line2", default="")
    ap.add_argument("--out", required=True)
    ap.add_argument("--install", action="store_true")
    ap.add_argument("--quality", type=int, default=88)
    ap.add_argument("--font-dir", default=os.path.expanduser("~/Library/Fonts"))
    a = ap.parse_args()
    FONT_DIR = a.font_dir
    tx = Txt(a.name, a.line1, a.line2)
    scene = SCENES[a.scene]()
    scene.setup(tx)
    n = int(round(DUR * FPS))
    frames = []
    for i in range(n):
        t = i / FPS
        frames.append(finish(scene.frame(t, tx)))
        print(f"\r{a.scene}: frame {i + 1}/{n}", end="", flush=True)
    print()
    blob, shown = pack(frames, a.quality)
    os.makedirs(a.out, exist_ok=True)
    hdr = os.path.join(a.out, "boot_video_data.h")
    write_header(blob, hdr, a.scene, tx)
    screen = [to_rgb565_dithered(f) for f in shown]
    Image.fromarray(screen[-1]).resize((W * 3, H * 3), Image.LANCZOS).save(os.path.join(a.out, "poster.png"))
    keys = [screen[int(len(screen) * p)] for p in (0.2, 0.4, 0.55, 0.7, 0.85)] + [screen[-1]]
    sheet = Image.new("RGB", (W * 3, H * 2))
    for i, k in enumerate(keys):
        sheet.paste(Image.fromarray(k), ((i % 3) * W, (i // 3) * H))
    sheet.resize((W * 3 * 2, H * 2 * 2), Image.LANCZOS).save(os.path.join(a.out, "sheet.png"))
    with tempfile.TemporaryDirectory() as td:
        for i, f in enumerate(screen + [screen[-1]] * FPS):
            Image.fromarray(f).save(os.path.join(td, f"f{i:04d}.png"))
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-framerate", str(FPS), "-i", os.path.join(td, "f%04d.png"),
                        "-vf", "scale=960:720:flags=lanczos", "-r", "30", "-c:v", "libx264", "-pix_fmt", "yuv420p",
                        "-crf", "16", os.path.join(a.out, "preview.mp4")], check=True)
    print(f"{a.scene}: {len(blob) / 1024:.0f} KB packed, {len(blob) / n / 1024:.1f} KB/frame -> {a.out}")
    if a.install:
        shutil.copy(hdr, os.path.join(SKETCH, "boot_video_data.h"))
        print("installed FourRunnerDash/boot_video_data.h")


if __name__ == "__main__":
    main()
