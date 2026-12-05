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
  chroma rows, the PAL 4-field sequence; NTSC 5E90h, 616Fh), copies records 0 and 1 to 33h..38h
  and points timer 1's stream at record 2.

Counts after the field interrupt (the first counted line = 1):

| PAL count | field 1 | field 2 |
|---|---|---|
| 1..16 | constant 43 FD 02 (black) | constant 43 FD 02; record 0 with flag C0h at 16 |
| 17 | record 0 | record 1 |
| 18..303 | stream: records 2..287 | stream: records 2..287 |
| 304 | record 1 with flag 80h | constant 42 00 03 (black) |

| NTSC count | field 1 | field 2 |
|---|---|---|
| 1..9 | constant 41 05 02 (blanking) | constant 41 05 02 |
| 10 | record 0 with flag C0h | record 0 |
| 11 | record 1 | stream starts: records 2..242 at 11..251 |
| 12..252 | stream: records 2..242 | record 1 with flag 80h at 252 |
| 253 | constant 42 00 03 | constants |

## Placing it on the picture

- Field interleave: the one that gives the smoothest frame (mean difference between
  neighbouring rows): PAL field 2's count-c line directly above field 1's count-c line; NTSC field 1's
  count-c line directly above field 2's count-(c - 1) line. (Simply adding 313 / 263 lines does not
  work: the counters do not see exactly one pulse per line during vertical sync.)
- Vertical position: the only placement where both flagged records fall just outside the
  picture and the black constants exactly on the half lines (PAL 23 and 623, NTSC 283 and 263).
- Result, picture lines top to bottom:
  - PAL field 1 (lines 23..310): black, record 0, records 2..287. Field 2 (336..623): record 1,
    records 2..287, black. Centred on the 576-row frame: grid rows 14..561, centre cross 287-288.
  - NTSC field 1 (lines 21..263): record 1, records 2..242, blanking level. Field 2 (283..525):
    blanking level, record 0, records 2..242. Grid rows 22..465 of 486, centre cross 243-244: half a
    line below the frame centre, as the original.
- The absolute line where counting starts is set by the sync generator board, which is not in the
  ROMs: not compared with a real PM5644's output (?).
