# PM5644 line timing, from the card's own control code

How pico5644 (and esp32-fubk) know which table record goes on which line. Found 2026-12-05.

The control EPROMs, 59371 (625 lines, ID string `PHILIPS,PM5644/625,1,2.0`) and 59401 (525 lines),
are programs for an 8051-family processor. `tools/d51.py` is a small 8051 disassembler
(`python3 tools/d51.py rom.bin start end`, addresses in hex).

## How the processor plays a pattern

- INT0 / INT1 are the field 1 / field 2 interrupts. Address 2Bh counts fields (PAL 0..7, the
  8-field sequence; NTSC 0..3); input P1.5 resets it at the start of the sequence.
- TMOD = 65h: timer 0 is a 16-bit counter and timer 1 an 8-bit auto-reload counter with
  TH1 = FFh, both on external pulses: lines. Every step writes one 3-byte record
  (ctrl, edge, v) to the pattern hardware (MOVX at R0 = 4, 5, 6). ctrl bits 0 and 1 are the low
  bits of the ROM rows (centre row = 2 v + bit 0, edge row = 2 edge + bit 1); bits 6 and 7 are
  flags for the hardware.
- Per field, timer 0 steps through a chain of handlers. For the PM5644 card the setup picks the
  table by field (PAL 6E26h, 718Ch, 74F2h, 7858h for fields 1-4: fields 3 and 4 differ only in
  ctrl bit 1 on the anti-PAL lines: the other edge row variant, with U / V of the border
  castellations inverted; the PAL 4-field sequence, played by pico5644 too; NTSC 5E90h, 616Fh),
  copies records 0 and 1 to 33h..38h
  and points timer 1's stream at record 2.

Counts after the field interrupt (the first counted line = 1):

The timer chain that runs in a field was chosen in the field before (the interrupt does
`MOV 40h,42h` / `41h,43h` and only then looks up the next chain, table at 0534h), while the line table
is chosen for the current field. Missed at first (2026-12-05), which swapped the two header records
between the fields; corrected 2026-12-22.

| PAL count | tables 6E26h, 74F2h (field 1) | tables 718Ch, 7858h (field 2) |
|---|---|---|
| up to 15 / 16 | constant 43 FD 02 (black) | constant 43 FD 02 |
| 16 | record 0 with flags C0h: right half line | constant |
| 17 | record 1 | record 0 |
| 18..303 | stream: records 2..287 | stream: records 2..287 |
| 304 | constant 42 00 03 (black) | record 1 with flag 80h: left half line |

| NTSC count | table 5E90h (field 1) | table 616Fh (field 2) |
|---|---|---|
| 10 | record 0 | record 0 with flags C0h: right half line |
| 11 | stream starts: records 2..242 at 11..251 | record 1 |
| 12..252 | record 1 with flag 80h at 252: left half line | stream: records 2..242 |

The picture data agrees: exactly the flagged records have content in one half only.

## Placing it on the picture

- Field interleave: the one that gives the smoothest frame (mean difference between neighbouring
  rows).
- Vertical position: the flagged records on the standard's half lines, PAL 23 and 623, NTSC 283 and
  263. Every picture line then has a record.
- Result, picture lines top to bottom:
  - PAL field 1 (23..310): record 0 (right half), 1, 2..287. Field 2 (336..623): record 0, 2..287,
    record 1 (left half).
  - NTSC field 1 (21..263): record 0, 2..242, record 1 (left half). Field 2 (283..525): record 0
    (right half), 1, 2..242.
- The other half of a half line is blanked by the pattern board's GALs; it holds a mid-line
  sync-level pulse, so the converter blanks it too.
- The absolute line where counting starts is set by the sync generator board, which is not in the
  ROMs: not compared with a real PM5644's output (?).

## Compared with patterngen (2026-12-22)

[pavels/patterngen](https://github.com/pavels/patterngen) converts the same EPROMs. It had the half
lines right when ours were wrong: with records 0 and 1 swapped between the fields, our top two lines
were each half empty and flickered at 25 Hz on a TV. Now:
- NTSC: the same line order.
- PAL: the same half lines, but patterngen plays the full lines one line higher (24..309 = records
  2..287, 310 = record 1; field 2: 336..621 = records 2..287, 622 = record 288). Here they follow the
  control code: record 1 on 24, record 0 on 336, records 2..287 below them.

Horizontally both start the 720-sample window at ROM sample 136 (PAL) / 132 (NTSC). patterngen
blanks ROM samples 148..850 (PAL; its blanking signal is 4 clocks earlier than the data, from the
GAL pipeline), ours 146..848: about 2 samples apart at the picture edges.
