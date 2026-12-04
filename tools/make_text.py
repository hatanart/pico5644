#!/usr/bin/env python3
"""Text in the test cards: PM8503 font and the text box positions, as in esp32-fubk.

Usage: make_text.py <src folder> <output .h>

- Font: pm8503_charset.png, "Aliased character set of the PM8503" by Inaxeon on Wikimedia Commons
  (CC0), rendered from the PROMs 4008-102-51330 / 51340, scaled up 4 x. 12 x 6 cells of 9 x 18
  dots. The empty cell is the space, the acute accent the apostrophe.
- A dot is 2 samples wide (13.5 MHz) and 2 frame rows high (one line in each field), as on the
  PM5644: a character is 18 samples x 36 rows.
- Boxes are measured on this generator's own pattern data (pattern_data.h, fubk_data.h): the
  black boxes of the PM5644 (upper 8 characters, lower 12) and FuBK's name box (13 characters,
  split by the circle's vertical centre line, which shows through a space in the middle).
- Text is centred in its box at run time (any length; no half space needed: 2-sample dots).
Frame rows: row y = field line y >> 1 of field (y & 1); 525: field 2 holds the top line.
"""
import os
import re
import sys

import numpy as np
from PIL import Image

here = os.path.dirname(os.path.abspath(__file__))
src, out = sys.argv[1], sys.argv[2]

# --- font --------------------------------------------------------------------------------------
GRID = ['ØABCDEFGHIJK', 'LMNOPQRSTUVW', 'XYZÄÖÜÊÎ ÀÂÆ', "Á%&'()Ï+,-.Ô", '0123456789:É', 'ÛÈßÑ']
ORDER = (' ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789' + "'%&()+,-.:" + 'ÄÖÜØÆÀÁÂÉÈÊÎÏÔÛÑß')
a = np.array(Image.open(os.path.join(here, 'pm8503_charset.png')).convert('RGBA'))
on = (a[..., 3] > 128) & (a[..., :3].mean(-1) > 128)
b = on.reshape(on.shape[0] // 4, 4, on.shape[1] // 4, 4)
assert (b.all(axis=(1, 3)) == b.any(axis=(1, 3))).all(), 'not a clean 4 x upscale'
cells = b.any(axis=(1, 3)).reshape(6, 18, 12, 9).transpose(0, 2, 1, 3)
cell = {ch: cells[r, c] for r, row in enumerate(GRID) for c, ch in enumerate(row)}
assert not cell[' '].any() and sorted(ORDER) == sorted(cell)
font = np.array([cell[ch] for ch in ORDER])                          # [n, 18, 9]
font_bits = (font * (1 << np.arange(8, -1, -1))).sum(-1)              # MSB = left dot

# --- pattern luma, frame rows x 720 ------------------------------------------------------------
H = open(os.path.join(src, 'pattern_data.h')).read() + open(os.path.join(src, 'fubk_data.h')).read()


def arr(name):
    m = re.search(r'\b' + name + r'\[[^\]]*\](?:\[[^\]]*\])?\s*=\s*\{(.*?)\};', H, re.S)
    return np.array([int(v) for v in re.findall(r'\d+', m.group(1))])


def define(name):
    return int(re.search(r'#define ' + name + r' (\d+)', H).group(1))


def pm5644_luma(p):
    P = p.upper()
    nrec, cb = define(P + '_NREC'), define(P + '_CENTRE_BYTES')
    el, er = define(P + '_EDGE_L_BYTES'), define(P + '_EDGE_R_BYTES')
    pl, pr = define(P + '_PAD_L_BYTES'), define(P + '_PAD_R_BYTES')
    centre = arr(p + '_centre').reshape(-1, cb)
    edge = arr(p + '_edge').reshape(-1, el + er)
    lc, le = arr(p + '_line_centre').reshape(2, nrec), arr(p + '_line_edge').reshape(2, nrec)
    rows = []
    for y in range(2 * nrec):
        t, r = y & 1, y >> 1
        e = edge[le[t, r]]
        line = np.concatenate([np.tile([128, 16], pl // 2), e[:el], centre[lc[t, r]], e[el:], np.tile([128, 16], pr // 2)])
        assert len(line) == 1440
        rows.append(line[1::2])
    rows = np.array(rows)
    if p == 'ntsc':                                   # as make_blocks.ntsc_as_esp32: one row lower,
        out = np.full_like(rows, 16)                  # frame rows 3..482 only
        out[3:483] = rows[2:482]
        rows = out
    return rows


def fubk_luma():
    blk, tab = arr('fubk_blocks').reshape(-1, 48), arr('fubk_table').reshape(-1, 30)
    return blk[tab[:576]].reshape(576, 1440)[:, 1::2]


def find_black_boxes(Y, min_w=40, min_h=16):
    """Black rectangles (row0, row1, x0, x1), inclusive."""
    groups = []
    for r in range(Y.shape[0]):
        e = np.diff(np.concatenate([[0], (Y[r] < 16 + 8).astype(int), [0]]))
        for a_, b_ in zip(np.nonzero(e == 1)[0], np.nonzero(e == -1)[0] - 1):
            if b_ - a_ < min_w:
                continue
            for g in groups:
                if r - g[1] <= 2 and abs(a_ - g[2]) < 8 and abs(b_ - g[3]) < 8:
                    g[1] = r
                    break
            else:
                groups.append([r, r, a_, b_])
    return [tuple(g) for g in groups if g[1] - g[0] + 1 >= min_h]


CAPS = (4, 16)     # dot rows of the capitals: centred in the box ...
INK = (1, 16)      # ... but the accents (from dot row 1) stay inside it


def text_box(row0, row1, x0, x1, xc, n):
    h = row1 - row0 + 1
    caps = 2 * (CAPS[1] - CAPS[0] + 1)
    top = max(row0 + (h - caps) // 2 - 2 * CAPS[0], row0 - 2 * INK[0])
    assert top + 2 * (INK[1] + 1) <= row1 + 1, 'text does not fit the box'
    assert xc - 9 * n >= x0 - 1 and xc + 9 * n <= x1 + 2, ('box too narrow', x0, x1, xc, n)
    return dict(top=top, ylo=row0, yhi=row1, xc2=int(round(2 * xc)), n=n, x0=x0, x1=x1)


boxes = {}
for p in ('pal', 'ntsc'):
    Y = pm5644_luma(p)
    b = sorted((g for g in find_black_boxes(Y) if g[2] > 100 and g[3] < 620 and 80 < g[3] - g[2] < 300),
               key=lambda g: g[0])
    print(p, 'PM5644 boxes', b, file=sys.stderr)
    assert len(b) == 2, b
    up, lo = b
    boxes[p] = [text_box(up[0], up[1], up[2], up[3], (up[2] + up[3]) / 2, 8),
                text_box(lo[0], lo[1], lo[2], lo[3], (lo[2] + lo[3]) / 2, 12)]
Y = fubk_luma()
b = find_black_boxes(Y)
b = sorted((g for g in b if g[1] - g[0] + 1 < 60 and 100 < g[2] and g[3] < 620
            and sum(h[:2] == g[:2] for h in b) == 2), key=lambda g: g[2])   # the box split in two
print('FuBK boxes', b, file=sys.stderr)
assert len(b) == 2 and b[0][:2] == b[1][:2], b                          # the two halves
xc = (b[0][3] + b[1][2]) / 2                                            # the centre line
print('FuBK centre line: samples', b[0][3] + 1, '..', b[1][2] - 1, 'centre', xc, file=sys.stderr)
fubk_box = text_box(b[0][0], b[0][1], b[0][2], b[1][3], xc, 13)

# --- output ------------------------------------------------------------------------------------
o = ['// Generated by tools/make_text.py: PM8503 font and the text boxes. Do not edit.',
     '#pragma once', '#include <stdint.h>',
     f'#define TXT_NGLYPH {len(ORDER)}',
     '// glyph rows, 9 dots each, MSB = left dot',
     f'static const uint16_t txt_font[TXT_NGLYPH][18] = {{']
o += ['    {' + ', '.join(str(int(v)) for v in g) + '},' for g in font_bits]
o += ['};', '// the glyphs\' Unicode code points (glyph 0 = space)',
      'static const uint16_t txt_chars[TXT_NGLYPH] = {' + ', '.join(str(ord(c)) for c in ORDER) + '};',
      '// top: first frame row of the glyph cell; ylo..yhi, x0..x1: the black box (frame rows, samples);',
      '// xc2: twice the centre sample; n: places',
      'typedef struct { int16_t top, ylo, yhi, x0, x1, xc2, n; } txt_box_t;']
fmt = lambda d: '{ %d, %d, %d, %d, %d, %d, %d }' % (d['top'], d['ylo'], d['yhi'], d['x0'], d['x1'], d['xc2'], d['n'])
o += [f'static const txt_box_t txt_box_pal[3] = {{ {fmt(boxes["pal"][0])}, {fmt(boxes["pal"][1])}, {fmt(fubk_box)} }};',
      f'static const txt_box_t txt_box_ntsc[2] = {{ {fmt(boxes["ntsc"][0])}, {fmt(boxes["ntsc"][1])} }};', '']
open(out, 'w').write('\n'.join(o))
for k, v in list(boxes.items()) + [('fubk', [fubk_box])]:
    print(k, v, file=sys.stderr)
