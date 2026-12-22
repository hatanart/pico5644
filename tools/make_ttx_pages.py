#!/usr/bin/env python3
"""Teletext carousel: .tti pages (as used by vbit2, wxTED, edit.tf) -> ttx_pages.h

Usage: make_ttx_pages.py <output .h> <TEST25 page file> [folder with *.tti (and vbit.conf)]

- Every PN in the files is a subpage; subpages of one page number rotate every CT seconds
  (CT,n,T) or after n transmissions (CT,n,C); default 8 s.
- Page numbers may be hex (P1AF): sent as they are, even though a TV keypad can't select them.
- P100 from the folder replaces the built-in TEST25 test page (used when there is no P100).
- FL (Fastext links) becomes packet X/27/0. Rows 1..25 are sent as text; row 0 is skipped (the
  firmware makes the header). Rows 26, 28 and 27 with designation 4+ (level 1.5 / 2.5
  enhancements) are sent as triplet packets (Hamming 24/18).
- PS flags: C4 erase 0x4000, C5 0x0001, C6 0x0002, C7 0x0004, C8 0x0008, C9 0x0010, C10 0x0020,
  C12-C14 0x0080 / 0x0100 / 0x0200. Parallel magazine mode (C11 = 0) always.
- Header: vbit.conf's header_template if the folder has one (32 characters: %%# page number,
  %H %M %S uptime clock (markers 0x81..0x84 in the output); the date fields are filled with the date this script ran), else
  "PICO5644 TEXT <page>  hh:mm:ss".
Characters: ESC + c means control code c - 0x40; 0x80..0x9F are control codes too.
"""
import datetime
import glob
import os
import re
import sys

HAM = [0x15, 0x02, 0x49, 0x5E, 0x64, 0x73, 0x38, 0x2F, 0xD0, 0xC7, 0x8C, 0x9B, 0xA1, 0xB6, 0xFD, 0xEA]


def par(c):
    c &= 0x7F
    return c | (0x80 if bin(c).count('1') % 2 == 0 else 0)


def decode(raw):
    """tti row text (bytes) -> list of 7-bit teletext codes."""
    out, i = [], 0
    while i < len(raw):
        c = raw[i]
        if c == 0x1B and i + 1 < len(raw):
            out.append((raw[i + 1] - 0x40) & 0x7F)
            i += 2
            continue
        out.append(c - 0x80 if 0x80 <= c <= 0x9F else c & 0x7F)
        i += 1
    return out


def mrag(mag, row):
    return [HAM[(mag & 7) | (row & 1) << 3], HAM[row >> 1]]


def row_packet(mag, row, codes):
    codes = (codes + [0x20] * 40)[:40]
    return mrag(mag, row) + [par(c) for c in codes]


def ham2418(v):
    """Hamming 24/18 (ETS 300 706 8.3): 18 data bits -> 3 bytes, bit 1 sent first (LSB of byte 0).
    Parity bits at 1, 2, 4, 8, 16, overall parity at 24; all checks odd."""
    bits = [0] * 25                                          # bits[1..24]
    pos = [3, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15, 17, 18, 19, 20, 21, 22, 23]
    for i, b in enumerate(pos):
        bits[b] = v >> i & 1
    for pb in (1, 2, 4, 8, 16):
        cover = [b for b in range(1, 24) if b & pb and b != pb]
        bits[pb] = 1 ^ (sum(bits[b] for b in cover) & 1)
    bits[24] = 1 ^ (sum(bits[1:24]) & 1)
    val = sum(bits[b] << (b - 1) for b in range(1, 25))
    return [val & 0xFF, val >> 8 & 0xFF, val >> 16]


def triplet_packet(mag, row, codes):
    """X/26, X/27 (designation 4+), X/28 from tti: designation code, then 13 triplets of 3 characters
    with 6 bits each (as vbit2 / edit.tf write them); missing triplets = termination marker."""
    codes = (codes + [0x7F] * 40)[:40]
    d = [HAM[codes[0] & 15]]
    for t in range(13):
        c = codes[1 + 3 * t:4 + 3 * t]
        d += ham2418((c[0] & 0x3F) | (c[1] & 0x3F) << 6 | (c[2] & 0x3F) << 12)
    return mrag(mag, row) + d


def fastext_packet(mag, links):
    """X/27/0: 6 links (red, green, yellow, cyan, next, index), any subpage (3F7F)."""
    d = [HAM[0]]
    for ln in (links + ['8ff'] * 6)[:6]:
        m = int(ln[0], 16) & 7
        pg = int(ln[1:3], 16)
        rel = m ^ (mag & 7)                      # magazine relative to this page's
        d += [HAM[pg & 15], HAM[pg >> 4], HAM[0xF], HAM[0x7 | (rel & 1) << 3],
              HAM[0xF], HAM[0x3 | (rel >> 1 & 1) << 2 | (rel >> 2 & 1) << 3]]
    d += [HAM[0xF], 0, 0]                        # link control: show row 24; no CRC
    assert len(d) == 40
    return mrag(mag, 27) + d


def hexint(t, n=None):
    """Leading hex digits of t (as the firmware's hexval): 'XXX0' -> 0."""
    m = re.match(r'\s*([0-9A-Fa-f]*)', t)
    d = m.group(1)[:n] if n else m.group(1)
    return int(d, 16) if d else 0


def parse_tti(path):
    subs, cur, ct = [], None, (8, 'T')
    for line in open(path, 'rb').read().split(b'\n'):
        line = line.rstrip(b'\r')
        if len(line) < 3 or line[2:3] != b',':
            continue
        cmd, arg = line[:2].decode(errors='replace'), line[3:]
        if cmd == 'PN':
            pn = arg.decode(errors='replace').strip()
            cur = dict(page=hexint(pn, 3), sub=hexint(pn[3:5]), sc=0, ps=0x8000, rows={}, fl=None, enh=[])
            subs.append(cur)
        elif cur is None:
            if cmd == 'CT':
                a = arg.decode(errors='replace').split(',')
                ct = (int(re.match(r'\s*(\d*)', a[0]).group(1) or 8), (a[1:] or ['T'])[0].strip()[:1] or 'T')
            continue
        elif cmd == 'SC':
            cur['sc'] = hexint(arg.decode(errors='replace'), 4)
        elif cmd == 'PS':
            cur['ps'] = hexint(arg.decode(errors='replace'), 4)
        elif cmd == 'CT':
            a = arg.decode(errors='replace').split(',')
            ct = (int(re.match(r'\s*(\d*)', a[0]).group(1) or 8), (a[1:] or ['T'])[0].strip()[:1] or 'T')
        elif cmd == 'FL':
            cur['fl'] = ['%03x' % hexint(x, 3) for x in arg.decode(errors='replace').split(',')]
        elif cmd == 'OL':
            m = re.match(rb'\s*(\d+),(.*)', arg, re.S)
            if not m:
                continue
            r = int(m.group(1))
            if 1 <= r <= 25:
                cur['rows'][r] = decode(m.group(2))
            elif r in (26, 27, 28):                      # enhancement packets: one per designation code
                codes = decode(m.group(2))
                if codes and not (r == 27 and (codes[0] & 15) < 4):   # X/27/0..3 = links (use FL)
                    cur['enh'].append((r, codes))
    for s in subs:
        s['ct'] = ct
    return subs


def test25(path):
    page = open(path, 'rb').read()[:1000]
    return [dict(page=0x100, sub=0, sc=0, ps=0x8000, fl=None, ct=(8, 'T'), enh=[],
                 rows={r: list(page[r * 40:(r + 1) * 40]) for r in range(1, 25)})]


TOKENS = [('%%#', 0x81, 3), ('%%a', 0x85, 3), ('%%b', 0x86, 3), ('%H', 0x82, 2), ('%M', 0x83, 2),
          ('%S', 0x84, 2), ('%d', 0x87, 2), ('%e', 0x88, 2), ('%m', 0x89, 2), ('%y', 0x8A, 2)]
DEFAULT_TEMPLATE = b'PICO5644 %%# %%a %d %%b\x1bC%H:%M:%S'          # as ttxc.c


def header_template(folder):
    """32 bytes with the markers of ttx_blob.h (the firmware fills in page, date and time)."""
    t = DEFAULT_TEMPLATE
    conf = os.path.join(folder, 'vbit.conf') if folder else None
    status = b' ' * 20
    if conf and os.path.exists(conf):
        for line in open(conf, 'rb').read().split(b'\n'):
            line = line.rstrip(b'\r')
            if line.startswith(b'header_template='):
                t = line.split(b'=', 1)[1]
            if line.startswith(b'status_display='):
                status = bytes(decode(line.split(b'=', 1)[1]))[:20].ljust(20)
    c, out, i = decode(t), [], 0
    while i < len(c) and len(out) < 32:
        for tok, m, n in TOKENS:
            if c[i:i + len(tok)] == list(tok.encode()):
                out += [m] * n
                i += len(tok)
                break
        else:
            out.append(c[i])
            i += 1
    return (out + [0x20] * 32)[:32], status


def main():
    out, t25 = sys.argv[1], sys.argv[2]
    folder = sys.argv[3] if len(sys.argv) > 3 else None
    subs = []
    if folder:
        for f in sorted(glob.glob(os.path.join(folder, '*.tti'))):
            subs += parse_tti(f)
    if not any(s['page'] == 0x100 for s in subs):
        subs = test25(t25) + subs
    pages = {}
    for s in subs:
        pages.setdefault(s['page'], []).append(s)
    pkts, page_rows, sub_rows = [], [], []
    for pg in sorted(pages, key=lambda p: ((p >> 8) - 1) % 8 * 256 + (p & 0xFF)):   # magazine 1..8
        ss = pages[pg]
        mag = (pg >> 8) & 7
        ct, kind = ss[0]['ct']
        page_rows.append((pg, len(sub_rows), len(ss), max(1, ct), 1 if kind == 'C' else 0))
        for s in ss:
            p0 = len(pkts)
            if s['fl']:
                pkts.append(fastext_packet(mag, s['fl']))
            for r, codes in sorted(s['enh'], key=lambda e: (e[0] != 27, e[0] != 28, e[1][0] & 15)):
                pkts.append(triplet_packet(mag, r, codes))   # X/27, X/28, X/26 before the rows
            for r in sorted(s['rows']):
                pkts.append(row_packet(mag, r, s['rows'][r]))
            sub_rows.append((s['sc'] if s['sc'] else (s['sub'] if len(ss) > 1 else 0), s['ps'], p0, len(pkts) - p0))
    tmpl, status = header_template(folder)
    # blob (ttx_blob.h): header, then per page: page record, per subpage: record + packets
    import struct
    body = b''
    for pg, sub0, nsub, ct, cycles in page_rows:
        body += struct.pack('<HHBBH', pg, nsub, min(ct, 255), cycles, 0)
        for sc, ps, p0, n in sub_rows[sub0:sub0 + nsub]:
            body += struct.pack('<HHHH', sc, ps, n, 0) + bytes(b for p in pkts[p0:p0 + n] for b in p)
            body += bytes(-len(body) % 4)
    hdr = struct.pack('<IIIHH', 0x32585454, 0, 68, len(page_rows), len(sub_rows)) + bytes(tmpl) + status
    assert len(hdr) == 68
    blob = hdr + body
    with open(out, 'w') as f:
        f.write('// Generated by tools/make_ttx_pages.py: the built-in teletext pages (ttx_blob.h format).\n')
        f.write('// Do not edit.\n#pragma once\n#include <stdint.h>\n')
        f.write(f'static const uint8_t ttx_builtin[{len(blob)}] __attribute__((aligned(4))) = {{\n')
        for i in range(0, len(blob), 32):
            f.write(','.join(str(b) for b in blob[i:i + 32]) + ',\n')
        f.write('};\n')
    print(f'{len(page_rows)} pages, {len(sub_rows)} subpages, {len(pkts)} packets ({len(pkts) * 42} bytes)',
          file=sys.stderr)


if __name__ == '__main__':
    main()
