#!/usr/bin/env python3
"""Extra test patterns (as in esp32-fubk, esp32/tools/patterns20.py) for the Pico's BT.656 output.

Usage: make_extra.py <output .h>

Same geometry and edges as the ESP32 version, but sampled at 13.5 MHz (BT.601, 720 samples per
line) and written as 8-bit Cb Y Cr Y. Each pattern is stored like FuBK: 48-byte blocks (24
samples), identical blocks once, and a table of 30 block numbers per frame row.

Geometry is in "units" of one picture row: the picture is H = rows high and W = 4/3 H wide, so
equal units are square on a 4:3 screen.
  PAL : picture 10.5 .. 62.5 us after 0H, 576 rows, black 0 mV, white 700 mV
  NTSC: picture 9.4 .. 62.05 us after 0H, 480 rows (frame rows 3..482 of our 486: lines 22..261 and
        285..524, exactly as esp32-fubk), black 7.5 IRE
Rectangles get exact area coverage per sample and row, circles 4 x 4 supersampling. Luma is
low-passed for a 150 ns rise, chroma for 400 ns, then cut by the soft-edged picture window.
Codes: 16 = black, 235 = white (NTSC: the ADV7391 adds the 7.5 IRE pedestal, so 16 = 7.5 IRE).
"""
import sys

import numpy as np
from scipy.ndimage import gaussian_filter1d
from scipy.special import erf

FS = 13.5e6
BLK, BPL = 48, 30                                # bytes per block, blocks per line (1440 bytes)
LUMA_SIGMA = 150e-9 / 2.563 * FS
CHROMA_SIGMA = 400e-9 / 2.563 * FS


def step(t, at, rise):
    """Smooth 0 -> 1 step, 50 % at `at`, 10-90 % rise time `rise` (Gaussian edge)."""
    return 0.5 * (1 + erf((t - at) / (rise / 2.563 * np.sqrt(2))))


class Std:
    def __init__(self, name):
        self.name = name
        if name == 'PAL':
            self.t_act = 132 / FS                # first active sample: 132 samples after 0H
            self.t0, self.t1 = 10.5e-6, 62.5e-6
            self.rows, self.frame_rows, self.row0 = 576, 576, 0
            self.pluge = 0.02                    # -2 % / +2 %
            self.mb = [0.5e6, 1e6, 2e6, 4e6, 4.8e6, 5.8e6]
        else:
            self.t_act = 122 / FS                # 122 samples after 0H
            self.t0, self.t1 = 9.4e-6, 62.05e-6
            self.rows, self.frame_rows, self.row0 = 480, 486, 3   # as esp32-fubk: lines 22..261, 285..524
            self.pluge = 4 / 92.5                # 3.5 / 11.5 IRE around 7.5 IRE black
            self.mb = [0.5e6, 1.25e6, 2e6, 3e6, 3.58e6, 4.1e6]
        self.t = self.t_act + np.arange(720) / FS


class Canvas:
    def __init__(self, std):
        self.std = std
        self.H = std.rows
        self.W = self.H * 4 / 3
        self.cell = self.H / 12                  # 16 x 12 square cells
        self.dx = self.W / ((std.t1 - std.t0) * FS)          # units per sample
        self.x = (std.t - std.t0) / (std.t1 - std.t0) * self.W
        self.y = np.arange(self.H) + 0.5
        self.rgb = np.zeros((3, self.H, 720))   # R'G'B', 0..1 = black..white
        self.extra_y = np.zeros((self.H, 720))  # added after filtering (multiburst), 0..1 scale
        self.units_per_us = self.W / ((std.t1 - std.t0) * 1e6)

    def _cov1(self, c, w, a, b):
        return np.clip((np.minimum(c + w / 2, b) - np.maximum(c - w / 2, a)) / w, 0, 1)

    def rect(self, x0, x1, y0, y1):
        return np.outer(self._cov1(self.y, 1.0, y0, y1), self._cov1(self.x, self.dx, x0, x1))

    def ring(self, cx, cy, r, thick, ss=4):
        cov = np.zeros((self.H, 720))
        r0, r1 = r - thick / 2, r + thick / 2
        rows = np.arange(max(0, int(cy - r1) - 1), min(self.H, int(cy + r1) + 2))
        cols = np.nonzero((self.x > cx - r1 - 2 * self.dx) & (self.x < cx + r1 + 2 * self.dx))[0]
        sub = (np.arange(ss) + 0.5) / ss - 0.5
        xs = (self.x[cols][:, None] + sub[None, :] * self.dx).ravel()
        for r_ in rows:
            ys = self.y[r_] + sub
            d = np.sqrt((xs[None, :] - cx) ** 2 + (ys[:, None] - cy) ** 2)
            inside = ((d >= r0) & (d <= r1)).reshape(ss, len(cols), ss)
            cov[r_, cols] = inside.mean(axis=(0, 2))
        return cov

    def paint(self, cov, rgb):
        rgb = np.asarray(rgb, float).reshape(3, 1, 1)
        self.rgb = self.rgb * (1 - cov) + rgb * cov

    def fill(self, rgb):
        self.paint(np.ones((self.H, 720)), rgb)

    def _edge_rows(self, y0, y1):
        """PAL: frame rows 0 and 575 are lines 23 and 623, which carry picture only in their 2nd /
        1st half (the ADV7391 blanks the rest, as the standard says). Lines at the picture edge
        move inside, to rows 1-2 and 573-574, so they are whole lines, one in each field."""
        if self.std.name == 'PAL':
            if y0 < 1:
                y0, y1 = 1, y1 + 1 - y0
            if y1 > self.H - 1:
                y0, y1 = y0 - (y1 - self.H + 1), self.H - 1
        return y0, y1

    def hline(self, y, rgb, x0=None, x1=None):
        """2 rows thick (one line in each field), centred on y."""
        y = min(max(y, 1), self.H - 1)
        self.paint(self.rect(0 if x0 is None else x0, self.W if x1 is None else x1, *self._edge_rows(y - 1, y + 1)), rgb)

    def vline(self, x, rgb, y0=None, y1=None, width_us=0.25):
        w = width_us * self.units_per_us
        self.paint(self.rect(x - w / 2, x + w / 2, 0 if y0 is None else y0, self.H if y1 is None else y1), rgb)

    def frame(self, x0, x1, y0, y1, rgb):
        w = 0.25 * self.units_per_us
        self.paint(self.rect(x0, x1, *self._edge_rows(y0, y0 + 2)), rgb)
        self.paint(self.rect(x0, x1, *self._edge_rows(y1 - 2, y1)), rgb)
        self.paint(self.rect(x0, x0 + w, y0, y1), rgb)
        self.paint(self.rect(x1 - w, x1, y0, y1), rgb)

    def ycbcr(self):
        """-> (frame_rows, 1440) bytes, Cb Y Cr Y."""
        s = self.std
        r, g, b = self.rgb
        y = 0.299 * r + 0.587 * g + 0.114 * b
        area = step(s.t, s.t0, 150e-9) - step(s.t, s.t1, 150e-9)
        Y = (gaussian_filter1d(y, LUMA_SIGMA, axis=-1, mode='nearest') + self.extra_y) * area
        Cb = gaussian_filter1d((b - y) / 1.772, CHROMA_SIGMA, axis=-1, mode='nearest') * area
        Cr = gaussian_filter1d((r - y) / 1.402, CHROMA_SIGMA, axis=-1, mode='nearest') * area
        yc = np.clip(np.round(16 + 219 * Y), 1, 254)
        cb = np.clip(np.round(128 + 224 * Cb[:, 0::2]), 1, 254)   # co-sited with even samples
        cr = np.clip(np.round(128 + 224 * Cr[:, 0::2]), 1, 254)
        out = np.empty((s.frame_rows, 1440), np.uint8)
        out[:, 0::4], out[:, 1::2], out[:, 2::4] = 128, 16, 128   # rows outside the picture: black
        rows = slice(s.row0, s.row0 + s.rows)
        out[rows, 0::4], out[rows, 1::2], out[rows, 2::4] = cb, yc, cr
        return out


WHITE, BLACK = (1, 1, 1), (0, 0, 0)


def grey(p):
    return (p, p, p)


def _grid(c, rgb):
    for k in range(13):
        c.hline(k * c.cell, rgb)
    for k in range(17):
        c.vline(k * c.cell, rgb)


def crosshatch(std):
    c = Canvas(std)
    _grid(c, WHITE)
    return c


def dots(std):
    c = Canvas(std)
    w = 0.25 * c.units_per_us
    for j in range(13):
        for k in range(17):
            x, y = k * c.cell, j * c.cell
            c.paint(c.rect(x - w / 2, x + w / 2, *c._edge_rows(y - 1, y + 1)), WHITE)
    return c


def circles(std):
    c = Canvas(std)
    _grid(c, grey(0.6))
    th = 2.5
    c.paint(c.ring(c.W / 2, c.H / 2, 5.5 * c.cell, th), WHITE)
    for cx in (2 * c.cell, c.W - 2 * c.cell):
        for cy in (2 * c.cell, c.H - 2 * c.cell):
            c.paint(c.ring(cx, cy, 1.5 * c.cell, th), WHITE)
    return c


def colour_bars(std):
    c = Canvas(std)
    bars = [WHITE, (.75, .75, 0), (0, .75, .75), (0, .75, 0), (.75, 0, .75), (.75, 0, 0), (0, 0, .75), BLACK]
    for i, rgb in enumerate(bars):
        c.paint(c.rect(i * c.W / 8, (i + 1) * c.W / 8, 0, c.H), rgb)
    return c


def greyscale_pluge(std):
    c = Canvas(std)
    h = round(c.H * 2 / 3 / 2) * 2
    for i in range(11):
        c.paint(c.rect(i * c.W / 11, (i + 1) * c.W / 11, 0, h), grey(i / 10))
    d = std.pluge
    for i, rgb in enumerate([BLACK, grey(-d), BLACK, grey(d), BLACK, WHITE, BLACK]):
        c.paint(c.rect(i * c.W / 7, (i + 1) * c.W / 7, h, c.H), rgb)
    return c


def field(rgb):
    def f(std):
        c = Canvas(std)
        c.fill(rgb)
        return c
    return f


def multiburst(std):
    c = Canvas(std)
    c.paint(c.rect(0, 0.10 * c.W, 0, c.H), WHITE)
    c.paint(c.rect(0.16 * c.W, c.W, 0, c.H), grey(0.5))
    slot = (1.0 - 0.18) * c.W / 6
    for i, f in enumerate(std.mb):
        xa = 0.18 * c.W + i * slot + 0.1 * slot
        xb = xa + 0.8 * slot
        ta = std.t0 + xa / c.W * (std.t1 - std.t0)
        tb = std.t0 + xb / c.W * (std.t1 - std.t0)
        env = step(std.t, ta, 300e-9) - step(std.t, tb, 300e-9)
        c.extra_y += (0.3 * env * np.sin(2 * np.pi * f * (std.t - ta)))[None, :]
    return c


def overscan(std):
    c = Canvas(std)
    W, H = c.W, c.H
    c.frame(0, W, 0, H, WHITE)
    c.frame(0.05 * W, 0.95 * W, round(0.05 * H / 2) * 2, H - round(0.05 * H / 2) * 2, grey(0.75))
    c.frame(0.10 * W, 0.90 * W, round(0.10 * H / 2) * 2, H - round(0.10 * H / 2) * 2, grey(0.5))
    c.hline(H / 2, WHITE, W / 2 - c.cell, W / 2 + c.cell)
    c.vline(W / 2, WHITE, H / 2 - c.cell, H / 2 + c.cell)
    return c


def window(std):
    c = Canvas(std)
    c.paint(c.rect(c.W / 4, 3 * c.W / 4, round(c.H / 8) * 2, round(3 * c.H / 8) * 2), WHITE)
    return c


# (C name, function, flags). Flag 1 = no colour burst. Order = pattern numbers 2.. (as esp32-fubk).
PATTERNS = [
    ('crosshatch', crosshatch, 0),
    ('dots', dots, 0),
    ('circles', circles, 0),
    ('bars', colour_bars, 0),
    ('greyscale', greyscale_pluge, 0),
    ('white', field(WHITE), 0),
    ('red', field((1, 0, 0)), 0),
    ('green', field((0, 1, 0)), 0),
    ('blue', field((0, 0, 1)), 0),
    ('black', field(BLACK), 0),
    ('multiburst', multiburst, 0),
    ('overscan', overscan, 0),
    ('window', window, 0),
    ('multiburst_nb', multiburst, 1),
]


IRE_MV = 714.3 / 100


def smpte_bars(std):
    """SMPTE EG-1 bars as esp32-fubk draws them (make_tables20.smpte_values / smpte_picture):
    7 bars between 9.4 and 62.05 us; top band rows 0..319, castellations 320..359, bottom 360..479
    (-I, white, +Q, black, PLUGE 3.5 / 7.5 / 11.5 IRE, black). Edges: luma 150 ns, chroma 400 ns.
    -> frame rows x 1440 bytes (Cb Y Cr Y); codes: 16 = 7.5 IRE (the encoder adds the setup)."""
    def rgb(r, g, b, amp=0.75):
        r, g, b = r * amp, g * amp, b * amp
        y = 0.299 * r + 0.587 * g + 0.114 * b
        s = 92.5 * IRE_MV
        return (7.5 * IRE_MV + s * y, s * 0.493 * (b - y), s * 0.877 * (r - y))
    black = (7.5 * IRE_MV, 0.0, 0.0)
    c33, s33 = np.cos(np.radians(33)), np.sin(np.radians(33))

    def iq(i, q):
        return (7.5 * IRE_MV, (-i * s33 + q * c33) * IRE_MV, (i * c33 + q * s33) * IRE_MV)
    top = [rgb(1, 1, 1), rgb(1, 1, 0), rgb(0, 1, 1), rgb(0, 1, 0), rgb(1, 0, 1), rgb(1, 0, 0), rgb(0, 0, 1)]
    mid = [rgb(0, 0, 1), black, rgb(1, 0, 1), black, rgb(0, 1, 1), black, rgb(1, 1, 1)]
    bot = [(1.25, iq(-20, 0)), (1.25, (100 * IRE_MV, 0.0, 0.0)), (1.25, iq(0, 20)), (1.25, black),
           (1 / 3, (3.5 * IRE_MV, 0.0, 0.0)), (1 / 3, black), (1 / 3, (11.5 * IRE_MV, 0.0, 0.0)), (1.0, black)]
    bands = [(0, [(1.0, v) for v in top]), (320, [(1.0, v) for v in mid]), (360, bot)]
    p0, p1 = std.t0, std.t1
    wbar = (p1 - p0) / 7
    t = std.t
    lines = []
    for _, segs in bands:
        Y = np.zeros(720); U = np.zeros(720); V = np.zeros(720)
        x = p0
        for w, (vy, vu, vv) in segs:
            a, b = x, x + w * wbar
            Y += (vy - 7.5 * IRE_MV) * (step(t, a, 150e-9) - step(t, b, 150e-9))
            U += vu * (step(t, a, 400e-9) - step(t, b, 400e-9))
            V += vv * (step(t, a, 400e-9) - step(t, b, 400e-9))
            x = b
        s = 92.5 * IRE_MV
        yc = np.clip(np.round(16 + 219 * Y / s), 1, 254)
        cb = np.clip(np.round(128 + 224 * (U / (0.493 * s)) / 1.772), 1, 254)[0::2]
        cr = np.clip(np.round(128 + 224 * (V / (0.877 * s)) / 1.402), 1, 254)[0::2]
        ln = np.empty(1440, np.uint8)
        ln[0::4], ln[1::2], ln[2::4] = cb, yc, cr
        lines.append(ln)
    out = np.empty((std.frame_rows, 1440), np.uint8)
    out[:, 0::4], out[:, 1::2], out[:, 2::4] = 128, 16, 128
    starts = [b0 for b0, _ in bands] + [std.rows]
    for i in range(3):
        out[std.row0 + starts[i]:std.row0 + starts[i + 1]] = lines[i]
    return out


def blocks(img):
    """(rows, 1440) -> unique 48-byte blocks, unique rows (n, 30) of block numbers, row map."""
    b = img.reshape(-1, BLK)
    uniq, inv = np.unique(b, axis=0, return_inverse=True)
    tab = inv.reshape(img.shape[0], BPL)
    rows, rowmap = np.unique(tab, axis=0, return_inverse=True)
    return uniq, rows, rowmap.ravel()


def c_array(ctype, name, a, per_line=24):
    a = np.asarray(a).ravel()
    lines = [', '.join(str(int(v)) for v in a[i:i + per_line]) for i in range(0, len(a), per_line)]
    return f'static const {ctype} {name}[{len(a)}] = {{\n' + ',\n'.join(lines) + '\n};\n'


def main():
    out = [f'// Generated by tools/make_extra.py: the esp32-fubk extra patterns at 13.5 MHz. Do not edit.\n'
           f'#pragma once\n#include <stdint.h>\n#define XP_BLK {BLK}\n#define XP_BPL {BPL}\n'
           f'#define XP_N {len(PATTERNS)}\n#define XP_NOBURST 1\n'
           '// blk: unique 48-byte blocks; tab: unique rows of 30 block numbers; map: frame row -> tab row\n'
           'typedef struct { const uint8_t *blk; uint32_t nblk; const uint16_t *tab; uint32_t nrows;\n'
           '                 const uint16_t *map; uint8_t flags; } xpat_t;\n']
    for sname in ('PAL', 'NTSC'):
        std = Std(sname)
        entries = []
        for name, fn, flags in PATTERNS:
            img = fn(std).ycbcr()
            uniq, tab, rowmap = blocks(img)
            n = f'{sname.lower()}_{name}'
            out.append(c_array('uint8_t', n + '_blk', uniq))
            out.append(c_array('uint16_t', n + '_tab', tab, 30))
            out.append(c_array('uint16_t', n + '_map', rowmap))
            entries.append(f'    {{ {n}_blk, {len(uniq)}, {n}_tab, {len(tab)}, {n}_map, {flags} }},  // {name}')
            print(f'{sname} {name:14s} {len(uniq):5d} blocks, {len(tab):4d} rows, '
                  f'{len(uniq) * BLK + tab.size * 2 + rowmap.size * 2:7d} bytes', file=sys.stderr)
        out.append(f'static const xpat_t {sname.lower()}_xpat[XP_N] = {{\n' + '\n'.join(entries) + '\n};\n')
        if sname == 'NTSC':                     # pattern 1 in NTSC: the SMPTE bars, as esp32-fubk
            uniq, tab, rowmap = blocks(smpte_bars(std))
            out.append(c_array('uint8_t', 'ntsc_smpte_blk', uniq))
            out.append(c_array('uint16_t', 'ntsc_smpte_tab', tab, 30))
            out.append(c_array('uint16_t', 'ntsc_smpte_map', rowmap))
            out.append(f'static const xpat_t ntsc_smpte_pat = {{ ntsc_smpte_blk, {len(uniq)}, ntsc_smpte_tab, {len(tab)}, ntsc_smpte_map, 0 }};\n')
    open(sys.argv[1], 'w').write('\n'.join(out))


if __name__ == '__main__':
    main()
