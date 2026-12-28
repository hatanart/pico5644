# pico5644

A small analogue TV test pattern generator: a Raspberry Pi Pico 2 (RP2350) feeding an Analog Devices
ADV7391 video encoder.

It plays the original **Philips PM5644** colour circle, decoded from real EPROM dumps, and the German
**FuBK** test card with anti-PAL, from original ProTeleVision pattern data, plus SMPTE bars and 14 more
service patterns. It also runs a full **teletext service** from a USB drive (Teefax, Spark, your own
pages), closed captions, WSS and CGMS-A, and a 1 kHz tone. Composite, S-video, YPbPr and RGB with CSYNC.

![The rev 1 board](docs/board.jpg)

*The rev 1 board as assembled by PCBWay: Pico 2, ADV7391 (U1), DIP switches for output and
standard, RCA jacks for video, C-SYNC and audio.*

> ✅ **Status:** works on the rev 1 PCB. All outputs, the patterns, teletext, audio, the USB drive and
> the settings are confirmed on hardware. Still open are only things that need equipment we do not
> have: closed captions on a decoder and TOP. See [Status](#status).

## Features

| | 625 lines (SW3 OFF) | 525 lines (SW3 ON) |
|---|---|---|
| Test cards | PM5644 (G00 data), FuBK 4:3 with anti-PAL | PM5644 (M00 data), SMPTE EG-1 bars |
| More patterns | crosshatch, dots, circles, colour bars, greyscale + PLUGE, colour fields, multiburst (with / without burst), overscan, window, non-interlaced 256-colour picture | same |
| Colour systems | PAL, PAL-N | NTSC, NTSC-J, NTSC-4.43, PAL-M, PAL-60 |
| Outputs | composite, S-video, YPbPr, RGB + CSYNC (DIP switches) | same |
| Data | teletext (carousel from `.tti` files, subpages, Fastext, TOP, packet 8/30), WSS | closed captions CC1, CGMS-A |
| Text in the cards | PM5644 boxes (8 + 12 characters), FuBK name box (13), Philips PM8503 font | PM5644 boxes |
| Audio | 1 kHz sine, mono, locked to the video clock | same |
| Snow | an old TV with no station: noise and hiss, for film and stage props (`snow=on`) | same |

The encoder oversamples 16 × and makes sync, burst and colour itself, so the analogue signal is cleaner
than a DAC-driven generator: real sine-shaped subcarrier on a scope.

## Using it

### Controls

| Control | Function |
|---|---|
| SW1 + SW2 | output: OFF/OFF composite, ON/OFF S-video, OFF/ON YPbPr, ON/ON RGB |
| SW3 | OFF 625 lines (PAL), ON 525 lines (NTSC); switches live (a few black frames) |
| SW4 | pattern at power-up: OFF PM5644, ON FuBK (625) / SMPTE bars (525); flipping it jumps there |
| BOOTSEL (on the Pico) | next pattern |
| Pico LED | on while the generator runs; blinks once (0.2 s off) when it has read a changed `SETTINGS.TXT`, also at power-up; blinks fast while the encoder does not answer on I²C (after 2 s the USB drive comes up anyway, `VERSION.TXT` saying so, and `BOOTSEL.TXT` still works); blinks slowly (about 1 Hz) in safe start, see [USB drive](#usb-drive) |

`output=`, `standard=` and `start_pattern=` in `SETTINGS.TXT` replace SW1/SW2, SW3 and SW4 (at power-up);
`off` leaves the switch in charge.

### Patterns

![The PM5644 card on a CRT](docs/crt.jpg)

*The PM5644 card (525 lines, NTSC) on a Panasonic CRT monitor, with the card text set to its defaults.*

![All patterns](docs/patterns.png)

*All patterns as rendered from the firmware's pattern data (ideal pictures, not photos of a TV). 2–16
look the same in 625 and 525; they differ in black level, PLUGE levels and multiburst frequencies.*

| # | Pattern |
|---|---|
| 0 | Philips PM5644 |
| 1 | 625: FuBK. 525: SMPTE EG-1 bars |
| 2 | Crosshatch, 16 × 12 square cells |
| 3 | Dots at the crosshatch crossings |
| 4 | Grey crosshatch with a large circle and four corner circles |
| 5 | Full-field colour bars 100/0/75/0 |
| 6 | 11 grey steps above PLUGE (PAL −2 % / +2 %, NTSC 3.5 / 11.5 IRE) and a white patch |
| 7–10 | White, red, green, blue fields |
| 11 | Black field |
| 12 | Multiburst (PAL 0.5, 1, 2, 4, 4.8, 5.8 MHz; NTSC 0.5, 1.25, 2, 3, 3.58, 4.1 MHz) |
| 13 | Overscan markers: picture edge, 5 % and 10 % safe areas, centre cross |
| 14 | White window, half width and height |
| 15 | Multiburst without colour burst |
| 16 | 256-colour picture, 320 pixels wide, **non-interlaced**: 288p in 312-line fields (about 50.1 Hz) / 240p in 261-line fields (about 60.3 Hz), the lengths at which the encoder shows it where esp32-fubk has it. The line timing changes on the fly; the TV re-locks |

Patterns 2–16 follow [esp32-fubk](https://github.com/hatanart/esp32-fubk), regenerated for 13.5 MHz.

**Snow** is not in the button's cycle: `snow=on` in [SETTINGS.TXT](#settingstxt) shows an old TV with
no station, whatever the pattern, until `snow=off`. Like a set with nothing to lock to, it is
non-interlaced (288p / 240p, as the picture page) and has no colour burst, so the TV's colour killer
keeps it black and white. The noise is Gaussian and smoothed along each line, so the grains are the
short horizontal streaks of real snow, and no two lines repeat. Hiss replaces the 1 kHz tone, at the
same `audio_level`. Sync stays clean, so every display locks to it. Teletext and WSS keep their own
settings: turn them off for a real "no station", as some TVs show the teletext station name.

### What you should see

Set up a CRT in this order: brightness and contrast first (patterns 6 and 11), then colour
(0, 1 and 5), then geometry, convergence and focus (2, 3 and 4). Let the set warm up for
15–30 minutes before fine adjustments. Scalers and flat screens usually have no knobs. For them,
the patterns show what the device does with the signal.

**0 – PM5644**
- The Philips colour circle. The grid and the black and white blocks around the edge show
  geometry and how much the TV crops; the circle must be round.
- Inside the circle, from the top: a black box (smearing or reflections show to its right), a row
  of black and white blocks, colour bars, a line with the centre cross, gratings from coarse to
  fine (sharpness), a greyscale, and a yellow / red strip at the bottom.
- The coloured bars at the left and right show colour at the picture edges.
- 625 lines is the pattern of the G00 unit (PAL-G), 525 lines that of the M00 unit.

**1 – FuBK (625 lines)**
- The big circle is round, and the grid squares are equal.
- The gratings in the middle (1, 2 and 3 MHz) look like even vertical lines, not grey. The finest
  one shows the set's sharpness.
- The colour bars at the top have clean edges and no colour fringes around the grey areas.
- **Anti-PAL boxes** (the two boxes at the lower right, next to the colour ramps): their colour
  flips from line to line, against the PAL scheme. A TV with a PAL delay line averages that away
  and shows them calm and nearly grey (grey on a Samsung plasma, almost grey on a Panasonic CRT).
  A simple PAL decoder without one, and many scalers, show strong colour or horizontal stripes.
  On component (YPbPr) there is no PAL decoding, so the stripes always show. None of this is a
  fault: it tells you which kind of decoder the device has.

**1 – SMPTE bars (525 lines)**
- Top: 75 % bars, in the order white, yellow, cyan, green, magenta, red, blue.
- Middle: a thin row of "castellations" with the bars in reverse order.
- Bottom: −I, white, +Q and black, then PLUGE at the bottom right.
- **Colour and tint:** if the set has a blue-only mode (or you look through a blue filter), adjust
  colour and tint until each blue bar matches the castellation just below it.

**6 – Greyscale and PLUGE**

```
 +----+----+----+----+----+----+----+----+----+----+----+
 | 0% |10% |20% |    ...                     |90% |100%|   11 grey steps
 |    |    |    |                            |    |    |
 +------+------+------+------+------+------+------------+
 |black | dark |black |bright|black |white |   black    |   PLUGE band
 |      | bar  |      | bar  |      |patch |            |
 +------+------+------+------+------+------+------------+
          PAL  -2 %     +2 %
          NTSC 3.5 IRE  11.5 IRE   (black is 7.5 IRE)
```

- **Brightness:** the dark bar is "blacker than black", the bright bar is just above black. Turn
  brightness up until you see both bars, then down until the **dark bar just disappears** into
  the black while the **bright bar stays faintly visible**. That is correct black level.
- **Contrast:** set it so the white patch and the 100 % step are bright but don't bloom (grow or
  go soft at the edges). All 11 grey steps should be distinct, including 0 % vs 10 % and 90 % vs
  100 %.
- **Greyscale tracking:** every step should be the same neutral grey. A coloured tint only in the
  dark steps points to the cut-off (bias) settings, and only in the bright steps to the drive
  (gain) settings.
- **On a scaler or flat screen:** most clip everything below black, so the dark bar never shows,
  which is normal. In NTSC many devices expect black at 0 IRE (Japan) instead of 7.5 IRE (USA).
  Then the black areas look dark grey and both bars show easily.
- **The PAL bars are faint on purpose:** ±2 % is 14 mV. The NTSC bars are twice as far from black
  (±4 IRE).

**2 – Crosshatch**
- All lines straight, and every cell the same size and square. Smaller cells at one side mean
  linearity is off.
- The centre cross (the middle vertical and horizontal line) sits in the middle of the tube.
- The outermost lines are the edge of the picture. On a CRT, they normally fall just outside the
  visible area (overscan).
- **Convergence:** the lines are pure white. Red, green or blue fringes beside a line mean the
  three beams don't meet there.

**3 – Dots**
- **Focus:** small, round, sharp dots, equally sharp in the centre and the corners.
- **Static convergence:** each dot is white in the centre of the screen, not three coloured dots
  side by side.

**4 – Circles**
- The large circle is round, not oval. If it is oval, the width or height is off.
- The four corner circles are round and all the same size; if not, linearity at the edges is off.

**5 – Colour bars 100/0/75/0**
- Order: white, yellow, cyan, green, magenta, red, blue, black.
- Turn colour down to zero: you should see an even staircase from bright to dark.
- In blue-only mode: cyan, magenta and blue look equally bright (white is brighter, because it is
  100 %). If they differ, adjust colour (saturation) and tint.

**7–10 – White, red, green and blue fields**
- **Purity:** each field is one even colour all over. Coloured blotches, usually near the corners,
  mean the tube needs degaussing or purity adjustment.
- **White:** the same neutral white everywhere, with no tint towards one side.

**11 – Black field**
- At correct brightness, the screen is black with no visible raster.
- Look for hum bars (slow-moving dark or light bands), retrace lines, and a glow at the edges.

**12 – Multiburst**
- Left: a white reference flag. Then six bursts of vertical stripes, from coarse to fine
  (PAL: 0.5, 1, 2, 4, 4.8, 5.8 MHz).
- **Sharpness:** with ideal bandwidth all bursts have the same contrast. The finer ones fade first.
  How far they stay visible shows the set's bandwidth.
- **Luma/chroma separation:** on composite, the bursts near the colour subcarrier (PAL 4 and
  4.8 MHz, NTSC 3 and 3.58 MHz) turn into colour patterns (cross-colour), more on simple
  decoders, less with a comb filter. Switching a scaler between its composite modes shows the
  difference clearly.

**13 – Overscan and safe areas**
- **White outline:** the edge of the active picture. A CRT normally hides it slightly.
- **75 % grey outline (5 % in):** "action safe". It should be visible on all four sides.
- **50 % grey outline (10 % in):** "title safe". It should always be well inside the screen.
- The small centre cross shows whether the picture is centred.

**14 – White window**
- The box keeps the same size and position when you switch to it from the black field. If the
  picture grows or breathes, the high-voltage regulation is weak.
- The edges are sharp. Smears or ghosts to the right of the box point to the video amplifier or
  to reflections in a long cable.

**15 – Multiburst without colour burst**
- The same picture as 12, but no line carries a colour burst. Most TVs then switch their colour
  decoder off and treat the signal as black and white; many also drop the notch filter at the
  colour subcarrier.
- Compare with 12: the fine bursts are often sharper here and show no colour patterns. That shows
  how much the set's luma/chroma separation costs in sharpness.

**16 – Non-interlaced 256-colour picture**
- Every field is the same, with whole lines only (312-line fields in 625, 261 in 525), so the two
  fields land on the same lines instead of between each other. Game consoles and home computers
  send this; a CRT shows it with visible gaps between the lines.
- Many digital displays and scalers handle it badly: they treat it as interlaced and flicker or
  "bob" by a line, take a while to lock, show it softer, or don't show it at all. Switching to it
  from the test card shows how quickly a display follows.
- The picture is `tools/picture.png` (any 4:3 image), 320 pixels wide like a home computer's. Fine
  colourful detail (palm leaves, waves) shows composite artifacts, more in 525 lines.
- If it sits too high or low on your display, `picture_v_shift_pal` / `picture_v_shift_ntsc` move it.


### USB drive

Plug the Pico's USB into a computer: a 3 MB drive called **PICO5644** appears while the picture keeps
running. No driver or software is needed; edit the files with any text editor.

| File | What it does |
|---|---|
| `CLOCK.TXT` | `YYYY-MM-DD HH:MM:SS`, local time. Sets the clock for the teletext header, packet 8/30 and captions. Only a newly saved time sets it; after power-off the clock counts from 00:00:00 |
| `SETTINGS.TXT` | the test card text and everything below; each option is explained in the file |
| `*.tti` | teletext pages in the drive's root (vbit2 / wxTED / edit.tf format) |
| `vbit.conf` | optional, as in vbit2: `header_template=`, `status_display=`, `initial_teletext_page=` (`PPP` or `PPP:SSSS` hex, the page TVs open first; default 100), `network_identification_code=` (4 hex digits, packet 8/30; default 0000). The template fills the 32 places of the header row, e.g. `header_template=TEEFAX   %%# %%a %d %%b` + Esc `C` (yellow) + `%H:%M:%S`. `%%#` page, `%%a` day, `%d` date, `%%b` month, `%H:%M:%S` clock. Without it: `PICO5644` |

The files are read about 1.5 s after the computer stops writing. A deleted `CLOCK.TXT` or `SETTINGS.TXT`
means defaults, and the file comes back at the next power-up. On Linux, run `sync` (or
eject) after copying. Set the clock from a shell:

```
date '+%Y-%m-%d %H:%M:%S' > /media/$USER/PICO5644/CLOCK.TXT && sync
```

The drive's layout is fixed: formatting it from the computer fails with a write error (delete the
files instead). A damaged boot sector is repaired at power-up; if the FAT is damaged too, the drive is
formatted and the default files come back. **Safe start:** if the firmware hangs twice in a row (the
watchdog restarts it after 8 s), it starts without reading `SETTINGS.TXT`, `CLOCK.TXT` or the `.tti`
files, and the LED blinks slowly. The drive works, so a file that caused it can be deleted or fixed;
the next change on the drive, or a power cycle, ends safe start.

### SETTINGS.TXT

Changes apply when the file is saved. A missing line, a misspelt name or an unknown value keeps the default.

| Setting | Values |
|---|---|
| `text_upper`, `text_lower`, `text_fubk` | text in the PM5644 upper box (8 characters), lower box (12) and FuBK name box (13), centred automatically; empty = empty box. Characters: `A-Z 0-9 ' % & ( ) + , - . :` and `Ä Ö Ü Ø Æ À Á Â É È Ê Î Ï Ô Û Ñ ß`. In FuBK a space in the middle place lets the centre line show through (`YLE TV1`) |
| `rgb_sync` | `on` / `off`: sync on R, G and B (for monitors that sync on green; SCART: use CSYNC) |
| `audio`, `audio_level` | `on` / `off`, 0–100 % |
| `teletext`, `captions` | `on` / `off` |
| `teletext_mode` | `serial` (default, as Ceefax: page after page through all magazines) or `parallel` (all magazines interleaved, each in proportion to its size) |
| `station` | name in teletext packet 8/30; many TVs show it as the channel name |
| `output` | `off` = SW1/SW2 decide; `composite`, `s-video`, `component`, `rgb` (or 0–3) |
| `standard` | `off` = SW3 decides (PAL / NTSC); 625 lines: `pal`, `pal-n`; 525 lines: `ntsc`, `ntsc-443`, `pal-m`, `pal-60`, `ntsc-j` (NTSC with black at 0 IRE, no 7.5 IRE setup, as in Japan). Switches live, like SW3 |
| `standard=all` | standards tour: the PM5644 card goes through PAL, PAL-N, NTSC, NTSC-J, NTSC-4.43, PAL-M and PAL-60; the upper box shows `625-50` / `525-60`, the lower one the colour system. BOOTSEL (instead of the next pattern) moves on, or `standard_cycle` |
| `standard_cycle` | seconds per standard in the tour, 1–3600; `0` = only with BOOTSEL |
| `start_pattern` | `off` = SW4 decides; 0–16 |
| `hide_pattern_pal`, `hide_pattern_ntsc` | patterns the BOOTSEL button skips in 625 / 525 lines, for example `3,5,7-10`; `none` (default) shows all. A hidden pattern chosen as the start pattern (SW4 or `start_pattern`) is still shown at power-up; the next press moves on |
| `wss` | 625 widescreen signalling: `off`, `4:3`, `14:9-letterbox`, `14:9-letterbox-top`, `16:9-letterbox`, `16:9-letterbox-top`, `>16:9-letterbox`, `14:9-full`, `16:9-full` |
| `wss_film`, `wss_colour_plus`, `wss_helper`, `wss_teletext_subtitles`, `wss_surround`, `wss_copyright`, `wss_copy_restricted` | WSS flags, `on` / `off` |
| `wss_open_subtitles` | `off`, `inside`, `outside` |
| `cgms`, `cgms_aspect` | 525 CGMS-A: `off`, `copy-free`, `copy-once`, `copy-no-more`, `copy-never`; `4:3` / `16:9` |
| `subcarrier_ppm`, `subcarrier_phase` | fine tuning: −500…500 ppm, degrees |
| `chroma_delay` | 0, 4 or 8 clocks |
| `h_shift` | moves the picture −16…16 samples (steps of 2, + = right) |
| `picture_v_shift_pal`, `picture_v_shift_ntsc` | picture page only: moves it −8…8 lines (+ = down), separately for 625 and 525 lines; default 0 |
| `picture_field_lines_pal`, `picture_field_lines_ntsc` | picture page only: field length, PAL 310–316 (default 312), NTSC 258–266 (default 261) |
| `hsync_polarity`, `vsync_polarity`, `csync_ttl_polarity` | `negative` (low = sync) / `positive` for the 3.3 V sync outputs on GP26–GP28 |
| `output_gain` | output level trim, −7.5…+7.5 % (all outputs) |
| `component_levels`, `component_setup` | YPbPr colour difference levels `700` (EBU/SMPTE), `betacam` (1000 mV), `mii` (648 mV); 7.5 IRE setup on Y (YPbPr) and on RGB `on` / `off` (default; the encoder's own RGB setup in NTSC is taken off, see [Analogue parts](#analogue-parts)) |
| `snow` | `on` / `off` (default): an old TV with no station, noise and hiss instead of the pattern and the tone (see [Patterns](#patterns)). While on, the BOOTSEL button and SW4 change nothing |
| `adv_regs` | expert: ADV7391 register overrides, comma separated: `reg=value` sets, `reg\|bits` sets bits, `reg&mask` keeps only the mask's bits. Examples: `0x84\|0x40` the encoder's own colour bars, `0x84\|0x10` chroma off (black and white), `0x84\|0x20` burst off, `0x89\|0x01` undershoot limiter at −11 IRE. They stay in force through DIP changes and pattern switches; see the ADV7391 datasheet and leave reserved bits alone |

### Teletext

![Teletext on a Samsung plasma](docs/teletext.jpg)

*Teefax page 150 from the USB drive on a Samsung plasma TV, with the PICO5644 header and clock.*

- Copy `.tti` files to the drive's root, for example Teefax (~400 pages,
  2.7 MB, fits) or [Spark](https://github.com/spark-teletext/spark-teletext). Without any, a
  built-in test page (P100, TEST25) is sent.
- Pages are sent **straight from the files**: save one page and it is on air within about 2 s, while the
  others keep going. While the computer writes, only empty xFF headers go out, so TVs keep the last
  complete page.
- Supported: subpages (`PN`, rotation by `CT` seconds or cycles), Fastext links (`FL` → packet X/27/0,
  sent right after the header), enhancement packets (`OL,26/27/28`), hex page numbers, page status (`PS`).
- Serial mode by default, as Ceefax: pages go out one after another through all magazines, so a TV searching
  for a page shows the counter running through every page number and its clock never stalls.
  `teletext_mode=parallel` interleaves the magazines instead (each magazine's counter keeps rolling).
- Also sent: the header with page number, date and clock (`vbit.conf` template supported), packet 8/30 (initial page, date, time,
  station name) once a second, and TOP tables (BTT 1F0, AIT 1F2 with titles from `DE` lines).
- Bandwidth: 16 lines per field (800 packets/s, 288p: 12 lines). Teefax cycles in about 12 s.
- Limits: 2048 pages, 128 subpages per file, files in the root only.

Note: some TVs start teletext in List mode (an "L" on screen), where the coloured buttons go to the
TV's own page list. Switch the TV to FLOF (Fastext) mode; on an older Samsung plasma it is under the
SOURCE button while teletext is on.

## Hardware

**Order it:** the board is shared on PCBWay as
[pico5644: PM5644 / FuBK test pattern generator for analogue TVs](https://www.pcbway.com/project/shareproject/pico5644_PM5644_FuBK_test_pattern_generator_for_analogue_TVs_2e198cc2.html),
with the gerbers, BOM and placement files for PCB + assembly (rev 1, as tested). Flash the firmware
yourself afterwards (see [Building](#building)).

The KiCad project (schematic, PCB, production files) is in `hardware/`. It needs **KiCad 10**; older
versions cannot open the files. The schematic as a PDF: [hardware/pico5644-schematic.pdf](hardware/pico5644-schematic.pdf).

The RCA jacks J1–J5 are RCJ-01x: the same jack in different colours (rev 1 used yellow RCJ-014,
LCSC C4991844). Order whichever colour is in stock.

The ADV7391 (LCSC C662283) is marked "Not Recommended for New Designs" by Analog Devices: still in
production, but there is no drop-in successor, so stock may get thinner over the years.

### Pinout (Pico 2)

| Pico pin | GPIO | Signal | Connects to |
|---|---|---|---|
| 1, 2, 4, 5, 6, 7, 9, 10 | GP0–GP7 | pixel data P0–P7 | ADV7391 P0–P7 |
| 11 | GP8 | 27 MHz clock | ADV7391 CLKIN (33 Ω series) |
| 12 | GP9 | teletext data | ADV7391 VSYNC |
| 14 | GP10 | teletext request (input) | ADV7391 SFL |
| 15 | GP11 | CSYNC, low = sync | 680 Ω → SCART pin 20 |
| 16 | GP12 | audio, mono (PWM) | RC filter → jack |
| 17 | GP13 | free | not connected |
| 19, 20 | GP14, GP15 | I²C SDA, SCL | ADV7391, 4.7 kΩ pull-ups |
| 21 | GP16 | reset (active low) | ADV7391 RESET |
| 22, 24, 25, 26 | GP17–GP20 | DIP switches 1–4 | switch to GND (internal pull-ups) |
| 27 | GP21 | HSYNC (spare, not driven) | ADV7391 HSYNC |
| 31 | GP26 | HSYNC, 3.3 V (one 4.7 µs pulse per line) | VGA pin 13 via 47–100 Ω |
| 32 | GP27 | VSYNC, 3.3 V (low over the field sync) | VGA pin 14 via 47–100 Ω |
| 34 | GP28 | composite sync, 3.3 V TTL level | VGA pin 13 (composite-sync monitors) or other TTL sync inputs |

ADV7391: ALSB to GND (I²C 0x2A, the firmware also tries 0x2B). VDD and PVDD 1.8 V, VAA and VDD_IO 3.3 V,
RSET 510 Ω (full drive into 37.5 Ω: 75 Ω at the DAC and 75 Ω in the TV).

| Output mode | J1 (DAC 1) | J2 (DAC 2) | J3 (DAC 3) |
|---|---|---|---|
| Composite | CVBS | | |
| S-video | | Y | C |
| YPbPr | Y | Pb | Pr |
| RGB | G | B | R |

RGB carries no sync unless `rgb_sync=on`: use CSYNC on J4 (SCART level), or the 3.3 V syncs on
GP26–GP28 for VGA-connector monitors that take 15 kHz (for example monitors patched with
[rtd-15khz-patch](https://github.com/hatanart/rtd-15khz-patch)): R, G, B to VGA pins 1, 2, 3, and either
HSYNC + VSYNC to pins 13 + 14 or composite sync to pin 13. All sync outputs share one table, so they stay
locked to each other and are delayed by `CSYNC_DELAY` to match the RGB. SCART RGB also needs pin 16 (RGB select,
1–3 V) and pin 8 (AV switching).

**JAMMA arcade monitors (not tested):** an arcade cabinet's monitor is a 15 kHz RGB monitor with
composite sync, so it should work, from what we know of these monitors:

- **Levels:** our RGB is 0.7 V into 75 Ω. Arcade monitor inputs are usually high impedance (a few kΩ),
  where it becomes about 1.4 V, while JAMMA game boards often drive them with 3–5 V. Expect a darker
  picture: turn up the chassis contrast / RGB gain pots, or use the monitor's 0.7 V input setting if it
  has one. `output_gain` (±7.5 %) can't make up the difference; if the pots don't reach, put an RGB
  video amplifier in between. Game consoles on arcade monitors are in the same situation.
- **Sync:** negative composite sync at TTL level from **GP28** (`csync_ttl_polarity=negative`, the
  default), with `rgb_sync=off`. The C-SYNC jack (680 Ω, SCART level) may be too weak for an arcade sync
  input.
- **Wiring:** R, G, B, sync and video ground only; the usual JAMMA pins are red 12, blue 13 and video
  ground 14 (parts side), green L and sync M (solder side), but check the cabinet's harness. Power the
  board from USB and leave the JAMMA +5 V / +12 V unconnected.
- **Safety:** many arcade monitor chassis are live to mains. Make sure the cabinet's isolation
  transformer is in place, since the board's ground is joined to the USB supply.
- **Timing:** both 15.6–15.7 kHz standards suit an arcade monitor; 50 Hz may need a small vertical
  hold or height adjustment. The picture page (16) is 240p at about 60 Hz, what arcade boards send.

### Analogue parts

- **Audio (mono):** GP12 → 2.2 kΩ → 10 nF to GND → 2.2 kΩ → 10 nF to GND → 10 µF → jack, 10 kΩ
  to GND at the jack.
- **CSYNC:** 680 Ω in series into the TV's 75 Ω gives about 0.3 V.
- **Grounding:** output jacks on the analogue ground; keep the 27 MHz bus away from the DAC outputs.
- **Heat:** measured with a thermal camera in a 23 °C room while driving component video (all three DAC
  outputs loaded): the ADV7391 and the 1.8 V regulator U2 (5 V → 1.8 V) at about 59 °C, nothing hotter.
  The ADV7391's exposed pad is soldered to analogue ground with 4 vias to the back-side ground pour.
  Within ratings (junction max 150 °C); leave some ventilation in a closed case. Rev 2 idea: feed U2 from 3.3 V to halve its heat.
- **ESD:** the three video DAC outputs go straight from the ADV7391 to the jacks (only the 75 Ω to ground at
  the pin), so they rely on the encoder's internal ESD diodes; RCA plugs often touch the centre pin before the
  shield. Touch the shell first when plugging in. Rev 2 idea: a low-capacitance ESD diode array (< 1 pF per
  line) from each video line to analogue ground at the jacks. C-SYNC (680 Ω) and audio (2.2 kΩ) are
  already behind resistors.
- **Encoder calibration** (scoped 2026-12-22, two units alike within 0.1 %): the ADV7391's colour
  difference outputs come out low, Cb about 3.5 % and Cr 2.3 % (composite and S-video against the
  burst, YPbPr against Y), so the firmware scales Cb × 1.031 and Cr × 1.023 (0x9E = 0x84, 0x9F = 0x83).
  Its RGB is right in colour, but in NTSC it carries a 7.5 % setup (black 52 mV above blanking, white
  unchanged, whatever the pedestal bits say, with or without `rgb_sync`); with `component_setup=off` the firmware takes it off with
  the encoder's Y/colour scale (× 1.078) and brightness (−8.4 IRE) controls. Black then sits within
  4 mV of blanking and the 75 % bars within 1–2 %. In PAL its RGB has no setup (black on blanking,
  700 mV, with and without `rgb_sync`), so nothing is corrected. `adv_regs` overrides all of this.
- **Shorts:** the DAC outputs are current sources; the datasheet allows a short of an analogue output to any
  supply or ground for an indefinite time. A shorted or faulty cable just loses the picture. Only a voltage
  driven into the outputs from outside (beyond −0.3 V … 3.3 V) is outside the ratings.

## How it differs from the real generators

Good enough for adjusting and checking TVs, monitors and scalers, but not a calibrated reference
generator. The main differences:

### All patterns

| | Real generator (PM5644, PT8631) | pico5644 |
|---|---|---|
| Frequency accuracy | Oven or TCXO reference, genlock input | The Pico 2's 12 MHz crystal (tens of ppm). Line rate and subcarrier are locked to it and exact in ratio; the absolute subcarrier can be trimmed with `subcarrier_ppm` against a counter. No genlock input. |
| Encoder | Own composite or component encoder, calibrated | ADV7391: 10-bit DACs, 16 × oversampling, sync, burst and colour made by the encoder |
| Level accuracy | Calibrated, better than 1 % | Set by RSET (1 %) and the encoder's internal reference; not measured against a reference. `output_gain` trims it |
| Output impedance | 75 Ω, return loss > 36 dB | 75 Ω at the DAC (double terminated); return loss not measured |
| Outputs | One per version: composite, GBR or YCbCr | Composite, S-video, YPbPr and RGB from the same board (DIP switches); C-SYNC on its own jack |
| Vertical blanking | VITS, sometimes teletext | Teletext service, WSS, CGMS-A, closed captions. No VITS, VPS |
| Audio | 1 kHz, 0 dBm / 600 Ω balanced (XLR) | 1 kHz from a PWM pin, filtered, unbalanced (RCA) |
| SC-H phase | Defined | Set by the encoder; adjustable with `subcarrier_phase`, the absolute value is not measured |

### PM5644

- **Data:** the pattern EPROMs of the PM5644G00 (PAL) and PM5644M00 (NTSC) units are 13.5 MHz 4:2:2,
  720 samples per line, the encoder's own format: used as stored, without resampling. One change:
  the EPROMs store the chroma 2 (PAL) / 3 (NTSC) samples ahead of the luma, to make up for the
  PM5644's own analog chroma filters; the ADV7391 has no such delay, so the converter delays the
  chroma by that much (otherwise it came out 150 / 230 ns early, with bumps on RGB at colour edges).
  Luma is 10-bit, as on the original: a fifth EPROM holds the 2 low bits of every sample.
- **Anti-PAL borders (PAL):** the castellations in the left and right borders carry chroma that
  flips from line to line against the PAL scheme (V on the left, U on the right), so a delay-line TV
  shows them grey. The PM5644 plays two frames for this (fields 1-4), the second with the line
  variants swapped, so the signal repeats every frame although the PAL switch flips from frame to
  frame (625 lines). Played here the same way.
- **Line order** from the card's own control code ([docs/pm5644-line-timing.md](docs/pm5644-line-timing.md)):
  all lines of both fields, with the half lines at the top and bottom (PAL 23 / 623, NTSC 283 / 263). Not compared with a real unit's
  output (see [Status](#status)).
- **Only the stored pattern:** the colour circle from the EPROMs, none of the generator's other
  functions (no clock, no genlock, no remote control).
- **Text:** the boxes take text in the PM8503 font, like a PM5644 with the text option, but the
  position inside the boxes was chosen here (capitals centred, room for accents), not copied from
  a real unit.
- **Gratings:** the finest ones lie near the colour subcarrier and turn into colour patterns on
  composite, as with a real PM5644.

### FuBK (625 lines)

- **Data:** the PT8631's 13.5 MHz 4:2:2 samples (702 per line), used as stored. Its two frames give
  the anti-PAL boxes (grey on PAL delay-line TVs, checked).
- **Date and time boxes removed:** filled from the plain variant of the card. The name box takes
  your own text, in the PM8503 font rather than the PT8631's own; no clock.

### SMPTE bars (525 lines)

- **Bars:** EG-1 layout at 75 % with 7.5 IRE setup, drawn here (from esp32-fubk) at 13.5 MHz. Line
  and subcarrier timing come from the encoder's NTSC mode. This is SMPTE EG-1 (SD analogue), not
  the HD bars of SMPTE RP 219.

### Picture page (16)

- Non-interlaced with 312 / 261-line fields: not a broadcast standard, but what game consoles and
  home computers send.

## How it works

- The RP2350 runs at 135 MHz (5 × 27 MHz). A PIO state machine sends 8-bit ITU-R BT.656 (Cb Y Cr Y with
  EAV/SAV codes) at 27 MHz; the ADV7391 runs in slave mode 0 and takes its timing from EAV/SAV.
- Lines are built one at a time into two DMA ping-pong buffers by an interrupt that runs **entirely from
  RAM**: patterns are copied from flash into a 405 KB SRAM pool when selected, so flash can be written
  (USB drive) while the video runs.
- Patterns are stored compactly: unique 48-byte blocks (24 samples), unique rows of 30 block numbers and
  a row map per frame line. The picture is stored as 256-colour pixels and expanded when selected.
- CSYNC (PIO + DMA run-length table), teletext (PIO in the encoder's bit-request mode, DMA ring refilled
  once per frame) and audio (PWM + DMA) need no CPU time.
- The USB drive is a FAT16 disk in flash (TinyUSB mass storage). Free space is erased at power-up and the
  FAT / directory blocks are cached in RAM during copies, so copying causes very few flash erases.

### Flash layout (4 MB)

| Offset | Size | Contents |
|---|---|---|
| 0x000000 | < 768 KB | firmware (about 680 KB) |
| 0x0C0000 | 2 × 64 KB | teletext index (two copies, the new one is written while the old one is on air) |
| 0x0E0000 | 3.125 MB | USB drive (FAT16, 2048 root entries) |

## Building

You need the Pico SDK (2.x) and an ARM GCC toolchain.

```
export PICO_SDK_PATH=/path/to/pico-sdk
cmake -S . -B build -G "Unix Makefiles"      # or -G Ninja
cmake --build build -j
```

Copy `build/pico5644.uf2` to the Pico 2 in BOOTSEL mode (hold BOOTSEL while plugging in USB). A
prebuilt `.uf2` will come with each release on the GitHub Releases page, starting when the board has its own
USB ID (see [USB ID](#usb-id)); until then, build it as above. Flashing new firmware keeps the drive's files.

Without reaching the button: copy a file named `BOOTSEL.TXT` containing the word `BOOTSEL` (in capitals) to the
PICO5644 drive and the Pico restarts in BOOTSEL mode: its RP2350 drive appears and takes the
`.uf2`. The Pico deletes `BOOTSEL.TXT` itself before it restarts.
`VERSION.TXT` on the drive shows the firmware version, the source it was built from and the build
date, e.g. `pico5644 firmware 0.99 (v0.99), built 2026-12-22`, and the encoder: its I²C address and
revision code, or that it does not answer. The firmware writes it at power-up. The
version is set in one place, `CMakeLists.txt`; the source is `git describe` of the checkout (a tag, or
a commit as `v0.99-3-g1a2b3c4`), with `-dirty` for uncommitted changes (`tools/version.cmake`).

Build-time settings in `src/main.c`: `CSYNC_DELAY` (CSYNC timing in 37 ns steps; default 82, scoped on rev 1; the datasheet
pipeline delay for RGB / component is 84),
`TTX_REQ_INVERT`, `AUDIO_LEVEL` (default level).

### Generated data

All data headers are in `src/`; the scripts in `tools/` (Python 3 with numpy, scipy, Pillow) make them:

| Script | Makes | From |
|---|---|---|
| `make_pattern.py` | `pattern_data.h` | PM5644 EPROM dumps ([PTV_Preservation](https://github.com/inaxeon/PTV_Preservation)) |
| `make_fubk.py` | `fubk_data.h` | PT8631 FuBK data ([KarstenHervoeHansen/PTV](https://github.com/KarstenHervoeHansen/PTV)), `tools/fubk_src/` |
| `make_blocks.py` | `card_blocks.h` | `pattern_data.h`, `fubk_data.h`: the block format the firmware uses |
| `make_text.py` | `text_data.h` | PM8503 font (`tools/pm8503_charset.png`) and the text box positions measured in the card data |
| `make_extra.py` | `extra_patterns.h` | patterns 2–15 |
| `make_picture.py` | `picture_data.h` | `tools/picture.png` |
| `make_ttx_pages.py` | `ttx_pages.h` | the built-in teletext page (`tools/TEST25`); also converts a `.tti` folder for checking |
| `render_pattern.py` | `docs/patterns.png` | the headers above, as the firmware builds the lines (card text included) |

```
python3 tools/make_blocks.py src src/card_blocks.h
python3 tools/make_text.py src src/text_data.h
python3 tools/make_extra.py src/extra_patterns.h
python3 tools/make_picture.py tools/picture.png src/picture_data.h
python3 tools/make_ttx_pages.py src/ttx_pages.h tools/TEST25
python3 tools/render_pattern.py src docs/patterns.png
```

## Status

Confirmed on the rev 1 PCB:

- ✅ encoder at 0x2A with the datasheet-checked register values; PM5644 PAL/NTSC, FuBK, SMPTE bars
- ✅ field order (625: field 1 on top, 525: field 2 on top)
- ✅ text in the PM5644 and FuBK boxes
- ✅ extra patterns and the non-interlaced picture
- ✅ teletext: built-in page, Spark and Teefax from the USB drive, header clock, subpages (on two different TVs)
- ✅ packet 8/30 (a Samsung TV shows the station name)
- ✅ Fastext (X/27/0): coloured buttons follow the page links, the Teefax Bamboozle quiz plays (two TVs)
- ✅ USB drive, `CLOCK.TXT`, copying while the video runs
- ✅ audio: 1 kHz, 1.14 V p-p at `audio_level=50` (scope, 10 kΩ at the jack; calculated 1.11 V); 100 kHz PWM ripple about 20 mV p-p
- ✅ composite, S-video, YPbPr and RGB outputs; `rgb_sync=on` puts sync on R, G and B (each one alone shows a picture on a composite input)
- ✅ live PAL / NTSC switch with SW3 (no restart, the USB drive stays connected)
- ✅ teletext serial mode (page counter runs up from 100, as on Ceefax)
- ✅ WSS on the scope: line 23 at 11.0 µs, run-in and start code as EN 300 294, b0 first, data ends at 38.4 µs; aspect `4:3` = b0..b3 0 0 0 1 and the film, surround and copyright flags in the right bits (the aspect codes were bit-reversed until 2026-12-21).
- ✅ WSS on a TV (2026-12-22, with the corrected codes and the PM5644's half line on line 23): a Samsung plasma zooms for `16:9-letterbox`, `16:9-letterbox-top` and `>16:9-letterbox`, and `off` takes it back to normal. `4:3`, `14:9-full` and `16:9-full` look about the same as `off` there; the 14:9 letterbox codes were not tried
- ✅ standards tour (`standard=all`); on a Samsung plasma NTSC, NTSC-J, NTSC-4.43, PAL-M and PAL-60 all show colour
- ✅ PAL-N colour (corrected 2026-12-23): burst swings ±90° from line to line and the hues match our PAL within about 3° on the scope, subcarrier 229.2516 cycles per line; a Samsung plasma shows it. Before, the encoder's own PAL N setting was used, whose burst does not swing. A RetroScaler shows coloured stripes, before and after
- ✅ `adv_regs` overrides (`0x84|0x40` shows the encoder's own colour bars)
- ✅ CSYNC timing: within 15 ns of the RGB sync in PAL and NTSC (`CSYNC_DELAY` 82, scoped)
- ✅ switching to / from the non-interlaced picture page without a restart (the TV or scaler takes a few seconds to resync, as with any mode change)
- ✅ picture page placement: in 312 / 261-line fields it sits where esp32-fubk has it (313 / 262 lines put it lower; NTSC repeated its last line); teletext on the picture page
- ✅ `subcarrier_ppm` (far enough off, the TV loses colour), `chroma_delay`, `h_shift`; `subcarrier_phase` moves the burst phase on the scope (PAL and NTSC; a TV only re-locks with a brief flash, as expected)
- ✅ RGB with our own CSYNC (C-SYNC jack, `rgb_sync=off`): same position as composite, also on the non-interlaced picture page
- ✅ PM5644 cards placed as the card's own control code plays them (PAL centred, NTSC half a line low): checked on a TV; the half lines were corrected 2026-12-22: PAL 23 and 623 and NTSC 263 checked on the scope, NTSC 283 not (CGMS-A is on that line)
- ✅ `hide_pattern_pal` / `hide_pattern_ntsc`: BOOTSEL skips the listed patterns per standard; a hidden start pattern (SW4) still shows
- ✅ blacker than black (corrected 2026-12-28): the PM5644's dark box below the centre cross (−35 mV) and the lower PLUGE steps are on the output, in PAL and NTSC. Before, the encoder's active video edge control clipped everything below black
- ✅ composite signal in all seven colour systems, WSS, CGMS-A, captions, teletext through every switch and after drive writes, PLUGE and colour bars: checked by `tools/hwtest.py`, which captures the board's output with a scope
- ✅ FuBK anti-PAL boxes: grey on a Samsung plasma, almost grey on a Panasonic CRT (PAL delay line decoders); stripes on a scaler and on component, as expected
- ✅ `BOOTSEL.TXT` firmware update and `VERSION.TXT`; text edges without encoder ringing (scoped)
- ✅ snow (`snow=on`): picture on a TV, hiss on a lab amplifier; switching on and off while running
- ✅ USB serial number from the chip ID (`lsusb`: 16 hex digits, the same as the boot ROM's), the drive mounts as PICO5644
- ✅ closed caption waveform on the scope: line 21 of the odd field, clock run-in, start bit, bytes in register order 0x93 then 0x94, LSB first, 50 IRE. A decoder (CC-capable NTSC TV) has not shown the text yet
- ✅ colour levels on the scope (75 % bars, PAL and NTSC): composite chroma within 1 % after the calibration above (3–4 % low before), hue within 1.5°; YPbPr Pb and Pr within about 1 % of Y (4 % low before); RGB primaries within 1–2 %, black on blanking (NTSC: after the setup correction; PAL needs none: black within 10 mV, 687–707 mV to white, two boards). The second board measured the same as the first within 0.1 % (composite) and 1 % (RGB, YPbPr)
- ✅ PM5644 chroma timing on the scope: chroma 50 % points within 5 ns (PAL) / 25 ns (NTSC) of the luma at the bar edges (150 / 230 ns early before); the bump on RGB G at the yellow–cyan edge went from +127 mV to ringing within ±27 mV (unterminated)
- ✅ CGMS-A waveform on the scope: line 20 of the odd field at 11.2 µs, start cells 1 0, then C0..C19 at 2.235 µs, C0 first, about 70 IRE (68 against our white); aspect in C0, copy bits in C6..C7 (copy-once = 1 0, as IEC 61880 bits 7..8); the ADV's CRC (x⁶+x+1, preset 111111) checked by hand

Not yet verified on hardware (closed captions on a decoder, TOP and the comparison with an original PM5644 need equipment we do not have):

- ❓ TOP on a TV that supports it (tables checked with the zvbi decoder)
- ❓ rare thin line of missing colour while a big copy writes flash (much reduced by forcing the Pico 2's buck converter into PWM mode, GP23 high: a supply / clock effect)
- ❓ PM5644 position compared with a real generator's output. The line order is taken from the PM5644's own control
  code (an 8051 program in the control EPROM, which plays the line tables): the half lines and the blanking
  lines fall where that code puts them. PAL is centred on the frame and matches the manual's specifications (14 grid
  lines, circle 88 % of the picture height, centre cross lines in reverse field order); NTSC sits half a line low, as the
  original. Also not compared: anti-PAL phase (which of the two frames meets which PAL switch phase is
  not fixed here: the encoder's switch runs free from its reset)

## USB ID

The firmware uses the pid.codes **test** ID 1209:0001, which is for development only. A released version
needs its own ID: a PID from Raspberry Pi for RP2350 products
([raspberrypi/usb-pid](https://github.com/raspberrypi/usb-pid)) has been applied for, and the first
prebuilt release, 1.00, waits for it. Until then the version is 0.99, as source only. The ID is set in `src/drive.c`.

The USB serial number is the RP2350's chip ID from its OTP memory (16 hex digits), so every board
has its own and several can be plugged in at once.

## Credits and third-party data

Hardware: schematic and PCB by hatanart, drawn by hand in KiCad (the Pico pin assignment was worked out
with Claude). Firmware, tools and documentation: written with Claude Code (Anthropic), directed and tested
on the rev 1 hardware by hatanart.

- PM5644 EPROM dumps and schematics: Matt Millman, [PTV_Preservation](https://github.com/inaxeon/PTV_Preservation)
- FuBK pattern data (PT8631 / PT5230): [KarstenHervoeHansen/PTV](https://github.com/KarstenHervoeHansen/PTV)
- PM8503 character set: "Aliased character set of the PM8503" by Inaxeon, Wikimedia Commons (CC0)
- Extra patterns and the picture (AI-generated, CC0): [esp32-fubk](https://github.com/hatanart/esp32-fubk)
- Teletext test page TEST25: [mdfs.net](https://mdfs.net/System/Teletext/Samples/)
- Teletext formats: [vbit2](https://github.com/peterkvt80/vbit2) (`.tti`, `vbit.conf`); ETS 300 706; TOP layout as decoded by [zvbi](https://github.com/zapping-vbi/zvbi)
- ADV7391: Analog Devices ADV7390/ADV7391/ADV7392/ADV7393 datasheet, Rev. J
- The original test patterns are by Philips and ProTeleVision. Teletext page sets (Teefax, Spark) belong
  to their authors and are not part of this repository's firmware.

## Licence

- **Firmware and tools** (`src/`, `tools/`, `CMakeLists.txt`): [CC0 1.0](LICENSE), public domain dedication.
  Use, change and sell them freely, no attribution needed.
- **PCB** (`hardware/`): [CERN-OHL-P v2](hardware/LICENSE), permissive open hardware licence. Make, change
  and sell boards freely; keep the licence notice with the design files.
- **Not covered:** the third-party data listed above keeps its own terms, and the released firmware
  contains the Pico SDK (BSD-3-Clause) and TinyUSB (MIT). Their notices are in
  [THIRD_PARTY.md](THIRD_PARTY.md), which goes with every release.
