#!/usr/bin/env python3
"""docs/patterns.png: all patterns on one sheet, rendered from the tables the firmware sends.

Usage: render_pattern.py <src folder> <output .png>

Reads card_blocks.h, extra_patterns.h, picture_data.h and text_data.h and rebuilds each frame
as build_line() does: blocks -> 720-sample lines (Cb Y Cr Y), then the PM8503 text with the
firmware's default lines (draw_text). BT.601 to RGB; the central 704 samples are the 4:3 picture.
These are ideal pictures of the signal, not photos of a TV.
"""
import os
import re
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

src, out = sys.argv[1], sys.argv[2]
ALL = ''.join(open(os.path.join(src, f)).read()
              for f in ('card_blocks.h', 'extra_patterns.h', 'picture_data.h', 'text_data.h'))


def arr(name):
    m = re.search(r'\b' + name + r'(?:\[[^\]]*\])+\s*=\s*\{(.*?)\};', ALL, re.S)
    return np.array([int(v, 0) for v in re.findall(r'0x[0-9A-Fa-f]+|\d+', m.group(1))])


def frame(prefix):
    """Frame rows x 1440 bytes (Cb Y Cr Y) of a block pattern; FuBK: its first frame."""
    rows = 486 if prefix.startswith('ntsc') else 576
    blk = arr(prefix + '_blk').reshape(-1, 48)
    tab = arr(prefix + '_tab').reshape(-1, 30)
    return blk[tab[arr(prefix + '_map')[:rows]]].reshape(rows, 1440).astype(np.uint8)


# ---- text in the cards (draw_text in main.c) ----
font = arr('txt_font').reshape(-1, 18)
chars = list(arr('txt_chars'))


def draw_text(img, box, s):
    top, ylo, yhi, x0, x1, xc2, n = box
    g = [chars.index(ord(c)) if ord(c) in chars else 0 for c in s.upper()][:n]
    x = (xc2 - 18 * len(g)) // 2
    for gi in g:
        if gi:
            for y in range(ylo, yhi + 1):
                dy = y - top
                if not 0 <= dy < 36:
                    continue
                bits = font[gi][dy >> 1]
                on = [1 if bits & (0x100 >> (i >> 1)) else 0 for i in range(18)]   # as draw_text in main.c:
                for i in range(18):                                                 # [1 2 1] / 4 edges
                    k = (on[i - 1] if i else 0) + 2 * on[i] + (on[i + 1] if i < 17 else 0)
                    img[y, 2 * (x + i) + 1] = (16, 71, 126, 180, 235)[k]
                for s2 in range(x & ~1, x + 18, 2):
                    img[y, 2 * s2] = 128
                    img[y, 2 * s2 + 2] = 128
        x += 18


def ycc_rgb(y, cb, cr):
    y, u, v = (y - 16) * 255 / 219, (cb - 128) * 255 / 224, (cr - 128) * 255 / 224
    rgb = np.stack([y + 1.402 * v, y - 0.344136 * u - 0.714136 * v, y + 1.772 * u], -1)
    return np.clip(np.round(rgb), 0, 255).astype(np.uint8)


def to_image(img, ntsc):
    a = img.astype(float)
    cb, cr = np.repeat(a[:, 0::4], 2, axis=1), np.repeat(a[:, 2::4], 2, axis=1)   # 4:2:2 -> 4:4:4
    for c in (cb, cr):
        c[:, 1:-1] = (c[:, :-2] + 2 * c[:, 1:-1] + c[:, 2:]) / 4
    rgb = ycc_rgb(a[:, 1::2], cb, cr)[:, 8:712]          # 704 samples = 4:3
    if ntsc:
        rgb = rgb[3:483]
    return Image.fromarray(rgb)


def picture(std):
    rows = 288 if std == 'pal' else 240
    pal = arr(std + '_pic_pal').reshape(256, 3).astype(float)
    rgb = ycc_rgb(*np.moveaxis(pal, 1, 0))
    return Image.fromarray(rgb[arr(std + '_pic').reshape(rows, 320)])


def card(std):
    img = frame(std + '_pm5644')
    bx = arr('txt_box_' + std).reshape(-1, 7)
    draw_text(img, bx[0], 'PICO5644')
    draw_text(img, bx[1], 'TEST PATTERN')
    return to_image(img, std == 'ntsc')


def fubk():
    img = frame('fubk')
    draw_text(img, arr('txt_box_pal').reshape(-1, 7)[2], 'PICO 5644')
    return to_image(img, False)


EXTRA = [('crosshatch', 'crosshatch'), ('dots', 'dots'), ('circles', 'circles'),
         ('bars', 'colour bars 100/0/75/0'), ('greyscale', 'greyscale + PLUGE'), ('white', 'white'),
         ('red', 'red'), ('green', 'green'), ('blue', 'blue'), ('black', 'black'),
         ('multiburst', 'multiburst'), ('overscan', 'overscan / safe areas'), ('window', 'window'),
         ('multiburst_nb', 'multiburst, no burst')]
tiles = [(card('pal'), '625  0  PM5644'), (fubk(), '625  1  FuBK'),
         (card('ntsc'), '525  0  PM5644'), (to_image(frame('ntsc_smpte'), True), '525  1  SMPTE bars')]
tiles += [(to_image(frame('pal_' + n), False), f'{i}  {t}') for i, (n, t) in enumerate(EXTRA, 2)]
tiles.append((picture('pal'), '16  non-interlaced picture'))

# ---- the sheet (layout of esp32-fubk's docs/patterns.png) ----
COLS, TW, TH, GAP, X0, Y0, LAB = 5, 200, 150, 10, 10, 50, 32
rows = (len(tiles) + COLS - 1) // COLS
W = X0 * 2 + COLS * TW + (COLS - 1) * GAP
H = Y0 + rows * (TH + LAB) + 4
sheet = Image.new('RGB', (W, H), (32, 32, 32))
d = ImageDraw.Draw(sheet)
ttf = lambda bold, size: ImageFont.truetype(
    '/usr/share/fonts/truetype/dejavu/DejaVuSans%s.ttf' % ('-Bold' if bold else ''), size)
d.text((X0, 16), 'All patterns (BOOTSEL button)', font=ttf(True, 22), fill=(235, 235, 235))
note = '2–16: the same in 625 and 525'
f = ttf(False, 14)
d.text((W - X0 - d.textlength(note, font=f), 22), note, font=f, fill=(160, 160, 160))
for i, (im, label) in enumerate(tiles):
    x, y = X0 + (i % COLS) * (TW + GAP), Y0 + (i // COLS) * (TH + LAB)
    d.rectangle([x - 1, y - 1, x + TW, y + TH], outline=(90, 90, 90))
    sheet.paste(im.resize((TW, TH), Image.LANCZOS), (x, y))
    d.text((x, y + TH + 6), label, font=f, fill=(225, 225, 225))
os.makedirs(os.path.dirname(out) or '.', exist_ok=True)
sheet.save(out, optimize=True)
print(out, sheet.size)
