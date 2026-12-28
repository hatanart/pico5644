// PM5644 test pattern generator (PAL G00 / NTSC M00 data): Raspberry Pi Pico 2 -> ADV7391 (BT.656).
//
// Pins:
//   GP0..GP7  -> ADV7391 P0..P7        GP8  -> ADV7391 CLKIN (27 MHz)
//   GP14      -> SDA, GP15 -> SCL      GP16 -> ADV7391 RESET (active low)
//   GP17..GP20 <- DIP switches 1..4 (switch to GND = ON, internal pull-ups)
//   GP11      -> composite sync (CSYNC) for SCART RGB, 3.3 V logic, low = sync
//               (e.g. 680R in series into the TV's 75R gives ~0.3 V sync on SCART pin 20)
//   GP9       -> ADV7391 VSYNC  (teletext data, PAL only)
//   GP10      <- ADV7391 SFL    (teletext request, PAL only)
//   GP21      -- ADV7391 HSYNC  (spare, kept high-impedance; for future use)
//   GP12      -> audio (mono): 1 kHz sine as 100 kHz PWM, RC low-pass filter on the board
//
// DIP switches:
//   SW1,SW2: output  OFF,OFF = composite   ON,OFF = S-video   OFF,ON = component YPbPr   ON,ON = RGB
//   SW3: OFF = PAL (625), ON = NTSC (525)   -- switches live (a few black frames)
//   SW4: start pattern. OFF = PM5644, ON = PAL: FuBK 4:3 with anti-PAL (PT8631 data), NTSC: SMPTE bars.
//        Flipping it while running jumps to that pattern.
//   BOOTSEL button on the Pico: next pattern (the picture is black for a few frames while it loads).
//        2..15 = the esp32-fubk extra patterns (extra_patterns.h, made by tools/make_extra.py).
//
// Extras:
//   PAL:  teletext page P100 (TEST25 test page), header "TELETEXT TEST" + clock from power-on.
//   NTSC: closed captions CC1 (line 21) showing "NTSC TEST hh:mm:ss", pop-on, updated every second.
//
// ADV7391 register values are checked against the datasheet (Rev. J); see adv_init().

#include "pico/bootrom.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/i2c.h"
#include "hardware/clocks.h"
#include "hardware/pwm.h"
#include "hardware/watchdog.h"
#include "hardware/sync.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include <math.h>
#include "bt656.pio.h"
#include "ttx_pages.h"           // ttx_builtin: the built-in P100 (TEST25)
#include "ttx_blob.h"
#include "drive.h"
#include "ttxc.h"
#include "extra_patterns.h"
#include "card_blocks.h"         // PM5644 (PAL, NTSC) and FuBK in the same block format
#include "text_data.h"
#include "picture_data.h"

#define PIN_DATA0   0
#define PIN_CLK     8
#define PIN_SDA     14
#define PIN_SCL     15
#define PIN_RESET   16
#define PIN_DIP0    17
#define PIN_CSYNC   11
#define PIN_VGA_HSYNC 26        // GP26 HSYNC, GP27 VSYNC, GP28 CSYNC (3.3 V TTL), for VGA / 15 kHz monitors
#define PIN_TTX_DATA 9
#define PIN_TTX_REQ  10
#define PIN_HSYNC    21
#define PIN_AUDIO    12          // PWM slice 6 channel A (the PCB has one audio output; GP13 is free)
#define AUDIO_LEVEL  0.5f        // sine peak as a fraction of full scale (0.5 = about 1.65 V p-p before filter)
#define TTX_REQ_INVERT 0        // set to 1 if the ADV7391 request pulse turns out to be active low (0 verified on rev 1 PCB)
#define CSYNC_DELAY 82          // clocks (37 ns each): the ADV7391's pipeline delay for component / RGB
                                // outputs with 16x oversampling (datasheet: 84; CVBS / Y-C: 67), so CSYNC
                                // lines up with the RGB it goes with. Scoped on rev 1 (PAL, red with sync,
                                // 75 ohm): 85 put CSYNC's centre 125 ns late, steady over power cycles
#define ADV_ADDR_A  0x2A        // ADV7391 7-bit address, ALSB low (0x54 write, datasheet Table 16)
#define ADV_ADDR_B  0x2B        // ALSB high (0x56 write): only if the ALSB pin is not soldered to GND
#define PIN_LED     25          // Pico 2 on-board LED: on = running; blinks while the encoder does not answer
#define I2C_PORT    i2c1

typedef struct {
    int lines, line_bytes, blank_bytes;      // per frame / per line / horizontal blanking bytes
    int prog;                                // 1 = non-interlaced (312 / 261-line fields, picture page)
} std_t;

static std_t STD_PAL = { 625, 1728, 280, 0 };   // in RAM: read by the video IRQ
static std_t STD_NTSC = { 525, 1716, 268, 0 };

#define POOL_BYTES (288 * 1440)              // the largest pattern: the PAL picture, expanded
static std_t STD_PAL_P, STD_NTSC_P;         // non-interlaced: copies of STD_PAL / STD_NTSC, set in main()

static uint8_t pool[POOL_BYTES] __attribute__((aligned(4)));   // selected pattern, copied from flash at boot
// Block patterns (PM5644, FuBK, the extra patterns): 48-byte blocks, rows of 30 block numbers,
// and a map frame row -> row.
static bool use_blocks;
static const uint8_t *blk_ram;
static const uint16_t *tab_ram, *map_ram;
static int blk_rows, blk_frames;           // frame rows per frame (576 / 486), frames (FuBK: 2)
static bool burst_off;                     // pattern without colour burst (ADV7391 0x84 bit 5)
static int fubk_frame;                     // 0/1: the two anti-PAL frames alternate (FuBK, PAL PM5644)
static const std_t *S;
static bool is_ntsc;

static uint32_t linebuf[2][1728 / 4];
static int dma_ch[2];
static volatile int next_line[2];
static volatile bool show_bars;
static uint8_t bars_lines[3][1440] __attribute__((aligned(4)));      // colour bar line types, built at boot by make_bars()
static inline int bars_row(int idx, int f);
static volatile bool frame_flag;        // set once per frame by the video IRQ
static volatile bool blank_video;       // black picture (sync stays) while a pattern is loaded
#define PAT_PICTURE (2 + XP_N)          // the non-interlaced 256-colour picture (picture_data.h)
#define N_PATTERNS (3 + XP_N)           // 0 = PM5644, 1 = PAL: FuBK / NTSC: SMPTE bars, 2.. = extra_patterns.h
// Snow (SETTINGS.TXT snow=on, a movie-prop extra): no-signal noise, non-interlaced, no burst, hiss on the audio.
#define PAT_SNOW N_PATTERNS             // not in the BOOTSEL cycle: only through snow=on
#define SHOWN(p) (snow_cfg ? PAT_SNOW : (p))
static bool snow_cfg;                   // SETTINGS.TXT snow
static volatile bool snow_mode;         // snow on air (IRQ: noise lines, hiss)
static uint32_t snow_rng = 0x5644A5A5u;
#define AUDIO_WRAP  1350
#define AUDIO_STEPS 100
static uint32_t audio_tab[AUDIO_STEPS];
static volatile int hiss_gain;          // audio level x 584: hiss std = level x 1/4 of full scale
static int hiss_i;
#define PAT_MAGIC 0x50415455u           // watchdog scratch[0]: [1] = pattern, [2] = clock (s), [3] = check;
                                        // they survive a watchdog restart, not a power-off
static const uint8_t *pic_ram;          // picture rows (1440 bytes each) in the pool

// ---------- Composite sync (for SCART RGB) ----------
// Sync timing per line type, in 27 MHz clocks. 0H = start of line sync, measured from EAV.
// 625: 0H 12 samples (24 clocks) after EAV, hsync 4.7 us, equalising 2.35 us, broad = H/2 - 4.7 us.
// 525: 0H 16 samples (32 clocks) after EAV, hsync 4.7 us, equalising 2.3 us, broad = H/2 - 4.7 us. (?)
static uint32_t csync_tab[2700];
static uint32_t *csync_tab_ptr = csync_tab;
static int csync_n;

// Pulse in each half line: N = line sync, E = equalising, B = broad, '-' = none
static void line_pulses(int l, char *a, char *b) {
    *a = 'N'; *b = '-';
    if (S->prog) {   // non-interlaced: every field the same, whole lines only
        // The encoder's own sync in this mode sits one line off our line numbers (found on hardware
        // 2026-12-05: 312 / 261-line fields with the picture on PAL 24..311 / NTSC 21..260 match
        // esp32-fubk's 313 / 262-line fields with the picture on 23..310 / 22..261). This table
        // keeps esp32-fubk's sync-to-picture spacing: its line n is our n + 1 (PAL) / n - 1 (NTSC).
        // With picture_field_lines_* / picture_v_shift_* set, it is not moved along (?).
        if (!is_ntsc) {   // 312 lines: 1 eq, 2-3 broad, 4 broad + eq, 5-6 eq, 312 eq
            if (l == 2 || l == 3)                { *a = 'B'; *b = 'B'; }
            else if (l == 4)                     { *a = 'B'; *b = 'E'; }
            else if (l == 1 || l == 5 || l == 6 || l >= 312) { *a = 'E'; *b = 'E'; }
        } else {          // 261 lines: 1-2 / 6-8 / 261 eq, 3-5 broad
            if (l <= 2 || (l >= 6 && l <= 8) || l >= 261) { *a = 'E'; *b = 'E'; }
            else if (l <= 5)                     { *a = 'B'; *b = 'B'; }
        }
        return;
    }
    if (!is_ntsc) {
        if (l <= 2 || l == 314 || l == 315) { *a = 'B'; *b = 'B'; }
        else if (l == 3)                    { *a = 'B'; *b = 'E'; }
        else if (l <= 5 || l == 311 || l == 312 || l == 316 || l == 317 || l >= 624) { *a = 'E'; *b = 'E'; }
        else if (l == 313)                  { *a = 'E'; *b = 'B'; }
        else if (l == 318)                  { *a = 'E'; }
        else if (l == 623)                  { *b = 'E'; }
    } else {
        if (l <= 3 || (l >= 7 && l <= 9) || l == 264 || l == 265 || l == 270 || l == 271) { *a = 'E'; *b = 'E'; }
        else if (l <= 6 || l == 267 || l == 268) { *a = 'B'; *b = 'B'; }
        else if (l == 263)                  { *b = 'E'; }
        else if (l == 266)                  { *a = 'E'; *b = 'B'; }
        else if (l == 269)                  { *a = 'B'; *b = 'E'; }
        else if (l == 272)                  { *a = 'E'; }
    }
}

// One table for all sync outputs (see bt656.pio): per entry the levels of HSYNC (bit 0, GP26),
// VSYNC (bit 1, GP27), CSYNC TTL (bit 2, GP28) and CSYNC SCART (bit 3, GP11), 1 = no sync, and the
// length. Built per half line: CSYNC = the standard pulses (line_pulses), HSYNC = one 4.7 us pulse
// at every line start, VSYNC = low over the broad-pulse half lines. Everything is delayed by
// CSYNC_DELAY (the encoder's pipeline delay) relative to the video stream.
static int csync_put(int m, int lvl, uint32_t len) {      // append, merging equal levels
    if (m && (csync_tab[m - 1] & 15) == (uint32_t)lvl) {
        csync_tab[m - 1] += len << 4;
        return m;
    }
    csync_tab[m] = ((len - 2) << 4) | lvl;
    return m + 1;
}

static uint32_t tab_len(int i) { return (csync_tab[i] >> 4) + 2; }

static void tab_reverse(int a, int b) {                     // [a, b)
    for (b--; a < b; a++, b--) { uint32_t x = csync_tab[a]; csync_tab[a] = csync_tab[b]; csync_tab[b] = x; }
}

static void csync_build(void) {
    const int H = S->line_bytes, h0 = is_ntsc ? 32 : 24, half = H / 2;
    const uint32_t hs = 127, eq = is_ntsc ? 62 : 63, br = half - 127;
    const uint32_t F = (uint32_t)H * S->lines;
    int m = 0;
    for (int l = 1; l <= S->lines; l++) {                   // time from the start of line 1's sync
        char p[2]; line_pulses(l, &p[0], &p[1]);
        for (int k = 0; k < 2; k++) {
            uint32_t cl = p[k] == 'N' ? hs : p[k] == 'E' ? eq : p[k] == 'B' ? br : 0;
            uint32_t hl = k == 0 ? hs : 0;
            int v = p[k] == 'B' ? 0 : 2;
            uint32_t cut[4] = { 0, cl, hl, (uint32_t)half }, t = 0;
            for (int i = 1; i < 4; i++) for (int j = i; j > 0 && cut[j] < cut[j - 1]; j--) { uint32_t x = cut[j]; cut[j] = cut[j - 1]; cut[j - 1] = x; }
            for (int i = 1; i < 4; i++) {
                if (cut[i] <= t) continue;
                int lvl = (t < hl ? 0 : 1) | v | (t < cl ? 0 : 12);
                m = csync_put(m, lvl, cut[i] - t);
                t = cut[i];
            }
        }
    }
    // the stream starts h0 + CSYNC_DELAY ticks before that: rotate so the table starts there
    uint32_t P = (F - (h0 + CSYNC_DELAY) % F) % F, t = 0;
    int k = 0;
    while (k < m && t + tab_len(k) <= P) t += tab_len(k++);
    if (k < m && P > t) {                                   // split the entry at P
        uint32_t a = P - t, len = tab_len(k), lvl = csync_tab[k] & 15;
        if (a < 2) a = 2;
        if (len - a < 2) a = len - 2;
        for (int i = m; i > k + 1; i--) csync_tab[i] = csync_tab[i - 1];
        csync_tab[k] = ((a - 2) << 4) | lvl;
        csync_tab[k + 1] = ((len - a - 2) << 4) | lvl;
        m++; k++;
    }
    tab_reverse(0, k); tab_reverse(k, m); tab_reverse(0, m);   // rotate left by k
    csync_n = m;
}

static PIO v_pio;                             // video PIO: BT.656 (v_sm), CSYNC (v_sm2), VGA syncs (v_sm3)
static uint v_sm, v_sm2, v_sm3, v_off, v_off2, v_off3;
static int cs_ch[2], vs_ch[2];                // sync DMA: table, restart (CSYNC / VGA syncs)

static void csync_start(PIO pio, uint sm, int *ch) {
    int a = dma_claim_unused_channel(true), b = dma_claim_unused_channel(true);
    ch[0] = a; ch[1] = b;
    dma_channel_config c = dma_channel_get_default_config(a);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(pio, sm, true));
    channel_config_set_chain_to(&c, b);
    dma_channel_configure(a, &c, &pio->txf[sm], csync_tab, csync_n, false);
    // b restarts a at the top of the table after each frame
    dma_channel_config r = dma_channel_get_default_config(b);
    channel_config_set_transfer_data_size(&r, DMA_SIZE_32);
    channel_config_set_read_increment(&r, false);
    channel_config_set_write_increment(&r, false);
    dma_channel_configure(b, &r, &dma_hw->ch[a].al3_read_addr_trig, &csync_tab_ptr, 1, false);
    dma_channel_start(a);
}

// ---------- BT.656 line building ----------

// ---------- Text in the test cards (PM8503 font, as esp32-fubk) ----------
// Box 0 / 1: PM5644 upper (8) / lower (12) places; box 2: FuBK name box (13, PAL only).
// Each line is centred in its box. A space draws nothing (FuBK: the centre line shows through
// it); any other character draws its whole 18 x 36 cell, white dots on black.
#define TXT_MAX 13
static uint16_t txt_font_ram[TXT_NGLYPH][18];        // RAM copies: used in the video IRQ
static txt_box_t txt_box_ram[3];
static uint8_t txt_glyph[3][TXT_MAX], txt_len[3];
static int16_t txt_x0[3];
static volatile int txt_set;                          // 0 = none, 1 = PM5644 boxes, 2 = FuBK box

// Set text line k (0..2) from a string of the font's characters (upper case; others = space).
// Leading and trailing spaces are dropped, then the line is centred.
static void text_set_line(int k, const char *s) {
    uint8_t g[TXT_MAX * 2]; int n = 0;
    while (*s && n < (int)sizeof g) {                    // UTF-8 -> glyph
        uint32_t c = (uint8_t)*s++;
        if (c >= 0xC0 && (*s & 0xC0) == 0x80) c = (c & 0x1F) << 6 | (*s++ & 0x3F);
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c >= 0xE0 && c <= 0xFE && c != 0xF7) c -= 32;  // a-grave .. thorn -> capitals
        int gi = 0;
        for (int i = 1; i < TXT_NGLYPH; i++) if (txt_chars[i] == c) { gi = i; break; }
        g[n++] = gi;
    }
    int a = 0; while (a < n && !g[a]) a++;
    while (n > a && !g[n - 1]) n--;
    int len = n - a, max = txt_box_ram[k].n;
    if (len > max) len = max;
    for (int i = 0; i < len; i++) txt_glyph[k][i] = g[a + i];
    txt_x0[k] = (txt_box_ram[k].xc2 - 18 * len) / 2;
    txt_len[k] = len;
}

static void text_init(void) {
    memcpy(txt_font_ram, txt_font, sizeof txt_font);
    const txt_box_t *bx = is_ntsc ? txt_box_ntsc : txt_box_pal;
    for (int k = 0; k < (is_ntsc ? 2 : 3); k++) txt_box_ram[k] = bx[k];
    text_set_line(0, "PICO5644");
    text_set_line(1, "TEST PATTERN");
    if (!is_ntsc) text_set_line(2, "PICO 5644");
}

// Draw the text on active line a (720 samples, Cb Y Cr Y), frame row y.
static void __not_in_flash_func(draw_text)(uint8_t *a, int y) {
    int k0 = txt_set == 2 ? 2 : 0, k1 = txt_set == 2 ? 3 : 2;
    for (int k = k0; k < k1; k++) {
        const txt_box_t *b = &txt_box_ram[k];
        int dy = y - b->top;
        if (y < b->ylo || y > b->yhi || dy < 0 || dy >= 36) continue;
        int x = txt_x0[k];
        for (int c = 0; c < txt_len[k]; c++, x += 18) {
            int g = txt_glyph[k][c];
            if (!g) continue;                                   // space: leave the card as it is
            // Each dot is 2 samples; the edges get a [1 2 1] / 4 ramp (about 200 ns, as the PM5644's
            // own 225 ns edges): hard 1-sample steps made the encoder's luma filter ring at ~6 MHz,
            // 12-14 % before and after every edge (scoped 2026-12-05).
            // Levels 16, 71, 126, 180, 235 computed, not from a table: a const table would sit in
            // flash, and this IRQ must not read flash (it runs while the drive writes to flash).
            uint32_t bits = txt_font_ram[g][dy >> 1];
            int prev = 0, cur = (bits >> 8) & 1;
            for (int i = 0; i < 18; i++) {
                int next = i < 17 ? (bits >> (8 - ((i + 1) >> 1))) & 1 : 0;
                a[2 * (x + i) + 1] = (uint8_t)(16 + ((219 * (prev + 2 * cur + next) + 2) >> 2));
                prev = cur; cur = next;
            }
            for (int s = x & ~1; s < x + 18; s += 2) { a[2 * s] = 128; a[2 * s + 2] = 128; }   // no colour
        }
    }
}

// BOOTSEL.TXT with the word BOOTSEL (in capitals) in it, copied to the drive: delete it and restart in
// the UF2 boot mode, as if BOOTSEL were held at power-up (firmware update without opening the case).
// Without the word the file is left alone, so a stray or empty file does nothing.
static bool bootsel_file(drive_file_t *f) {
    char buf[64];
    if (!drive_find("BOOTSEL.TXT", f)) return false;
    int n = drive_read(f, buf, sizeof buf - 1);
    if (n < 0) return false;
    buf[n] = 0;
    return strstr(buf, "BOOTSEL") != NULL;
}

static void check_bootsel_file(void) {
    drive_file_t f;
    if (!bootsel_file(&f)) return;
    drive_delete(&f);
    reset_usb_boot(0, 0);
}

// Picture page settings (SETTINGS.TXT picture_v_shift_pal / _ntsc, picture_field_lines_pal / _ntsc): where the
// encoder puts the non-interlaced picture against its own vertical sync is not in the datasheet (?).
static volatile int pic_vshift_pal, pic_vshift_ntsc;   // lines, + = later (lower); 0 = PAL 24 / NTSC 21
static int pic_lines_pal = 312, pic_lines_ntsc = 261;   // non-interlaced field length

static inline uint8_t xy(int f, int v, int h) {
    return 0x80 | f << 6 | v << 5 | h << 4 |
           (v ^ h) << 3 | (f ^ h) << 2 | (f ^ v) << 1 | (f ^ v ^ h);
}

// Returns F, V and the table record index (-1 = blank line). Line numbers start at 1.
//   625 (BT.656): F=0 lines 1..312, F=1 313..625; active 23..310 and 336..623 (288 each).
//   525 (BT.656): F=1 lines 1..3 and 266..525, F=0 4..265; V=0 on 20..263 and 283..525.
//                 The 243 records go on 21..263 and 283..525; line 20 stays black (?).
static inline __attribute__((always_inline)) int line_info(int line, int *f, int *v) {   // (IRQ: inlined, RAM)
    if (S->prog) {   // non-interlaced: F = 0; picture PAL 24..311 (288 rows), NTSC 21..260 (240)
        // in 312 / 261-line fields: there the encoder shows it where esp32-fubk has it (found on
        // hardware 2026-12-05; 313 / 262 lines put it lower and NTSC repeated its last line).
        // PAL line 23, should picture_v_shift_pal move the picture there, stays black: the ADV7391
        // blanks its first half (as in interlaced PAL).
        int first = is_ntsc ? 21 + pic_vshift_ntsc : 24 + pic_vshift_pal, n = is_ntsc ? 240 : 288;
        *f = 0;
        if (line >= first && line < first + n && line < S->lines) {
            *v = 0; return (!is_ntsc && line == 23) ? -1 : line - first;
        }
        *v = 1; return -1;
    }
    if (!is_ntsc) {
        *f = line >= 313;
        if (line >= 23 && line <= 310)  { *v = 0; return line - 23; }
        if (line >= 336 && line <= 623) { *v = 0; return line - 336; }
        *v = 1; return -1;
    }
    *f = (line <= 3 || line >= 266);
    if (line >= 20 && line <= 263)  { *v = 0; return line >= 21 ? line - 21 : -1; }
    if (line >= 283 && line <= 525) { *v = 0; return line - 283; }
    *v = 1; return -1;
}

// Word copy for the video IRQ: runs from RAM (newlib's memcpy is in flash). All line pieces are
// word aligned and a multiple of 4 bytes long.
static inline void __attribute__((always_inline)) copy_words(void *dst, const void *src, int bytes) {
    uint32_t *d = dst; const uint32_t *s = src;
    for (int i = 0; i < bytes / 4; i++) d[i] = s[i];
}

static void fill_blank(uint8_t *p, int n) {
    for (int i = 0; i < n; i += 2) { p[i] = 0x80; p[i + 1] = 0x10; }
}

static volatile int h_shift;                  // SETTINGS.TXT h_shift: samples, even, -16..16 (+ = right)

// Move the active line by h_shift samples (2 samples = 4 bytes: Cb Y Cr Y stays whole), black in.
static void __not_in_flash_func(shift_line)(uint8_t *a, int n) {
    uint32_t *w = (uint32_t *)a, black = 0x10801080u;     // bytes 80 10 80 10
    int k = n / 2;                                         // words
    if (k > 0) { for (int i = 359; i >= k; i--) w[i] = w[i - k]; for (int i = 0; i < k; i++) w[i] = black; }
    else if (k < 0) { k = -k; for (int i = 0; i < 360 - k; i++) w[i] = w[i + k]; for (int i = 360 - k; i < 360; i++) w[i] = black; }
}

static void __not_in_flash_func(build_line_inner)(uint8_t *b, int line);

// Soft picture edges: the first and last three luma samples x 1/8, 1/2, 7/8 (against ringing), as the
// encoder's active video edge control does. That one (0x82 bit 7) also clips luma below 16, which took
// away the PM5644's box below the centre cross and the PLUGE steps below black (scoped 2026-12-28).
static void __not_in_flash_func(soft_edges)(uint8_t *a) {
    static const uint8_t __not_in_flash("soft") w[3] = { 1, 4, 7 };
    for (int i = 0; i < 3; i++) {
        uint8_t *l = a + 1 + 2 * i, *r = a + 1439 - 2 * i;
        *l = 16 + (*l - 16) * w[i] / 8;
        *r = 16 + (*r - 16) * w[i] / 8;
    }
}

static void __not_in_flash_func(build_line)(uint8_t *b, int line) {
    build_line_inner(b, line);
    int f, v;
    if (line_info(line, &f, &v) < 0) return;
    uint8_t *a = b + 8 + S->blank_bytes;
    if (h_shift) shift_line(a, h_shift);
    soft_edges(a);
}

static void __not_in_flash_func(build_line_inner)(uint8_t *b, int line) {
    int f, v;
    int idx = line_info(line, &f, &v);
    int hb = S->blank_bytes;
    b[0] = 0xFF; b[1] = 0x00; b[2] = 0x00; b[3] = xy(f, v, 1);                // EAV
    fill_blank(b + 4, hb);
    b[4 + hb] = 0xFF; b[5 + hb] = 0x00; b[6 + hb] = 0x00; b[7 + hb] = xy(f, v, 0);  // SAV
    uint8_t *a = b + 8 + hb;
    if (line == 1) fubk_frame ^= 1;
    if (idx < 0 || blank_video) { fill_blank(a, 1440); return; }
    if (S->prog) {
        if (snow_mode) {   // snow: a random stretch of the noise field in the pool (whole Cb Y Cr Y words)
            uint32_t x = snow_rng; x ^= x << 13; x ^= x >> 17; x ^= x << 5; snow_rng = x;
            copy_words(a, pool + (x % (POOL_BYTES / 4 - 360)) * 4, 1440);
        } else copy_words(a, pic_ram + idx * 1440, 1440);
        return;
    }
    int y = 2 * idx + (f ^ is_ntsc);             // frame row; 525: field 2 holds the top picture line
    if (use_blocks) {
        int fr = blk_frames > 1 ? fubk_frame : 0;
        const uint16_t *tab = tab_ram + map_ram[fr * blk_rows + y] * XP_BPL;
        for (int k = 0; k < XP_BPL; k++) copy_words(a + k * XP_BLK, blk_ram + tab[k] * XP_BLK, XP_BLK);
        if (txt_set) draw_text(a, y);
        return;
    }
    if (show_bars) { copy_words(a, bars_lines[bars_row(idx, f)], 1440); return; }
    fill_blank(a, 1440);
}

// Colour bars, built once at boot.
// PAL:  EBU 100/0/75/0, 8 bars x 90 samples: white, yellow, cyan, green, magenta, red, blue, black.
// NTSC: SMPTE EG 1 bars. Top 2/3: 75% grey, yellow, cyan, green, magenta, red, blue.
//       Middle strip: blue, black, magenta, black, cyan, black, grey.
//       Bottom 1/4: -I, 100% white, +Q, black, PLUGE (3.5 / 7.5 / 11.5 IRE), black.
//       7 bars x 102 samples = 714, centred in the 720-sample line.
// Values are BT.601 8-bit. With the NTSC pedestal on, code 16 = 7.5 IRE.
static void put_seg(uint8_t *line, int x0, int w, uint8_t y, uint8_t cb, uint8_t cr) {
    for (int x = x0; x < x0 + w; x += 2) {
        uint8_t *p = line + 2 * x;
        p[0] = cb; p[1] = y; p[2] = cr; p[3] = y;
    }
}

static void make_bars(void) {
    enum { WHT, YEL, CYN, GRN, MAG, RED, BLU, BLK };
    static const uint8_t c75[8][3] = {                       // 75% colours (white entry = 75% grey)
        {180,128,128}, {162, 44,142}, {131,156, 44}, {112, 72, 58},
        { 84,184,198}, { 65,100,212}, { 35,212,114}, { 16,128,128} };
    for (int k = 0; k < 3; k++) fill_blank(bars_lines[k], 1440);
    if (!is_ntsc) {
        for (int i = 0; i < 8; i++)
            put_seg(bars_lines[0], i * 90, 90, i == 0 ? 235 : c75[i][0], c75[i][1], c75[i][2]);
        return;
    }
    const int x0 = 4, W = 102;                               // 4 + 714 + 2 = 720
    static const int top[7] = { WHT, YEL, CYN, GRN, MAG, RED, BLU };
    static const int mid[7] = { BLU, BLK, MAG, BLK, CYN, BLK, WHT };
    for (int i = 0; i < 7; i++) {
        put_seg(bars_lines[0], x0 + i * W, W, c75[top[i]][0], c75[top[i]][1], c75[top[i]][2]);
        put_seg(bars_lines[1], x0 + i * W, W, c75[mid[i]][0], c75[mid[i]][1], c75[mid[i]][2]);
    }
    uint8_t *b = bars_lines[2]; int x = x0;
    put_seg(b, x, 128,  16, 156,  97); x += 128;             // -I  (20 IRE, black luma)
    put_seg(b, x, 128, 235, 128, 128); x += 128;             // 100% white
    put_seg(b, x, 128,  16, 171, 148); x += 128;             // +Q  (20 IRE, black luma)
    put_seg(b, x, 126,  16, 128, 128); x += 126;             // black
    put_seg(b, x,  34,   7, 128, 128); x += 34;              // PLUGE  3.5 IRE (blacker than black)
    put_seg(b, x,  34,  16, 128, 128); x += 34;              //        7.5 IRE (black)
    put_seg(b, x,  34,  25, 128, 128); x += 34;              //       11.5 IRE
    put_seg(b, x, 102,  16, 128, 128);                       // black
}

// Which bars line to show on active line idx (0..242) of field f. Frame line = 2*idx + !f, 0..485.
static inline int bars_row(int idx, int f) {
    if (!is_ntsc) return 0;
    int y = 2 * idx + (f ^ 1);                               // 525: field 2 holds the top picture line
    return y < 326 ? 0 : y < 365 ? 1 : 2;                    // 67% / 8% / 25%
}

// ---------- DMA ping-pong ----------

static void __not_in_flash_func(dma_irq)(void) {
    for (int k = 0; k < 2; k++) {
        if (dma_hw->ints0 & (1u << dma_ch[k])) {
            dma_hw->ints0 = 1u << dma_ch[k];
            int l = next_line[k];
            // The read address first: should building the line ever take longer than a line, the
            // chained DMA then sends this buffer half built, never the memory after it (a broken
            // timing stream would make the TV or scaler lose lock).
            dma_channel_set_read_addr(dma_ch[k], linebuf[k], false);
            build_line((uint8_t *)linebuf[k], l);
            if (l == 40) frame_flag = true;      // after NTSC line 21 of field 1
            next_line[k] = ((l - 1 + 2) % S->lines) + 1;   // each buffer carries every other line
        }
    }
    if (snow_mode) {   // hiss: 7 new samples per line (109 / 110 k/s) into the 100 kHz audio table, faster
                       // than the audio DMA reads it, so no sample is played twice (no 1 kHz buzz)
        uint32_t x = snow_rng; int g = hiss_gain, i = hiss_i;
        for (int n = 0; n < 7; n++) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            int r = (int)((x & 255) + (x >> 8 & 255) + (x >> 16 & 255) + (x >> 24)) - 510;   // ~Gaussian, std 148
            int v = AUDIO_WRAP / 2 + (r * g >> 8);
            audio_tab[i] = v < 1 ? 1 : v > AUDIO_WRAP - 1 ? AUDIO_WRAP - 1 : v;
            if (++i == AUDIO_STEPS) i = 0;
        }
        snow_rng = x; hiss_i = i;
    }
}

static void video_start(PIO pio, uint sm) {
    for (int k = 0; k < 2; k++) dma_ch[k] = dma_claim_unused_channel(true);
    for (int k = 0; k < 2; k++) {
        dma_channel_config c = dma_channel_get_default_config(dma_ch[k]);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
        channel_config_set_read_increment(&c, true);
        channel_config_set_write_increment(&c, false);
        channel_config_set_dreq(&c, pio_get_dreq(pio, sm, true));
        channel_config_set_chain_to(&c, dma_ch[k ^ 1]);
        dma_channel_configure(dma_ch[k], &c, &pio->txf[sm], linebuf[k], S->line_bytes / 4, false);
        dma_channel_set_irq0_enabled(dma_ch[k], true);
    }
    build_line((uint8_t *)linebuf[0], 1);
    build_line((uint8_t *)linebuf[1], 2);
    next_line[0] = 3;
    next_line[1] = 4;
    irq_set_exclusive_handler(DMA_IRQ_0, dma_irq);
    irq_set_priority(DMA_IRQ_0, 0);
    irq_set_enabled(DMA_IRQ_0, true);
    dma_channel_start(dma_ch[0]);
}

// ---------- Clock ----------
// Wall clock in seconds since 2000-01-01 00:00:00 (a Saturday): uptime until CLOCK.TXT sets it.
static int64_t clock_ofs;                      // wall clock - time since power-up, in us
static uint32_t wall_secs(void) { return (uint32_t)((clock_ofs + (int64_t)time_us_64()) / 1000000); }

static int32_t days_from_civil(int y, int m, int d) {       // days since 2000-01-01
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 730425;
}

static void civil_from_days(int32_t z, int *y, int *m, int *d) {
    z += 730425;
    int era = z / 146097, doe = z - era * 146097;
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp + (mp < 10 ? 3 : -9);
    *y = yoe + era * 400 + (*m <= 2);
}

// ---------- Teletext (PAL) ----------
// A carousel of pages: straight from the .tti files on the USB drive (ttxc.c: an index + packets
// made on the fly), or the built-in P100 (ttx_pages.h, ttx_blob.h format) when there are none.
// Each page is sent as its header (made here: page number, date, clock) and its packets (rows,
// Fastext X/27/0, enhancements). Subpages rotate every CT seconds (or after CT transmissions).
// The DMA loops a ring of packet slots; the main loop refills the slots it has already sent
// (ttx_fill, once per frame).
#define TTX_RING 160                          // slots of 45 bytes: 7200 bytes, ~5 frames ahead
#define BLOB_MAX_PAGES 8
static uint32_t ttx_ring[TTX_RING * 45 / 4];
static uint32_t *ttx_buf_ptr = ttx_ring;
static int ttx_dma_ch, ttx_w;                 // DMA channel; next slot to write
static int ttx_pi, ttx_k;                     // page being sent; its next packet (-1 = header)
static bool ttx_drv;                          // pages from the drive (else the built-in blob)
#define TTX_MAX_PAGES 2048
static int ttx_np;
static uint8_t ttx_cur[TTX_MAX_PAGES];        // current subpage of each page
static uint16_t ttx_next[TTX_MAX_PAGES];      // rotation: second (mod 65536) or transmission count of the next change
static uint8_t ttx_erase[TTX_MAX_PAGES / 8];  // bit: set C4 (erase page) on the next header
static ttxc_iter_t ttx_rd;                    // drive: position in the subpage being sent
static const ttxc_hdr_t *ttx_idx;             // drive: the index on air
static const ttxc_page_t *ttx_pg;             // drive: page record of page ttx_pi
static uint16_t ttx_ord[TTX_MAX_PAGES];       // drive: page records sorted by number (offset / 4 from 4096)
static const ttxc_page_t *pg_at(int pi) { return (const ttxc_page_t *)((const uint8_t *)ttx_idx + 4096 + 4 * ttx_ord[pi]); }
static int pg_key(int page) { return (((page >> 8) + 7) & 7) << 8 | (page & 0xFF); }   // 100 .. 8FF
static int ord_cmp(const void *a, const void *b) {
    const ttxc_page_t *x = (const ttxc_page_t *)((const uint8_t *)ttx_idx + 4096 + 4 * *(const uint16_t *)a);
    const ttxc_page_t *y = (const ttxc_page_t *)((const uint8_t *)ttx_idx + 4096 + 4 * *(const uint16_t *)b);
    int d = pg_key(x->page) - pg_key(y->page);
    return d ? d : (int)*(const uint16_t *)a - (int)*(const uint16_t *)b;   // same number: file order
}
static int top_k = -1;                        // TOP: next packet of the TOP pages (-1 = not sending)
static void top_build(void);
static void ttx_ctx_init(void);
static bool ttx_parallel;
static uint32_t ttx_count;                    // packets made so far
static uint8_t ttx_mags;                      // magazines that have pages (bit 0 = magazine 8)
static const uint8_t *ttx_blob = ttx_builtin;
static uint32_t blob_pofs[BLOB_MAX_PAGES], blob_sofs[BLOB_MAX_PAGES];
static uint32_t ttx_secs;
static bool ttx_enabled = true, cc_enabled = true;

static const uint8_t HAM8[16] = { 0x15, 0x02, 0x49, 0x5E, 0x64, 0x73, 0x38, 0x2F,
                                  0xD0, 0xC7, 0x8C, 0x9B, 0xA1, 0xB6, 0xFD, 0xEA };

static uint8_t odd_parity(uint8_t c) {
    c &= 0x7F;
    return c | ((__builtin_popcount(c) & 1) ? 0 : 0x80);
}

static const ttx_bpage_t *blob_page(int pi) { return (const ttx_bpage_t *)(ttx_blob + blob_pofs[pi]); }
static const ttx_bsub_t *blob_sub(int pi) { return (const ttx_bsub_t *)(ttx_blob + blob_sofs[pi]); }
// Page pi's record: the drive index is walked in order (ttx_pg follows ttx_pi), so only the
// page being sent is asked for.
static int pg_num(int pi)    { return ttx_drv ? ttx_pg->page : blob_page(pi)->page; }
static int pg_nsub(int pi)   { return ttx_drv ? ttx_pg->nsub : blob_page(pi)->nsub; }
static int pg_ct(int pi)     { return ttx_drv ? ttx_pg->ct : blob_page(pi)->ct; }
static int pg_cycles(int pi) { return ttx_drv ? ttx_pg->cycles : blob_page(pi)->cycles; }
static int sub_code(int pi)  { return ttx_drv ? TTXC_SUB(ttx_pg, ttx_cur[pi])->subcode : blob_sub(pi)->subcode; }
static int sub_ps(int pi)    { return ttx_drv ? TTXC_SUB(ttx_pg, ttx_cur[pi])->ps : blob_sub(pi)->ps; }
static bool erase_get(int pi) { return ttx_erase[pi >> 3] >> (pi & 7) & 1; }
static void erase_set(int pi, bool v) { if (v) ttx_erase[pi >> 3] |= 1 << (pi & 7); else ttx_erase[pi >> 3] &= ~(1 << (pi & 7)); }

// Start sending pages from the drive index h, or with h = NULL the built-in ones.
static void ttx_use(const ttxc_hdr_t *h) {
    ttx_drv = h && h->npages;
    if (ttx_drv) {
        ttx_idx = h;
        ttx_np = h->npages < TTX_MAX_PAGES ? h->npages : TTX_MAX_PAGES;
        const ttxc_page_t *pg = TTXC_FIRST(h);       // the carousel goes in page number order
        for (int i = 0; i < ttx_np; i++, pg = TTXC_NEXT(pg))
            ttx_ord[i] = (uint16_t)(((const uint8_t *)pg - (const uint8_t *)h - 4096) / 4);
        qsort(ttx_ord, ttx_np, sizeof ttx_ord[0], ord_cmp);
        ttx_pg = pg_at(0);
    } else {
        const ttx_blob_t *h = (const ttx_blob_t *)ttx_blob;
        uint32_t o = h->data_ofs;
        ttx_np = 0;
        for (int i = 0; i < h->npages && ttx_np < BLOB_MAX_PAGES; i++) {
            const ttx_bpage_t *pg = (const ttx_bpage_t *)(ttx_blob + o);
            blob_pofs[ttx_np] = o; blob_sofs[ttx_np] = o + sizeof *pg;
            o += sizeof *pg;
            for (int k = 0; k < pg->nsub; k++) o += TTX_SUB_BYTES(((const ttx_bsub_t *)(ttx_blob + o))->npkt);
            ttx_np++;
        }
    }
    for (int i = 0; i < ttx_np; i++) { ttx_cur[i] = 0; ttx_next[i] = 0xFFFF; }   // 0xFFFF: not started
    ttx_mags = 0;                                // which magazines have pages
    if (ttx_drv) {
        const ttxc_page_t *pg = TTXC_FIRST(h);
        for (int i = 0; i < ttx_np && ttx_mags != 0xFF; i++, pg = TTXC_NEXT(pg)) ttx_mags |= 1 << ((pg->page >> 8) & 7);
    } else for (int i = 0; i < ttx_np; i++) ttx_mags |= 1 << ((blob_page(i)->page >> 8) & 7);
    memset(ttx_erase, 0xFF, sizeof ttx_erase);
    ttx_pi = 0; ttx_k = -1;
    top_k = -1;
    top_build();
    ttx_ctx_init();
}

// Header packet of page pi (42 bytes: MRAG + 8 control bytes + 32 characters).

static void ttx_header_raw(uint8_t *p, int page, int sc, int ps, bool c4) {
    int mag = (page >> 8) & 7, pp = page & 0xFF;
    p[0] = HAM8[mag]; p[1] = HAM8[0];
    p[2] = HAM8[pp & 15]; p[3] = HAM8[pp >> 4];
    p[4] = HAM8[sc & 15];
    p[5] = HAM8[(sc >> 4 & 7) | (c4 ? 8 : 0)];
    p[6] = HAM8[sc >> 8 & 15];
    p[7] = HAM8[(sc >> 12 & 3) | (ps & 0x0001 ? 4 : 0) | (ps & 0x0002 ? 8 : 0)];          // C5, C6
    p[8] = HAM8[(ps >> 2) & 15];                                                          // C7..C10
    p[9] = HAM8[(ttx_parallel ? 0 : 1) | (ps & 0x0080 ? 2 : 0) | (ps & 0x0100 ? 4 : 0) | (ps & 0x0200 ? 8 : 0)];   // C11 serial / parallel, C12..C14 (as vbit2: German C14)
    uint32_t t = ttx_secs, h = t / 3600 % 24, m = t / 60 % 60, sec = t % 60;
    int y, mo, d;
    civil_from_days(t / 86400, &y, &mo, &d);
    static const char hex[] = "0123456789ABCDEF";
    static const char days[] = "SatSunMonTueWedThuFri", months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char pg3[3] = { '0' + (mag ? mag : 8), hex[pp >> 4], hex[pp & 15] };
    int n[11] = { 0 };
    const uint8_t *tm = ttx_drv ? ttx_idx->tmpl : ((const ttx_blob_t *)ttx_blob)->tmpl;
    for (int i = 0; i < 32; i++) {
        uint8_t c = tm[i];
        if (c >= 0x81 && c <= 0x8A) {
            int k = n[c - 0x80]++, two;
            switch (c) {
            case 0x81: c = pg3[k % 3]; break;
            case 0x85: c = days[(t / 86400 % 7) * 3 + k % 3]; break;
            case 0x86: c = months[(mo - 1) * 3 + k % 3]; break;
            default:
                two = c == 0x82 ? h : c == 0x83 ? m : c == 0x84 ? sec : c == 0x89 ? mo : c == 0x8A ? y % 100 : d;
                c = (k & 1) ? '0' + two % 10 : (c == 0x88 && two < 10) ? ' ' : '0' + two / 10;
            }
        }
        p[10 + i] = odd_parity(c);
    }
}

static void ttx_header(uint8_t *p, int pi) {
    int ps = sub_ps(pi);
    bool c4 = erase_get(pi) || (ps & 0x4000);
    erase_set(pi, false);
    ttx_header_raw(p, pg_num(pi), sub_code(pi), ps, c4);
}

// The next packet of page pi's current subpage into out (42 bytes); false at its end.
static bool ttx_sub_packet(int pi, uint8_t *out) {
    if (ttx_drv) return ttxc_packet(&ttx_rd, (pg_num(pi) >> 8) & 7, out);
    if (ttx_k >= blob_sub(pi)->npkt) return false;
    memcpy(out, (const uint8_t *)blob_sub(pi) + sizeof(ttx_bsub_t) + ttx_k * 42, 42);
    ttx_k++;
    return true;
}

// The next packet of the carousel into slot p (45 bytes).
static char station[21];                      // SETTINGS.TXT station: name in packet 8/30

// ---------- TOP (Table Of Pages) ----------
// For TVs that browse with TOP instead of Fastext links: BTT on page 1F0 (a code for every page
// 100..899: 0 none, 4 block page, 6 group page, 8 normal page) and AIT on page 1F2 (titles of the
// block and group pages, from the .tti files' DE lines), sent at the start of every carousel
// cycle. Block = first page of each hundred, group = first page of each ten. (Layout as zvbi
// decodes TOP; hex pages are not in TOP.) Not when the drive has its own page 1F0 (a captured
// service's TOP: two basic TOP tables on one page number would clash).
#define TOP_AIT_MAX 46
static uint8_t top_btt[800];
static struct { uint16_t page; char title[12]; } top_ait[TOP_AIT_MAX];
static int top_nait;
static bool top_due;
static bool top_own;                          // the pages include 1F0: no generated TOP

static int top_index(int page) {              // page 0x100..0x899, decimal digits only -> 0..799
    int m = page >> 8, t = page >> 4 & 15, u = page & 15;
    return (m >= 1 && m <= 8 && t <= 9 && u <= 9) ? (m - 1) * 100 + t * 10 + u : -1;
}

static void top_title(int pi, const ttxc_page_t *pg, char *out) {
    if (ttx_drv) { memcpy(out, pg->title, 12); bool blank = true; for (int i = 0; i < 12; i++) if (out[i] != ' ') blank = false; if (!blank) return; }
    int page = ttx_drv ? pg->page : blob_page(pi)->page;
    memcpy(out, "Page        ", 12);
    out[5] = '0' + ((page >> 8) ? (page >> 8) : 8); out[6] = "0123456789ABCDEF"[page >> 4 & 15]; out[7] = "0123456789ABCDEF"[page & 15];
}

static void top_build(void) {
    memset(top_btt, 0, sizeof top_btt);
    top_nait = 0;
    top_own = false;
    const ttxc_page_t *pg = ttx_drv ? TTXC_FIRST(ttx_idx) : NULL;
    for (int i = 0; i < ttx_np; i++, pg = ttx_drv ? TTXC_NEXT(pg) : NULL) {
        if ((ttx_drv ? pg->page : blob_page(i)->page) == 0x1F0) top_own = true;
        int k = top_index(ttx_drv ? pg->page : blob_page(i)->page);
        if (k >= 0) top_btt[k] = 8;
    }
    for (int h = 0; h < 8; h++)                       // first page of each hundred: block
        for (int k = h * 100; k < h * 100 + 100; k++) if (top_btt[k]) { top_btt[k] = 4; break; }
    for (int t = 0; t < 80; t++)                      // first page of each ten (not a block): group
        for (int k = t * 10; k < t * 10 + 10; k++) if (top_btt[k]) { if (top_btt[k] == 8) top_btt[k] = 6; break; }
    pg = ttx_drv ? TTXC_FIRST(ttx_idx) : NULL;
    for (int i = 0; i < ttx_np && top_nait < TOP_AIT_MAX; i++, pg = ttx_drv ? TTXC_NEXT(pg) : NULL) {
        int page = ttx_drv ? pg->page : blob_page(i)->page, k = top_index(page);
        if (k < 0 || (top_btt[k] != 4 && top_btt[k] != 6)) continue;
        bool dup = false;
        for (int a = 0; a < top_nait; a++) if (top_ait[a].page == page) dup = true;
        if (dup) continue;
        top_ait[top_nait].page = page;
        top_title(i, pg, top_ait[top_nait].title);
        top_nait++;
    }
    top_due = !top_own;
}

static void top_link(uint8_t *d, int page, int type) {     // 8 nibbles: page, subcode 0000, type
    d[0] = HAM8[page >> 8 & 15]; d[1] = HAM8[page >> 4 & 15]; d[2] = HAM8[page & 15];
    d[3] = d[4] = d[5] = d[6] = HAM8[0];
    d[7] = HAM8[type];
}

// The next TOP packet into p (42 bytes); false when the TOP pages are done.
static bool top_packet(uint8_t *p) {
    int nb = 1 + 22, na = 1 + (top_nait + 1) / 2;    // BTT: header + rows 1..22; AIT: header + rows
    int k = top_k++;
    uint8_t *d = p + 2;
    if (k == 0 || k == nb) {                          // headers: 1F0 (BTT), 1F2 (AIT)
        ttx_header_raw(p, k == 0 ? 0x1F0 : 0x1F2, 0, 0, true);
        return true;
    }
    if (k < nb) {                                     // BTT rows
        int row = k;
        p[0] = HAM8[1 | (row & 1) << 3]; p[1] = HAM8[row >> 1];
        if (row <= 20) for (int i = 0; i < 40; i++) d[i] = HAM8[top_btt[(row - 1) * 40 + i]];
        else {
            for (int i = 0; i < 40; i++) d[i] = HAM8[0];
            if (row == 21) top_link(d, 0x1F2, 2);     // where the AIT is
        }
        return true;
    }
    if (k < nb + na) {                                // AIT rows: 2 entries of link + 12 characters
        int row = k - nb;
        p[0] = HAM8[1 | (row & 1) << 3]; p[1] = HAM8[row >> 1];
        for (int e = 0; e < 2; e++) {
            int a = (row - 1) * 2 + e;
            uint8_t *q = d + e * 20;
            if (a < top_nait) {
                top_link(q, top_ait[a].page, 0);
                for (int c = 0; c < 12; c++) q[8 + c] = odd_parity(top_ait[a].title[c]);
            } else {
                for (int c = 0; c < 8; c++) q[c] = HAM8[0];
                for (int c = 0; c < 12; c++) q[8 + c] = odd_parity(' ');
            }
        }
        return true;
    }
    top_k = -1;
    return false;
}

// Packet 8/30 format 1 (broadcast service data, ETS 300 706 9.8.1), once a second: initial page
// (vbit.conf initial_teletext_page, default P100), network ID (network_identification_code,
// default 0), time offset 0 (the clock is local time), date (MJD) and time, and a 20-character
// status display (vbit.conf status_display). Not part of any page.
static uint8_t rev8(uint8_t b) {                  // bit order reversed (8/30 network ID, as vbit2)
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) if (b >> i & 1) r |= 0x80 >> i;
    return r;
}

static void ttx_830(uint8_t *p) {
    uint32_t t = ttx_secs, h = t / 3600 % 24, m = t / 60 % 60, sec = t % 60;
    uint32_t mjd = 51544 + t / 86400;                // 2000-01-01 = MJD 51544
    uint8_t *d = p + 2;
    p[0] = HAM8[0 | (30 & 1) << 3]; p[1] = HAM8[30 >> 1];   // magazine 8, packet 30
    d[0] = HAM8[0];                                  // designation 0: format 1
    int ip = ttx_drv ? ttx_idx->init_page : 0x100, is = ttx_drv ? ttx_idx->init_sub : 0x3F7F;
    int ni = ttx_drv ? ttx_idx->ni : 0, im = ip >> 8 & 7;   // magazine relative to 8 (= mag & 7)
    d[1] = HAM8[ip & 15]; d[2] = HAM8[ip >> 4 & 15];         // initial page, as vbit2
    d[3] = HAM8[is & 15]; d[4] = HAM8[(is >> 4 & 7) | (im & 1) << 3];
    d[5] = HAM8[is >> 8 & 15]; d[6] = HAM8[(is >> 12 & 3) | (im & 6) << 1];
    d[7] = rev8(ni >> 8); d[8] = rev8(ni & 0xFF);            // network identification, bit-reversed as vbit2
    d[9] = 0x81;                                     // time offset 0 (reserved bits 1)
    uint8_t md[5] = { mjd / 10000 % 10, mjd / 1000 % 10, mjd / 100 % 10, mjd / 10 % 10, mjd % 10 };
    d[10] = md[0] + 1;
    d[11] = (md[1] + 1) << 4 | (md[2] + 1);
    d[12] = (md[3] + 1) << 4 | (md[4] + 1);
    d[13] = (h / 10 + 1) << 4 | (h % 10 + 1);
    d[14] = (m / 10 + 1) << 4 | (m % 10 + 1);
    d[15] = (sec / 10 + 1) << 4 | (sec % 10 + 1);
    d[16] = d[17] = d[18] = d[19] = 0;               // reserved
    static const char def[20] = "PICO5644 TEST CARD  ";
    const uint8_t *st = ttx_drv ? ttx_idx->status : ((const ttx_blob_t *)ttx_blob)->status;
    if (station[0]) {                                // SETTINGS.TXT station= wins
        static uint8_t sb[20];
        for (int i = 0; i < 20; i++) sb[i] = station[i] ? station[i] : ' ';
        st = sb;
    }
    bool blank = true;
    for (int i = 0; i < 20; i++) if (st[i] != ' ' && st[i] != 0 && st[i] != 0xFF) blank = false;
    for (int i = 0; i < 20; i++) d[20 + i] = odd_parity(blank ? def[i] : st[i]);
}

static int ttx_mag = -1;                      // parallel: magazine being served (-1 = serial)

static void ttx_pause_header(uint8_t *p) {     // round robin over the magazines with pages
    static int m;
    if (ttx_mag >= 0) m = ttx_mag;             // parallel: this magazine's own
    else for (int i = 0; i < 8; i++) { m = (m + 1) & 7; if (ttx_mags >> m & 1) break; }
    ttx_header_raw(p + 3, m << 8 | 0xFF, 0x3F7F, 0, false);
}

// teletext_mode=serial (default, C11 = 1), as Ceefax: pages go out one after another over all
// magazines, every header ends the page before it, and a TV searching for a page shows every
// header (100, 101, ... the counter runs through all magazines); its clock runs on all of them.
// Nothing may be sent inside a page except packet 8/30 (not part of any page).
//
// teletext_mode=parallel (C11 = 0): the 8 magazines go out at the same time, packet by packet,
// each with its own position in its pages. A page ends at the next header of its own magazine,
// so a TV searching for 8xx sees 800, 801, ... rolling all the time. Each magazine's share is
// its packets per pass (measured), so every magazine takes about as long as the serial carousel
// and the average wait is the same; small magazines get at least 1/16, so their headers (clock)
// come every ~0.5 s.
typedef struct {
    int pi, k;                                 // page (index), next packet (-1 = header)
    const ttxc_page_t *pg;                     // drive: page record
    ttxc_iter_t rd;                            // drive: position in the subpage
    int32_t credit;                            // weighted round robin
    uint32_t weight, sent;                     // packets in the last pass, in this pass
} ttx_ctx_t;
static ttx_ctx_t ttx_ctx[8];

static int page_mag(int pi, const ttxc_page_t *pg) { return ((ttx_drv ? pg->page : blob_page(pi)->page) >> 8) & 7; }

// Next page of magazine m after (pi, pg), wrapping; true if it wrapped.
static bool next_in_mag(int m, int *pi, const ttxc_page_t **pg) {
    bool wrap = false;
    for (int g = 0; g < ttx_np; g++) {
        if (++*pi >= ttx_np) { *pi = 0; wrap = true; }
        if (ttx_drv) *pg = pg_at(*pi);
        if (page_mag(*pi, *pg) == m) break;
    }
    return wrap;
}

static void ttx_ctx_init(void) {
    for (int m = 0; m < 8; m++) {
        ttx_ctx_t *c = &ttx_ctx[m];
        memset(c, 0, sizeof *c);
        c->k = -1;
        c->pi = ttx_np - 1;                    // the page before the first: next_in_mag finds the first
        c->pg = NULL;
        if (ttx_drv && ttx_np) c->pg = pg_at(c->pi);
        int n = 0;
        if (ttx_np && (ttx_mags >> m & 1)) {
            next_in_mag(m, &c->pi, &c->pg);
            for (int i = 0; i < ttx_np; i++) if (page_mag(i, ttx_drv ? pg_at(i) : NULL) == m) n++;
        }
        c->weight = 24 * n;                    // first pass: a guess, then measured
    }
}

// The page being sent (globals ttx_pi, ttx_k, ttx_pg, ttx_rd): its next packet. At its end, on to
// the next page: the next one in the list (serial) or of the same magazine (parallel).
static void ttx_page_packet(uint8_t *p) {
    for (int guard = 0; guard <= ttx_np; guard++) {
        int pi = ttx_pi;
        if (ttx_k < 0) {                         // header: rotate the subpage first
            int nsub = pg_nsub(pi);
            if (nsub > 1) {
                uint16_t now = (uint16_t)ttx_secs;
                bool cyc = pg_cycles(pi), turn;
                if (ttx_next[pi] == 0xFFFF) { turn = false; ttx_next[pi] = cyc ? 0 : (uint16_t)(now + pg_ct(pi)); }
                else turn = cyc ? ++ttx_next[pi] >= pg_ct(pi) : (int16_t)(now - ttx_next[pi]) >= 0;
                if (turn) {
                    if (++ttx_cur[pi] >= nsub) ttx_cur[pi] = 0;
                    if (!ttx_drv) {
                        blob_sofs[pi] = ttx_cur[pi] ? blob_sofs[pi] + TTX_SUB_BYTES(blob_sub(pi)->npkt)
                                                    : blob_pofs[pi] + sizeof(ttx_bpage_t);
                    }
                    ttx_next[pi] = cyc ? 0 : (uint16_t)(now + pg_ct(pi));
                    erase_set(pi, true);
                }
            }
            ttx_header(p + 3, pi);
            if (ttx_drv) ttxc_open(ttx_pg, TTXC_SUB(ttx_pg, ttx_cur[pi]), &ttx_rd);
            ttx_k = 0;
            return;
        }
        if (ttx_sub_packet(pi, p + 3)) return;
        ttx_k = -1;                              // subpage done: next page's header
        if (ttx_mag >= 0) {
            if (next_in_mag(ttx_mag, &ttx_pi, &ttx_pg)) {         // a pass of this magazine done
                ttx_ctx_t *c = &ttx_ctx[ttx_mag];
                c->weight = c->sent; c->sent = 0;
                if (ttx_mag == page_mag(0, ttx_drv ? pg_at(0) : NULL)) top_due = !top_own;
            }
        } else {
            if (++ttx_pi >= ttx_np) { ttx_pi = 0; top_due = !top_own; }
            if (ttx_drv) ttx_pg = pg_at(ttx_pi);
        }
        if (ttx_drv && drive_busy()) { ttx_pause_header(p); return; }   // copying: pause between pages
    }
}

static void ttx_next_packet(uint8_t *p) {
    p[0] = 0x55; p[1] = 0x55; p[2] = 0x27;      // clock run-in, framing code
    ttx_count++;
    if (ttx_count % 800 == 0) { ttx_830(p + 3); return; }   // broadcast service data, ~1 / s
    if (!ttx_parallel) {
        ttx_mag = -1;
        // While the computer writes to the drive, files may change under us: between pages, send
        // only empty xFF headers (the TVs keep the last whole page, the clock runs on) until the
        // new index is on air.
        if (ttx_drv && ttx_k < 0 && drive_busy()) { ttx_pause_header(p); return; }
        if (top_k < 0 && top_due && ttx_k < 0 && ttx_pi == 0) { top_due = false; top_k = 0; }   // TOP: start of a cycle
        if (top_k >= 0 && top_packet(p + 3)) return;
        ttx_page_packet(p);
        return;
    }
    // Parallel: pick the magazine (smooth weighted round robin; TOP rides on magazine 1).
    uint32_t tot = 0, w[8];
    for (int m = 0; m < 8; m++) {
        bool on = (ttx_mags >> m & 1) || (m == 1 && (top_due || top_k >= 0));
        w[m] = on ? (ttx_ctx[m].weight ? ttx_ctx[m].weight : 24) : 0;
        tot += w[m];
    }
    int best = -1;
    uint32_t sum = 0;
    for (int m = 0; m < 8; m++) {
        if (!w[m]) continue;
        if (w[m] < tot / 16) w[m] = tot / 16;
        sum += w[m];
        ttx_ctx[m].credit += w[m];
        if (best < 0 || ttx_ctx[m].credit > ttx_ctx[best].credit) best = m;
    }
    if (best < 0) { ttx_mag = -1; ttx_pause_header(p); return; }
    ttx_ctx_t *c = &ttx_ctx[best];
    c->credit -= sum;
    c->sent++;
    ttx_mag = best;
    ttx_pi = c->pi; ttx_k = c->k; ttx_pg = c->pg; ttx_rd = c->rd;
    bool has_pages = ttx_mags >> best & 1;
    if (best == 1 && top_k < 0 && top_due && ttx_k < 0) { top_due = false; top_k = 0; }
    if (best == 1 && top_k >= 0 && top_packet(p + 3)) ;
    else if (!has_pages || (ttx_drv && ttx_k < 0 && drive_busy())) ttx_pause_header(p);
    else ttx_page_packet(p);
    c->pi = ttx_pi; c->k = ttx_k; c->pg = ttx_pg; c->rd = ttx_rd;
}

// Refill the slots the DMA has sent since the last call (main loop, once per frame).
static uint64_t led_on_at;                    // LED blink (settings read): back on at this time
static void led_tick(void) {
    if (led_on_at && time_us_64() >= led_on_at) { led_on_at = 0; gpio_put(PIN_LED, 1); }
}
static void ttx_fill(void) {
    watchdog_update();                          // also called from long jobs (indexing, copies)
    led_tick();
    if (is_ntsc) return;
    ttx_secs = wall_secs();
    uint32_t ra = dma_hw->ch[ttx_dma_ch].read_addr - (uint32_t)ttx_ring;
    int r = (ra / 45) % TTX_RING;               // slot being sent now
    while (ttx_w != r) {
        ttx_next_packet((uint8_t *)ttx_ring + ttx_w * 45);
        ttx_w = (ttx_w + 1) % TTX_RING;
    }
}

static bool ttx_started;
static void ttx_start(PIO pio) {
    if (ttx_started) return;
    ttx_started = true;
    ttx_use(ttxc_active());
    for (int i = 0; i < TTX_RING; i++) ttx_next_packet((uint8_t *)ttx_ring + i * 45);   // whole ring
    ttx_w = 0;

    uint sm = pio_claim_unused_sm(pio, true);
    uint offset = pio_add_program(pio, &ttx_program);
    ttx_program_init(pio, sm, offset, PIN_TTX_DATA, PIN_TTX_REQ);
    if (TTX_REQ_INVERT) gpio_set_inover(PIN_TTX_REQ, GPIO_OVERRIDE_INVERT);

    int a = dma_claim_unused_channel(true), r = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config(a);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(pio, sm, true));
    channel_config_set_chain_to(&c, r);
    dma_channel_configure(a, &c, &pio->txf[sm], ttx_ring, sizeof ttx_ring / 4, false);
    ttx_dma_ch = a;
    dma_channel_config rc = dma_channel_get_default_config(r);             // loops channel a
    channel_config_set_transfer_data_size(&rc, DMA_SIZE_32);
    channel_config_set_read_increment(&rc, false);
    channel_config_set_write_increment(&rc, false);
    dma_channel_configure(r, &rc, &dma_hw->ch[a].al3_read_addr_trig, &ttx_buf_ptr, 1, false);
    dma_channel_start(a);
    pio_sm_set_enabled(pio, sm, true);   // waits for request pulses; harmless until enabled in the ADV
}

// ---------- Closed captions (NTSC) ----------
// Exactly one byte pair must be written per frame: a caption byte pair or nulls (0x80 0x80).
static uint8_t cc_q[48][2];
static int cc_n, cc_i;

static void cc_push(uint8_t a, uint8_t b) { cc_q[cc_n][0] = odd_parity(a); cc_q[cc_n][1] = odd_parity(b); cc_n++; }
static void cc_ctrl(uint8_t a, uint8_t b) { cc_push(a, b); cc_push(a, b); }   // control codes are sent twice

static void cc_caption(uint32_t secs) {
    char t[24];
    uint32_t h = (secs / 3600) % 100, m = (secs / 60) % 60, s = secs % 60;
    memcpy(t, "NTSC TEST ", 10);
    t[10] = '0' + h / 10; t[11] = '0' + h % 10; t[12] = ':';
    t[13] = '0' + m / 10; t[14] = '0' + m % 10; t[15] = ':';
    t[16] = '0' + s / 10; t[17] = '0' + s % 10;
    cc_n = cc_i = 0;
    cc_ctrl(0x14, 0x20);                 // RCL  resume caption loading (pop-on)
    cc_ctrl(0x14, 0x2E);                 // ENM  erase non-displayed memory
    cc_ctrl(0x14, 0x60);                 // PAC  row 15, white (?)
    for (int i = 0; i < 18; i += 2) cc_push(t[i], t[i + 1]);
    cc_ctrl(0x14, 0x2F);                 // EOC  end of caption: show it
}

static void adv_write(uint8_t reg, uint8_t val);

static void cc_frame(void) {             // call once per frame, after line 21 of field 1
    uint8_t a = 0x80, b = 0x80;
    if (cc_i < cc_n) { a = cc_q[cc_i][0]; b = cc_q[cc_i][1]; cc_i++; }
#ifdef CC_SCOPE_TEST                     // scope build: a fixed pair that shows byte and bit order on line 21
    a = 0x01; b = 0x7F;                  // both odd parity already; as sent first: 1 0000000, then 1111111 0
#endif
    adv_write(0x93, a);                  // first byte on line 21, LSB first (scoped 2026-12-21)
    adv_write(0x94, b);
}

// ---------- 1 kHz audio tone ----------
// PWM at 135 MHz / 1350 = 100 kHz exactly. DMA writes one sample per PWM period from a
// 100-entry sine table, so the tone is exactly 1 kHz and locked to the same crystal as the video.
// The DMA writes the slice's 32-bit compare register; channel A (low half) drives GP12.
static uint32_t *audio_tab_ptr = audio_tab;

// Level 0..1 of full scale (0 = silence). The DMA keeps reading the table, so this works live.
static float audio_level_cur = AUDIO_LEVEL;
static void audio_set(float level) {
    audio_level_cur = level;
    hiss_gain = (int)(level * 584);
    if (snow_mode) return;                          // the hiss fills the table
    for (int i = 0; i < AUDIO_STEPS; i++) {
        float v = sinf(2.0f * 3.14159265f * i / AUDIO_STEPS);
        uint32_t d = (uint32_t)(AUDIO_WRAP / 2 + v * level * (AUDIO_WRAP / 2) + 0.5f);
        audio_tab[i] = d;                           // channel A only
    }
}

static void audio_start(void) {
    audio_set(AUDIO_LEVEL);
    gpio_set_function(PIN_AUDIO, GPIO_FUNC_PWM);
    uint slice = pwm_gpio_to_slice_num(PIN_AUDIO);
    pwm_config pc = pwm_get_default_config();
    pwm_config_set_clkdiv(&pc, 1.0f);
    pwm_config_set_wrap(&pc, AUDIO_WRAP - 1);
    pwm_init(slice, &pc, false);
    pwm_set_both_levels(slice, AUDIO_WRAP / 2, AUDIO_WRAP / 2);

    int a = dma_claim_unused_channel(true), r = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config(a);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pwm_get_dreq(slice));
    channel_config_set_chain_to(&c, r);
    dma_channel_configure(a, &c, &pwm_hw->slice[slice].cc, audio_tab, AUDIO_STEPS, false);
    dma_channel_config rc = dma_channel_get_default_config(r);             // loops channel a
    channel_config_set_transfer_data_size(&rc, DMA_SIZE_32);
    channel_config_set_read_increment(&rc, false);
    channel_config_set_write_increment(&rc, false);
    dma_channel_configure(r, &rc, &dma_hw->ch[a].al3_read_addr_trig, &audio_tab_ptr, 1, false);
    dma_channel_start(a);
    pwm_set_enabled(slice, true);
}

// ---------- ADV7391 setup ----------

static uint8_t adv_addr = ADV_ADDR_A;

// SETTINGS.TXT adv_regs: per-register overrides, applied to every write (so they survive the
// firmware's own later writes: DIP changes, pattern switches). adv_shadow: the values asked for
// (adv_known: set). adv_hw: what the chip holds (adv_hw_ok: known); a write of the same value is
// skipped, so re-applying the settings after every drive change touches nothing that is the same.
static uint8_t adv_and[256], adv_or[256], adv_shadow[256], adv_hw[256];
static uint32_t adv_known[8], adv_hw_ok[8];
static bool adv_ovr_init;
#define BIT_GET(a, r) ((a)[(r) >> 5] >> ((r) & 31) & 1)
#define BIT_SET(a, r) ((a)[(r) >> 5] |= 1u << ((r) & 31))
#define BIT_CLR(a, r) ((a)[(r) >> 5] &= ~(1u << ((r) & 31)))

// Free a stuck I2C bus: if the encoder was left mid-byte holding SDA low, clock SCL up to 9 times
// until it lets go, send a STOP, then restart the I2C block. Open drain by hand: low = output 0,
// high = input with the pull-up.
static void i2c_unstick(void) {
    i2c_deinit(I2C_PORT);
    const uint pins[2] = { PIN_SDA, PIN_SCL };
    for (int i = 0; i < 2; i++) {
        gpio_set_function(pins[i], GPIO_FUNC_SIO); gpio_put(pins[i], 0); gpio_set_dir(pins[i], GPIO_IN);
    }
    for (int i = 0; i < 9 && !gpio_get(PIN_SDA); i++) {
        gpio_set_dir(PIN_SCL, GPIO_OUT); busy_wait_us(5);
        gpio_set_dir(PIN_SCL, GPIO_IN);  busy_wait_us(5);
    }
    gpio_set_dir(PIN_SDA, GPIO_OUT); busy_wait_us(5);          // STOP: SDA rises while SCL is high
    gpio_set_dir(PIN_SDA, GPIO_IN);  busy_wait_us(5);
    i2c_init(I2C_PORT, 400 * 1000);
    for (int i = 0; i < 2; i++) gpio_set_function(pins[i], GPIO_FUNC_I2C);
}

static bool i2c_send(const uint8_t *d, int n, bool nostop) {   // one retry after freeing the bus
    for (int t = 0; t < 2; t++) {
        if (i2c_write_timeout_us(I2C_PORT, adv_addr, d, n, nostop, 2000) == n) return true;
        i2c_unstick();
    }
    return false;
}

static void adv_write(uint8_t reg, uint8_t val) {
    if (!adv_ovr_init) { memset(adv_and, 0xFF, sizeof adv_and); adv_ovr_init = true; }
    adv_shadow[reg] = val; BIT_SET(adv_known, reg);
    val = (val & adv_and[reg]) | adv_or[reg];
    bool cc = reg == 0x93 || reg == 0x94;            // caption bytes: every frame, repeats are data
    bool fsc = reg >= 0x8C && reg <= 0x8F;           // subcarrier: takes effect only when 0x8F is written,
                                                     // so all four always go out (PAL-N / NTSC share 0x8F)
    if (reg != 0x17 && !cc && !fsc && BIT_GET(adv_hw_ok, reg) && adv_hw[reg] == val) return;   // unchanged
    uint8_t d[2] = { reg, val };
    if (!i2c_send(d, 2, false)) { BIT_CLR(adv_hw_ok, reg); return; }   // no answer: written again next time
    if (reg == 0x17) { memset(adv_hw_ok, 0, sizeof adv_hw_ok); memset(adv_known, 0, sizeof adv_known); }   // software reset
    else { adv_hw[reg] = val; BIT_SET(adv_hw_ok, reg); }
}

static uint8_t adv_read(uint8_t reg) {
    uint8_t v = 0;
    if (!i2c_send(&reg, 1, true)) return 0;
    if (i2c_read_timeout_us(I2C_PORT, adv_addr, &v, 1, false, 2000) != 1) i2c_unstick();
    return v;
}

// Try the ALSB-low address, then the ALSB-high one. Returns true if one of them ACKs.
static bool adv_probe(void) {
    static const uint8_t addrs[2] = { ADV_ADDR_A, ADV_ADDR_B };
    for (int i = 0; i < 2; i++) {
        uint8_t reg = 0x00;
        if (i2c_write_timeout_us(I2C_PORT, addrs[i], &reg, 1, false, 2000) == 1) { adv_addr = addrs[i]; return true; }
    }
    return false;
}

// Register values checked against the ADV7390/91/92/93 datasheet Rev. J (Tables 17-33, SD scripts Tables 64-84).
// The ED/HD registers (0x30-0x39) are left at their reset values: only SD is used.
// ---------- Colour system and the standard-dependent encoder registers ----------
// SETTINGS.TXT standard: 525 lines (SW3 ON): ntsc, ntsc-443, pal-m, pal-60, ntsc-j; 625 lines: pal, pal-n.
// NTSC-J = NTSC without the 7.5 IRE setup (black at 0 IRE), as in Japan.
enum { CS_NTSC, CS_NTSC443, CS_PALM, CS_PAL60, CS_PAL, CS_PALN, CS_NTSCJ, CS_COUNT };
#define CS_TOUR (-2)                        // standard=all: the standards tour
#define CS_525(c) ((c) <= CS_PAL60 || (c) == CS_NTSCJ)
static int colour_sys = -1;                 // -1 = auto (NTSC / PAL)
static int sub_ppm, sub_phase, chroma_delay; // SETTINGS.TXT fine tuning (factory: 0)
static int wss = -1, wss_bits;              // WSS (625): aspect code b0..b3 (-1 = off), b4..b13
static int cgms = -1;                       // CGMS-A (525): 14 data bits (-1 = off)
static int out_gain;                        // DAC gain code, -64..64 = -7.5..+7.5 % (0x0B)
static int comp_levels = 1;                 // 0x83 bits 3..2: 1 = 700 mV, 2 = 1000 mV (Betacam), 3 = 648 mV (MII)
static bool comp_setup;                     // 7.5 IRE pedestal on YPbPr (0x83 bit 0)

static int colour_now(void) {
    int c = colour_sys;
    if (is_ntsc) return (c >= 0 && c != CS_PAL && c != CS_PALN) ? c : CS_NTSC;
    return c == CS_PALN ? c : CS_PAL;
}
static bool colour_setup(void) {            // 7.5 IRE setup (pedestal): NTSC family and PAL-M
    int c = colour_now();
    return c == CS_NTSC || c == CS_NTSC443 || c == CS_PALM;
}
static bool colour_ire(void) {              // Y levels 714 / 286 mV (IRE system): as setup, plus NTSC-J
    return colour_setup() || colour_now() == CS_NTSCJ;
}

static void adv_apply_std(void) {
    static const double fsc[CS_COUNT] = { 315e6 / 88, 4433618.75, 3575611.49, 4433618.75, 4433618.75, 3582056.25, 315e6 / 88 };
    // 0x80 bits 1..0: 0 = NTSC, 1 = PAL B..I, 2 = PAL M. PAL-N is PAL B..I with its own subcarrier: the
    // encoder's PAL N setting (3) sends a burst that does not swing (scoped 2026-12-23), so sets show no colour.
    static const uint8_t std[CS_COUNT] = { 0, 0, 2, 2, 1, 1, 0 };
    int c = colour_now();
    adv_write(0x80, 0x10 | std[c]);                         // luma SSAF, chroma 1.3 MHz, standard
    uint32_t f = (uint32_t)(fsc[c] * (1.0 + sub_ppm * 1e-6) * 4294967296.0 / 27e6 + 0.5);
    adv_write(0x8C, f); adv_write(0x8D, f >> 8); adv_write(0x8E, f >> 16); adv_write(0x8F, f >> 24);
    int ph = ((sub_phase % 360 + 360) % 360) * 1024 / 360;  // 10 bits
    adv_write(0x90, ph >> 2); adv_write(0x9C, (ph & 3) << 6);
    adv_write(0x89, (chroma_delay >= 8 ? 2 : chroma_delay >= 4 ? 1 : 0) << 4);   // undershoot limiter off
    bool cc = is_ntsc && !S->prog && cc_enabled;
    adv_write(0x83, (colour_ire() ? 0x02 : 0x00) | comp_levels << 2 | (comp_setup ? 0x01 : 0x00) |
                    (cc ? 0x20 : 0x00));                    // Y 714/286 or 700/300, PrPb levels, YPbPr setup, CC
    adv_write(0x0B, (uint8_t)(int8_t)out_gain);             // DAC output level trim
    adv_write(0x88, S->prog ? 0x06 : 0x04);                 // non-interlaced (288p / 240p) or interlaced
    if (!is_ntsc) {                                         // teletext: lines 7..22 (288p: 7..18)
        adv_write(0xCA, 0x00);
        adv_write(0xCB, S->prog ? 0x0F : 0xFF); adv_write(0xCC, 0xFF);
        adv_write(0xCD, S->prog ? 0x0F : 0xFF); adv_write(0xCE, 0xFF);
        adv_write(0xC9, ttx_enabled ? 0x03 : 0x00);
    } else adv_write(0xC9, 0x00);                           // 525: no teletext
    // WSS (625, line 23) / CGMS-A (525, lines 20 and 283)
    if (!is_ntsc && wss >= 0) {
        uint16_t w = (wss & 15) | (wss_bits & 0x3FF0);
        adv_write(0x9A, (w >> 8) & 0x3F); adv_write(0x9B, w & 0xFF); adv_write(0x99, 0x80);
    } else if (is_ntsc && cgms >= 0) {
        adv_write(0x9A, (cgms >> 8) & 0x3F); adv_write(0x9B, cgms & 0xFF); adv_write(0x99, 0x70);   // CRC, both fields
    } else adv_write(0x99, 0x00);
    adv_write(0x84, burst_off ? 0x20 : 0x00);
}

static void adv_init(void) {
    static const uint8_t init[][2] = {
        {0x17, 0x02},                                   // software reset
        {0x00, 0x10},                                   // DAC 1 on, PLL on (16x oversampling)
        {0x01, 0x00},                                   // SD input mode
        {0x02, 0x20},                                   // YPrPb output select (changed by adv_set_output)
        {0x80, 0x10},                                   // NTSC, luma SSAF, chroma 1.3 MHz (standard set below)
        {0x82, 0x49},                                   // set by adv_set_output
        {0x83, 0x04},                                   // reset value, set per standard below
        {0x84, 0x00},                                   // SFL mode off (SFL pin is the teletext request), burst + chroma on,
                                                        // 720 active pixels, DAC 2 = luma, DAC 3 = chroma
        {0x86, 0x02},                                   // NTSC burst start 5.59 us (reset value)
        {0x87, 0x00},                                   // no hue/brightness/scale adjust, YCrCb input
                                                        // (0x8C from the ADV7393 driver set SD RGB input, 40-pin parts only)
        {0x88, 0x04},                                   // 8-bit YCbCr input, double buffering on, interlaced
                                                        // (0x14 from the ADV7393 driver = 10-bit input, 40-pin parts only)
        {0x89, 0x00},                                   // undershoot limiter off, so the PLUGE sub-black step passes
        {0x8A, 0x08},                                   // slave, timing mode 0 = sync from EAV/SAV, minimum luma -40 IRE
                                                        // (0x0C = mode 2 would take sync from the HSYNC/VSYNC pins)
        {0xA0, 0x80},                                   // hue adjust zero (only used if 0x87 bit 2 = 1)
        {0xA1, 0x00},                                   // brightness zero, WSS blanking off
    };
    for (unsigned i = 0; i < sizeof init / sizeof init[0]; i++) {
        adv_write(init[i][0], init[i][1]);
        if (i == 0) sleep_ms(5);
    }
    adv_apply_std();
}

// DACs (datasheet Table 37): composite/S-video DAC 1 = CVBS, DAC 2 = luma, DAC 3 = chroma;
// YPrPb DAC 1 = Y, DAC 2 = Pb, DAC 3 = Pr; RGB DAC 1 = G, DAC 2 = B, DAC 3 = R.
static bool rgb_sync;                     // SETTINGS.TXT rgb_sync: sync on all RGB outputs

static void adv_set_output(int mode) {   // 0 composite, 1 S-video, 2 component YPbPr, 3 RGB
    static const uint8_t pwr[4] = { 0x10, 0x0C, 0x1C, 0x1C };   // 0x00: bit 4 DAC 1, bit 3 DAC 2, bit 2 DAC 3
    adv_write(0x00, pwr[mode]);
    // 0x02 bit 5: 1 = YPrPb, 0 = RGB. Bits 4, 6, 7 (sync on RGB, sync on HSYNC/VSYNC pins) stay 0:
    // sync comes from CSYNC on GP11 and the VSYNC pin carries teletext data.
    adv_write(0x02, mode == 3 ? (rgb_sync ? 0x10 : 0x00) : 0x20);   // bit 4: sync on R, G and B
    uint8_t r82 = 0x49;                     // pixel data valid, pedestal, PrPb SSAF. The datasheet scripts also set
                                            // bit 7, active video edge control: it clips below black (soft_edges)
    if (mode < 2) r82 |= 0x02;              // SD DAC output 1 (composite / S-video only)
    if (!colour_setup()) r82 &= ~0x08;      // pedestal: NTSC family and PAL-M (7.5 IRE setup)
    adv_write(0x82, r82);
    // Colour scale (scoped 2026-12-22, two units alike): the encoder's colour difference outputs come out
    // low, Cb about 3.5 % and Cr 2.3 % against the burst (composite, S-video) and against Y (YPbPr), so
    // Cb x 1.031, Cr x 1.023. Its RGB is right in colour, but in 525-line standards it carries a 7.5 %
    // setup (black 52 mV above blanking, white unchanged, whatever 0x82 bit 3 / 0x83 bit 0 say, with and
    // without rgb_sync; scoped in NTSC): Y, Cb and Cr x 1.078 and brightness -8.4 IRE take it off; with component_setup=on RGB
    // keeps it. In PAL there is none (black on blanking, 700 mV; with and without rgb_sync, two boards,
    // scoped 2026-12-22). Scale = register / 128 (LSBs in 0x9C stay 0); brightness: 7-bit two's
    // complement, 2.0156 steps per IRE. adv_regs still overrides.
    bool rgb_comp = mode == 3 && !comp_setup && is_ntsc;
    adv_write(0x9D, rgb_comp ? 0x8A : 0x80);                // Y scale
    adv_write(0x9E, rgb_comp ? 0x8A : mode == 3 ? 0x80 : 0x84);   // Cb scale
    adv_write(0x9F, rgb_comp ? 0x8A : mode == 3 ? 0x80 : 0x83);   // Cr scale
    adv_write(0xA1, rgb_comp ? 0x6F : 0x00);                // brightness (bit 7: WSS blanking off)
    adv_write(0x87, mode == 3 && !rgb_comp ? 0x00 : rgb_comp ? 0x09 : 0x01);   // bit 0 scale, bit 3 brightness
}

// Copy pattern p's data from flash to SRAM, so line building never waits on flash.
// Called before the video starts, or with blank_video set (PAL: PM5644 and FuBK share the pool).
// The picture: 320 palette pixels per row spread over the 720 samples (each sample takes the 1 or
// 2 pixels it covers, by area; outside the picture black), into the pool as Cb Y Cr Y rows.
static void pic_expand(const uint8_t *idx, const uint8_t (*pal)[3], int rows, float x0) {
    static uint16_t p0[720];
    static uint8_t w0[720], w1[720];                 // weights of pixels p0 and p0 + 1 (0..128)
    for (int k = 0; k < 720; k++) {
        float a = k - 0.5f, b = k + 0.5f;
        int p = (int)floorf((a - x0) / PIC_PX);
        float e0 = x0 + p * PIC_PX, e1 = e0 + PIC_PX, e2 = e1 + PIC_PX;
        float c0 = fminf(b, e1) - fmaxf(a, e0), c1 = fminf(b, e2) - fmaxf(a, e1);
        if (p < 0 || p >= PIC_W) c0 = 0;
        if (p + 1 < 0 || p + 1 >= PIC_W) c1 = 0;
        p0[k] = p < 0 ? 0 : p;
        w0[k] = (uint8_t)(fmaxf(c0, 0) * 128 + 0.5f);
        w1[k] = (uint8_t)(fmaxf(c1, 0) * 128 + 0.5f);
    }
    for (int r = 0; r < rows; r++) {
        const uint8_t *row = idx + r * PIC_W;
        uint8_t *o = pool + r * 1440;
        int cb = 0, cr = 0;
        for (int k = 0; k < 720; k++) {
            int i0 = row[p0[k] < PIC_W ? p0[k] : PIC_W - 1], i1 = row[p0[k] + 1 < PIC_W ? p0[k] + 1 : PIC_W - 1];
            int wa = w0[k], wb = w1[k], wr = 128 - wa - wb;
            o[2 * k + 1] = (wa * pal[i0][0] + wb * pal[i1][0] + wr * 16 + 64) >> 7;
            int b = wa * pal[i0][1] + wb * pal[i1][1] + wr * 128, c = wa * pal[i0][2] + wb * pal[i1][2] + wr * 128;
            if (k & 1) { o[2 * k - 2] = (cb + b + 128) >> 8; o[2 * k] = (cr + c + 128) >> 8; }   // 4:2:2: average
            else { cb = b; cr = c; }
        }
    }
}

static void load_blocks(const xpat_t *x, int rows, int frames) {
    uint32_t bb = x->nblk * XP_BLK, tb = x->nrows * XP_BPL * 2, mb = rows * frames * 2;
    if (bb + tb + mb > POOL_BYTES) return;
    memcpy(pool, x->blk, bb);                    // bb is a multiple of 48: tab and map stay aligned
    memcpy(pool + bb, x->tab, tb);
    memcpy(pool + bb + tb, x->map, mb);
    blk_ram = pool;
    tab_ram = (const uint16_t *)(pool + bb);
    map_ram = (const uint16_t *)(pool + bb + tb);
    blk_rows = rows; blk_frames = frames;
    use_blocks = true;
}

// Snow: the pool filled with noise. Gaussian luma (mean 125, std 62 after the filter), clipped to black 16 /
// white 235 as on a TV with no signal, [1 2 1] along the line for the short horizontal streaks, lines
// independent, chroma 128. lut: a random byte -> Gaussian value, std 102 (the normal quantile by the Tukey
// lambda approximation 4.91 * (q^0.14 - (1-q)^0.14), q = (i + 0.5) / 256).
static inline uint32_t snow_clip(int y) { return y < 16 ? 16 : y > 235 ? 235 : y; }
static void snow_fill(void) {
    static const int16_t lut[256] = {
        -292,-257,-238,-225,-215,-207,-200,-193,-188,-182,-178,-173,-169,-165,-162,-158,-155,-152,-149,-146,
        -143,-141,-138,-136,-133,-131,-129,-126,-124,-122,-120,-118,-116,-114,-112,-111,-109,-107,-105,-104,
        -102,-100,-99,-97,-96,-94,-93,-91,-90,-88,-87,-85,-84,-82,-81,-80,-78,-77,-76,-74,-73,-72,-70,-69,-68,
        -67,-65,-64,-63,-62,-61,-59,-58,-57,-56,-55,-54,-52,-51,-50,-49,-48,-47,-46,-45,-44,-42,-41,-40,-39,
        -38,-37,-36,-35,-34,-33,-32,-31,-30,-29,-28,-27,-26,-25,-24,-23,-22,-21,-20,-18,-17,-16,-15,-14,-13,
        -12,-11,-10,-9,-8,-7,-6,-5,-4,-3,-2,-1,0,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,20,21,22,23,
        24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,44,45,46,47,48,49,50,51,52,54,55,56,57,58,59,
        61,62,63,64,65,67,68,69,70,72,73,74,76,77,78,80,81,82,84,85,87,88,90,91,93,94,96,97,99,100,102,104,
        105,107,109,111,112,114,116,118,120,122,124,126,129,131,133,136,138,141,143,146,149,152,155,158,162,
        165,169,173,178,182,188,193,200,207,215,225,238,257,292,
    };
    uint32_t x = snow_rng ^ time_us_32(); if (!x) x = 1;
    uint32_t *w = (uint32_t *)pool;
    int ra = 0, rb = 0;
    for (int k = 0; k < POOL_BYTES / 8; k++) {     // 4 samples a step
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        uint32_t z = x * 0x9E3779B1u; z ^= z >> 15;
        int r0 = lut[z & 255], r1 = lut[z >> 8 & 255], r2 = lut[z >> 16 & 255], r3 = lut[z >> 24];
        uint32_t y0 = snow_clip(125 + ((ra + 2 * rb + r0) >> 2)), y1 = snow_clip(125 + ((rb + 2 * r0 + r1) >> 2)),
                 y2 = snow_clip(125 + ((r0 + 2 * r1 + r2) >> 2)), y3 = snow_clip(125 + ((r1 + 2 * r2 + r3) >> 2));
        w[2 * k] = 0x00800080u | y0 << 8 | y1 << 24;
        w[2 * k + 1] = 0x00800080u | y2 << 8 | y3 << 24;
        ra = r2; rb = r3;
    }
    snow_rng = x;
}

static void load_pattern(int p) {
    show_bars = false; use_blocks = false; burst_off = false;
    bool was_snow = snow_mode;
    snow_mode = false;
    if (was_snow) audio_set(audio_level_cur);   // the 1 kHz tone back
    if (p == PAT_SNOW) { txt_set = 0; snow_fill(); burst_off = true; snow_mode = true; return; }
    txt_set = p == 0 ? 1 : (p == 1 && !is_ntsc) ? 2 : 0;
    int rows = is_ntsc ? 486 : 576;
    if (p == PAT_PICTURE) {
        if (is_ntsc) pic_expand(&ntsc_pic[0][0], ntsc_pic_pal, NTSC_PIC_ROWS, NTSC_PIC_X0);
        else pic_expand(&pal_pic[0][0], pal_pic_pal, PAL_PIC_ROWS, PAL_PIC_X0);
        pic_ram = pool;
    } else if (p >= 2) {
        const xpat_t *x = &(is_ntsc ? ntsc_xpat : pal_xpat)[p - 2];
        load_blocks(x, rows, 1);
        burst_off = x->flags & XP_NOBURST;
    } else if (p == 1) {
        if (is_ntsc) load_blocks(&ntsc_smpte_pat, 486, 1);   // SMPTE bars, as esp32-fubk
        else load_blocks(&fubk_pat, 576, 2);
    } else if (is_ntsc) load_blocks(&ntsc_pm5644_pat, rows, 1);
    else load_blocks(&pal_pm5644_pat, rows, 2);            // 2 frames, as the PM5644's fields 1-4 (anti-PAL)
}

static void wait_frame(void) {
    frame_flag = false;
    while (!frame_flag) drive_task();
    ttx_fill();                                // keep teletext going while switching (and feed the watchdog)
}

static bool bootsel_pressed(void);

// Change the line timing (interlaced <-> non-interlaced picture page) without a restart: stop the
// BT.656 and CSYNC state machines and their DMA, rebuild the CSYNC table, restart both on the same
// cycle. USB, teletext and audio keep running; the TV re-locks to the new timing.
static void video_switch(const std_t *ns) {
    uint32_t mask = (1u << v_sm) | (1u << v_sm2) | (1u << v_sm3);
    irq_set_enabled(DMA_IRQ_0, false);
    pio_set_sm_mask_enabled(v_pio, mask, false);           // no DREQs: the DMA stalls
    // Stop the six DMA channels. A chained channel can restart its partner while it is being aborted,
    // so first point every channel's chain at itself (= no chaining), then abort them all together.
    const int chs[6] = { dma_ch[0], dma_ch[1], cs_ch[0], cs_ch[1], vs_ch[0], vs_ch[1] };
    uint32_t chain[6], amask = 0;
    for (int i = 0; i < 6; i++) {
        chain[i] = dma_hw->ch[chs[i]].al1_ctrl & DMA_CH0_CTRL_TRIG_CHAIN_TO_BITS;
        hw_write_masked(&dma_hw->ch[chs[i]].al1_ctrl, (uint32_t)chs[i] << DMA_CH0_CTRL_TRIG_CHAIN_TO_LSB,
                        DMA_CH0_CTRL_TRIG_CHAIN_TO_BITS);
        amask |= 1u << chs[i];
    }
    for (int r = 0; r < 2; r++) {
        dma_hw->abort = amask;
        while (dma_hw->abort & amask) tight_loop_contents();
    }
    for (int i = 0; i < 6; i++)
        hw_write_masked(&dma_hw->ch[chs[i]].al1_ctrl, chain[i], DMA_CH0_CTRL_TRIG_CHAIN_TO_BITS);
    dma_hw->ints0 = (1u << dma_ch[0]) | (1u << dma_ch[1]);
    const uint sms[3] = { v_sm, v_sm2, v_sm3 }, offs[3] = { v_off, v_off2, v_off3 };
    for (int i = 0; i < 3; i++) {
        pio_sm_clear_fifos(v_pio, sms[i]);
        pio_sm_restart(v_pio, sms[i]);
        pio_sm_exec(v_pio, sms[i], pio_encode_jmp(offs[i]));
    }
    S = ns;
    is_ntsc = ns == &STD_NTSC || ns == &STD_NTSC_P;          // changes only here while running (IRQ off)
    csync_build();
    build_line((uint8_t *)linebuf[0], 1);
    build_line((uint8_t *)linebuf[1], 2);
    next_line[0] = 3; next_line[1] = 4;
    for (int k = 0; k < 2; k++) {
        dma_channel_set_read_addr(dma_ch[k], linebuf[k], false);
        dma_channel_set_trans_count(dma_ch[k], S->line_bytes / 4, false);
    }
    dma_channel_set_read_addr(cs_ch[0], csync_tab, false);
    dma_channel_set_trans_count(cs_ch[0], csync_n, false);
    dma_channel_set_read_addr(vs_ch[0], csync_tab, false);
    dma_channel_set_trans_count(vs_ch[0], csync_n, false);
    irq_set_enabled(DMA_IRQ_0, true);
    dma_channel_start(dma_ch[0]);
    dma_channel_start(cs_ch[0]);
    dma_channel_start(vs_ch[0]);
    pio_enable_sm_mask_in_sync(v_pio, mask);               // both start on the same cycle
}

// Switch pattern while the video runs: black for a few frames, sync keeps going.
// To or from the non-interlaced picture the timing changes: restart into it (about 0.1 s).
static void set_pattern(int p) {
    blank_video = true;
    wait_frame(); wait_frame();              // both line buffers are black now
    bool prog = p == PAT_PICTURE || p == PAT_SNOW;
    if (prog != (S->prog != 0))              // to / from the picture page: new line timing
        video_switch(is_ntsc ? (prog ? &STD_NTSC_P : &STD_NTSC) : (prog ? &STD_PAL_P : &STD_PAL));
    load_pattern(p);
    adv_apply_std();                         // non-interlaced bit, teletext lines, burst on / off
    wait_frame();
    blank_video = false;
}

// The BOOTSEL button pulls the flash chip select low. To read it, the CS output is switched off for
// a few microseconds, so nothing may run from flash meanwhile: interrupts off, this function in RAM.
// The video IRQ waits at most ~5 us, well inside its one-line margin.
static bool __no_inline_not_in_flash_func(bootsel_pressed)(void) {
    uint32_t irq = save_and_disable_interrupts();
    hw_write_masked(&ioqspi_hw->io[1].ctrl, GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    for (volatile int i = 0; i < 100; i++) ;                 // let the line settle (~3 us)
    bool pressed = !(sio_hw->gpio_hi_in & SIO_GPIO_HI_IN_QSPI_CSN_BITS);
    hw_write_masked(&ioqspi_hw->io[1].ctrl, GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    restore_interrupts(irq);
    return pressed;
}

// ---------- Files on the USB drive ----------
static int cur_mode;                          // output mode (DIP 1, 2)
static uint32_t clock_hash;                   // CLOCK.TXT applied (only a changed file sets the clock)

static uint32_t str_hash(const char *t) {
    uint32_t h = 2166136261u;
    while (*t) h = (h ^ (uint8_t)*t++) * 16777619u;
    return h;
}

// Next line that is not a comment; NULL at the end. Lines end with \n (\r is dropped).
static char *text_line(char **pos) {
    while (**pos) {
        char *l = *pos, *e = strchr(l, '\n');
        if (e) { *e = 0; *pos = e + 1; } else *pos += strlen(l);
        char *r = strchr(l, '\r'); if (r) *r = 0;
        if (l[0] != '#') return l;
    }
    return NULL;
}

static char file_buf[8192];                   // CLOCK.TXT / SETTINGS.TXT, one at a time

// Text in the test card boxes: SETTINGS.TXT text_upper / text_lower / text_fubk.
static char txt_cfg[3][41] = { "PICO5644", "TEST PATTERN", "PICO 5644" };

// Standards tour (SETTINGS.TXT standard=all): the PM5644 card goes through every colour system,
// its boxes naming the one on air (upper: line standard, lower: colour system). Next one on the
// BOOTSEL button, or every standard_cycle seconds.
static const int8_t TOUR[] = { CS_PAL, CS_PALN, CS_NTSC, CS_NTSCJ, CS_NTSC443, CS_PALM, CS_PAL60 };
static const char *const TOUR_NAME[CS_COUNT] = { "NTSC", "NTSC-4.43", "PAL-M", "PAL-60", "PAL", "PAL-N", "NTSC-J" };
#define TOUR_N ((int)(sizeof TOUR / sizeof TOUR[0]))
static bool std_tour, tour_enter;               // tour on; just switched on (main loop: PM5644 card)
static int tour_i, tour_secs;                   // current entry; seconds per standard (0 = button)
static uint64_t tour_t0;                        // when the current entry went on air

static void apply_text(void) {
    if (std_tour) {
        int c = TOUR[tour_i];
        text_set_line(0, CS_525(c) ? "525-60" : "625-50");
        text_set_line(1, TOUR_NAME[c]);
        if (!is_ntsc) text_set_line(2, txt_cfg[2]);
        return;
    }
    for (int k = 0; k < (is_ntsc ? 2 : 3); k++) text_set_line(k, txt_cfg[k]);
}

// CLOCK.TXT: "YYYY-MM-DD HH:MM:SS". Applied only when the file has changed (boot: just noted).
static void apply_clock(bool set) {
    char *buf = file_buf;
    drive_file_t f;
    if (!drive_find("CLOCK.TXT", &f)) return;
    drive_read(&f, buf, sizeof file_buf);
    uint32_t h = str_hash(buf);
    if (h == clock_hash) return;
    clock_hash = h;
    if (!set) return;
    char *pos = buf, *l;
    while ((l = text_line(&pos))) {
        int y, mo, d, hh, mi, ss = 0;
        if (sscanf(l, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &hh, &mi, &ss) >= 5 && y >= 2000 && y < 2100 &&
            mo >= 1 && mo <= 12 && d >= 1 && d <= 31 && hh < 24 && mi < 60 && ss < 60) {
            int64_t t = (int64_t)days_from_civil(y, mo, d) * 86400 + hh * 3600 + mi * 60 + ss;
            // the time in the file was right when the computer wrote it, not when we read it
            // (1.5 s later, after the drive settled): count from the write
            clock_ofs = t * 1000000 - (int64_t)drive_last_write_ms() * 1000;
            return;
        }
    }
}

// on / off: 1 / 0; anything else keeps the default.
static int on_off(const char *v, int def) {
    if (!strcasecmp(v, "on") || !strcasecmp(v, "1") || !strcasecmp(v, "yes") || !strcasecmp(v, "true")) return 1;
    if (!strcasecmp(v, "off") || !strcasecmp(v, "0") || !strcasecmp(v, "no") || !strcasecmp(v, "false")) return 0;
    return def;
}

// SETTINGS.TXT hide_pattern_pal / _ntsc: patterns the BOOTSEL button skips (bit n = pattern n). A start
// pattern (SW4, start_pattern) or a restart still shows a hidden one; the next press moves on.
static uint32_t hide_pal, hide_ntsc;

// The pattern after p that is not hidden in the current standard (all hidden: simply the next one).
static int next_shown(int p) {
    uint32_t h = is_ntsc ? hide_ntsc : hide_pal;
    for (int i = 1; i < N_PATTERNS; i++) {
        int q = (p + i) % N_PATTERNS;
        if (!(h >> q & 1)) return q;
    }
    return (p + 1) % N_PATTERNS;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// A whole decimal / hex number (else the default).
static int num(const char *v, int def) {
    char *e;
    long x = strtol(v, &e, 0);
    while (*e == ' ' || *e == '%') e++;
    return (e == v || *e) ? def : (int)x;
}

// A list of pattern numbers, "3,5,6" or "7-10" (spaces allowed) -> bit mask; off / none / empty = 0.
// Numbers outside 0..N_PATTERNS-1 are ignored.
static uint32_t pattern_list(const char *v) {
    uint32_t m = 0;
    while (*v) {
        char *e;
        long a = strtol(v, &e, 10), b = a;
        if (e == v) { v++; continue; }               // not a number: skip the character
        v = e;
        while (*v == ' ') v++;
        if (*v == '-') { long t = strtol(v + 1, &e, 10); if (e != v + 1) { b = t; v = e; } else v++; }
        if (b < a) { long t = a; a = b; b = t; }
        for (long i = a < 0 ? 0 : a; i <= b && i < N_PATTERNS; i++) m |= 1u << i;
    }
    return m;
}

// Index of v in names[n] (case-insensitive), else def.
static int pick(const char *v, const char *const *names, int n, int def) {
    for (int i = 0; i < n; i++) if (!strcasecmp(v, names[i])) return i;
    return def;
}

// adv_regs=0x84|0x40, 0x84|0x10, 0x89|0x01 (hex or decimal): set (=) / OR (|) / AND (&) per register
static void parse_adv_regs(const char *v) {
    while (*v) {
        while (*v == ' ' || *v == ',') v++;
        if (!*v) break;
        char *e;
        long r = strtol(v, &e, 0);
        if (e == v) break;
        v = e;
        while (*v == ' ') v++;
        char op = *v;
        if (op != '=' && op != '|' && op != '&') break;
        v++;
        long x = strtol(v, &e, 0);
        if (e == v) break;
        v = e;
        if (r < 0 || r > 255) continue;
        if (op == '=') { adv_and[r] = 0; adv_or[r] = x; }
        else if (op == '|') adv_or[r] |= x;
        else adv_and[r] &= x;
    }
}

static const struct { const char *name; int code; } WSS_AR[] = {   // WSS group 1: register bit n = bn (b0 sent first),
    // so EN 300 294's "b0 b1 b2 b3" read right to left (4:3 = 0 0 0 1 -> 0x8). Scoped 2026-12-21
    { "4:3", 0x8 }, { "14:9-letterbox", 0x1 }, { "14:9-letterbox-top", 0x2 }, { "16:9-letterbox", 0xB },
    { "16:9-letterbox-top", 0x4 }, { ">16:9-letterbox", 0xD }, { "14:9-full", 0xE }, { "16:9-full", 0x7 } };

// SETTINGS.TXT. A line that is missing, misspelt or has an unknown value keeps the default.
typedef struct {
    bool rs, au, tt, cc, csu, tpar, snow;
    int lvl, cs, ppm, phase, cdel, ws, wb, cg, cg_ar, hs, og, cl, pol;
    int start;                                      // start_pattern: -1 = SW4
    int output;                                     // output: -1 = SW1 / SW2, else 0..3
    int lines;                                      // standard: -1 = SW3, 0 = 625, 1 = 525
    int cyc;                                        // standard_cycle (standard=all): seconds, 0 = button
    int pvp, pvn, plp, pln;                         // picture_v_shift_pal / _ntsc, picture_field_lines_pal / _ntsc
    uint32_t hidp, hidn;                            // hide_pattern_pal / _ntsc: bit n = pattern n
    char st[21];
    char adv[256];
    char text[3][41];                               // test card boxes
} settings_t;

static const char *const STD_NAMES[CS_COUNT] = { "ntsc", "ntsc-443", "pal-m", "pal-60", "pal", "pal-n", "ntsc-j" };   // CS_* order
static const char *const OUT_NAMES[4] = { "composite", "s-video", "component", "rgb" };              // as SW1 / SW2

static uint32_t settings_hash;                // SETTINGS.TXT as last read (0 = none)

static void parse_settings(settings_t *c) {
    memset(c, 0, sizeof *c);
    c->au = c->tt = c->cc = true;
    c->lvl = 50; c->cs = -1; c->ws = -1; c->cg = -1; c->cl = 1; c->start = -1; c->output = -1; c->lines = -1;
    strcpy(c->text[0], "PICO5644"); strcpy(c->text[1], "TEST PATTERN"); strcpy(c->text[2], "PICO 5644");
    drive_file_t f;
    settings_hash = 0;
    if (!drive_find("SETTINGS.TXT", &f)) return;
    drive_read(&f, file_buf, sizeof file_buf);
    settings_hash = str_hash(file_buf);
    char *pos = file_buf, *l;
    if ((uint8_t)pos[0] == 0xEF && (uint8_t)pos[1] == 0xBB && (uint8_t)pos[2] == 0xBF) pos += 3;   // UTF-8 BOM
    while ((l = text_line(&pos))) {
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = l, *v = eq + 1;
        while (*k == ' ') k++;
        for (char *e = k + strlen(k); e > k && e[-1] == ' '; ) *--e = 0;
        while (*v == ' ') v++;
        for (char *e = v + strlen(v); e > v && e[-1] == ' '; ) *--e = 0;
        if (!strcasecmp(k, "text_upper")) strncpy(c->text[0], v, 40);
        else if (!strcasecmp(k, "text_lower")) strncpy(c->text[1], v, 40);
        else if (!strcasecmp(k, "text_fubk")) strncpy(c->text[2], v, 40);
        else if (!strcasecmp(k, "rgb_sync")) c->rs = on_off(v, c->rs);
        else if (!strcasecmp(k, "audio")) c->au = on_off(v, c->au);
        else if (!strcasecmp(k, "audio_level")) c->lvl = num(v, c->lvl);
        else if (!strcasecmp(k, "snow")) c->snow = on_off(v, c->snow);
        else if (!strcasecmp(k, "teletext")) c->tt = on_off(v, c->tt);
        else if (!strcasecmp(k, "captions")) c->cc = on_off(v, c->cc);
        else if (!strcasecmp(k, "teletext_mode")) {
            if (!strcasecmp(v, "parallel")) c->tpar = true;
            else if (!strcasecmp(v, "serial")) c->tpar = false;
        }
        else if (!strcasecmp(k, "standard_cycle")) c->cyc = clampi(num(v, 0), 0, 3600);
        else if (!strcasecmp(k, "start_pattern")) { int p = num(v, -1); c->start = p >= 0 && p < N_PATTERNS ? p : -1; }
        else if (!strcasecmp(k, "hide_pattern_pal")) c->hidp = pattern_list(v);
        else if (!strcasecmp(k, "hide_pattern_ntsc")) c->hidn = pattern_list(v);
        else if (!strcasecmp(k, "standard") || !strcasecmp(k, "colour") || !strcasecmp(k, "color")) {
            // -1 = SW3; 0 = 625 lines (PAL), 1 = 525 lines (NTSC), or a colour system by name
            int n = num(v, -2);
            c->cs = pick(v, STD_NAMES, CS_COUNT, -1);
            if (!strcasecmp(v, "all")) c->cs = CS_TOUR;           // standards tour
            if (n == 0) c->cs = CS_PAL;
            if (n == 1) c->cs = CS_NTSC;
            c->lines = c->cs < 0 ? -1 : CS_525(c->cs);
        }
        else if (!strcasecmp(k, "output")) {
            // -1 = SW1 / SW2; 0..3 as the switches, or by name
            int n = num(v, -2);
            c->output = n >= 0 && n <= 3 ? n : pick(v, OUT_NAMES, 4, -1);
            if (!strcasecmp(v, "svideo") || !strcasecmp(v, "y/c")) c->output = 1;
            if (!strcasecmp(v, "ypbpr") || !strcasecmp(v, "yuv")) c->output = 2;
        }
        else if (!strcasecmp(k, "subcarrier_ppm")) c->ppm = clampi(num(v, 0), -500, 500);
        else if (!strcasecmp(k, "subcarrier_phase")) c->phase = num(v, 0);
        else if (!strcasecmp(k, "chroma_delay")) c->cdel = num(v, 0);
        else if (!strcasecmp(k, "wss")) {
            for (unsigned i = 0; i < sizeof WSS_AR / sizeof WSS_AR[0]; i++) if (!strcasecmp(v, WSS_AR[i].name)) c->ws = WSS_AR[i].code;
        }
        else if (!strcasecmp(k, "wss_film")) c->wb |= on_off(v, 0) << 4;
        else if (!strcasecmp(k, "wss_colour_plus")) c->wb |= on_off(v, 0) << 5;
        else if (!strcasecmp(k, "wss_helper")) c->wb |= on_off(v, 0) << 6;
        else if (!strcasecmp(k, "wss_teletext_subtitles")) c->wb |= on_off(v, 0) << 8;
        else if (!strcasecmp(k, "wss_open_subtitles")) c->wb |= !strcasecmp(v, "inside") ? 1 << 9 : !strcasecmp(v, "outside") ? 2 << 9 : 0;
        else if (!strcasecmp(k, "wss_surround")) c->wb |= on_off(v, 0) << 11;
        else if (!strcasecmp(k, "wss_copyright")) c->wb |= on_off(v, 0) << 12;
        else if (!strcasecmp(k, "wss_copy_restricted")) c->wb |= on_off(v, 0) << 13;
        else if (!strcasecmp(k, "cgms")) {
            static const char *const n[4] = { "copy-free", "copy-once", "copy-no-more", "copy-never" };
            c->cg = pick(v, n, 4, -1);
        }
        else if (!strcasecmp(k, "cgms_aspect")) c->cg_ar = !strcasecmp(v, "16:9") ? 1 : 0;
        else if (!strcasecmp(k, "h_shift")) c->hs = clampi(num(v, 0), -16, 16) & ~1;
        else if (!strcasecmp(k, "picture_v_shift_pal")) c->pvp = clampi(num(v, 0), -8, 8);
        else if (!strcasecmp(k, "picture_v_shift_ntsc")) c->pvn = clampi(num(v, 0), -8, 8);
        else if (!strcasecmp(k, "picture_field_lines_pal")) c->plp = clampi(num(v, 312), 310, 316);
        else if (!strcasecmp(k, "picture_field_lines_ntsc")) c->pln = clampi(num(v, 261), 258, 266);
        else if (!strcasecmp(k, "output_gain")) {
            char *e; float g = strtof(v, &e);
            while (*e == ' ' || *e == '%') e++;
            if (e != v && !*e) c->og = clampi((int)(g * 64.0f / 7.5f + (g < 0 ? -0.5f : 0.5f)), -64, 64);
        }
        else if (!strcasecmp(k, "component_levels")) {
            static const char *const n[3] = { "700", "betacam", "mii" };
            c->cl = pick(v, n, 3, 0) + 1;
        }
        else if (!strcasecmp(k, "component_setup")) c->csu = on_off(v, c->csu);
        else if (!strcasecmp(k, "hsync_polarity") || !strcasecmp(k, "vsync_polarity") || !strcasecmp(k, "csync_ttl_polarity")) {
            int bit = (k[0] | 32) == 'h' ? 1 : (k[0] | 32) == 'v' ? 2 : 4;
            if (!strcasecmp(v, "positive")) c->pol |= bit;
            else if (!strcasecmp(v, "negative")) c->pol &= ~bit;
        }
        else if (!strcasecmp(k, "station")) strncpy(c->st, v, 20);
        else if (!strcasecmp(k, "adv_regs")) strncpy(c->adv, v, sizeof c->adv - 1);
    }
}

// The switches as the generator uses them: SETTINGS.TXT output= replaces SW1 / SW2 and standard=
// replaces SW3 unless they are -1.
static int ovr_output = -1, ovr_ntsc = -1;
static int effective_dips(int raw) {
    if (ovr_output >= 0) raw = (raw & ~3) | ovr_output;
    if (ovr_ntsc >= 0) raw = (raw & ~4) | (ovr_ntsc ? 4 : 0);
    return raw;
}

// The tour's current standard: colour system, 625 / 525 lines (picked up by the main loop like SW3).
static void tour_vars(void) {
    colour_sys = TOUR[tour_i];
    ovr_ntsc = CS_525(colour_sys);
}
static void tour_start(void) {
    std_tour = tour_enter = true;
    tour_i = 0;
    tour_t0 = time_us_64();
    tour_vars();
}

static void apply_settings(void) {
    static settings_t c;
    static uint32_t last_hash;
    parse_settings(&c);
    if (settings_hash && settings_hash != last_hash) {   // a new SETTINGS.TXT: blink once (0.2 s off)
        gpio_put(PIN_LED, 0); led_on_at = time_us_64() + 200000;
    }
    last_hash = settings_hash;
    ovr_output = c.output; ovr_ntsc = c.lines;
    snow_cfg = c.snow;                             // the main loop switches
    uint8_t old_and[256], old_or[256];
    memcpy(old_and, adv_and, 256); memcpy(old_or, adv_or, 256);
    memset(adv_and, 0xFF, sizeof adv_and); memset(adv_or, 0, sizeof adv_or); adv_ovr_init = true;
    parse_adv_regs(c.adv);
    bool rs = c.rs, au = c.au, tt = c.tt, cc = c.cc, csu = c.csu;
    int lvl = c.lvl, cs = c.cs, ppm = c.ppm, phase = c.phase, cdel = c.cdel, ws = c.ws, wb = c.wb, cg = c.cg,
        cg_ar = c.cg_ar, hs = c.hs, og = c.og, cl = c.cl, pol = c.pol;
    const char *st = c.st;
    lvl = clampi(lvl, 0, 100);
    audio_set(au ? lvl / 100.0f : 0.0f);
    rgb_sync = rs;
    ttx_enabled = tt; cc_enabled = cc;
    if (c.tpar != ttx_parallel) {                  // teletext_mode changed: restart the carousel
        ttx_parallel = c.tpar;
        ttx_use(ttx_drv ? ttx_idx : NULL);
    }
    tour_secs = c.cyc;
    if (cs == CS_TOUR) {
        if (!std_tour) tour_start();
        else tour_vars();
    } else {
        std_tour = false;
        colour_sys = cs;
    }
    sub_ppm = ppm; sub_phase = phase; chroma_delay = cdel;
    wss = ws; wss_bits = wb;
    cgms = cg < 0 ? -1 : (cg_ar ? 1 : 0) | (cg & 1) << 6 | (cg >> 1 & 1) << 7;   // C0 aspect, C6..C7 CGMS-A
    h_shift = hs;
    pic_vshift_pal = c.pvp; pic_vshift_ntsc = c.pvn;
    hide_pal = c.hidp; hide_ntsc = c.hidn;
    {
        int lp = c.plp ? c.plp : 312, ln = c.pln ? c.pln : 261;
        if (lp != pic_lines_pal || ln != pic_lines_ntsc) {   // new field length: restart the line timing
            pic_lines_pal = lp; pic_lines_ntsc = ln;
            STD_PAL_P.lines = lp; STD_NTSC_P.lines = ln;
            if (S->prog) video_switch(S);
        }
    }
    out_gain = og; comp_levels = cl; comp_setup = csu;
    for (int i = 0; i < 3; i++)                     // GP26..GP28: the table is negative (low = sync)
        gpio_set_outover(PIN_VGA_HSYNC + i, (pol >> i & 1) ? GPIO_OVERRIDE_INVERT : GPIO_OVERRIDE_NORMAL);
    memcpy(station, st, sizeof station);                         // takes effect with the re-index that apply_teletext does
    memcpy(txt_cfg, c.text, sizeof txt_cfg);
    apply_text();
    adv_apply_std();
    adv_set_output(cur_mode);
    for (int r = 0; r < 256; r++)                              // overrides added or removed: rewrite
        if (adv_and[r] != old_and[r] || adv_or[r] != old_or[r]) {
            if (!BIT_GET(adv_known, r)) adv_shadow[r] = adv_read(r);   // a register we never set: its own value
            adv_write(r, adv_shadow[r]);
        }
}

// Teletext: re-index the .tti files (about a second for thousands of pages; the old index stays
// on air meanwhile, then the new one takes over).
static void yield_ttx(void) { ttx_fill(); }

static void apply_teletext(void) {
    if (is_ntsc) return;
    uint32_t h = ttxc_hash(yield_ttx);
    const ttxc_hdr_t *act = ttxc_active();
    if (act && act->hash == h) { if (!ttx_drv || ttx_idx != act) ttx_use(act); return; }   // unchanged
    ttx_use(ttxc_index(h, yield_ttx) ? ttxc_active() : NULL);
}

// 625 <-> 525 lines while running (SW3 or standard=): black, new timing, bars, text boxes,
// pattern, encoder standard. The USB drive stays connected.
static bool drive_ok;                         // firmware ends below the disk: the USB drive is usable
static void set_standard(bool ntsc, int p) {
    blank_video = true;
    wait_frame(); wait_frame();
    bool prog = p == PAT_PICTURE || p == PAT_SNOW;
    video_switch(ntsc ? (prog ? &STD_NTSC_P : &STD_NTSC) : (prog ? &STD_PAL_P : &STD_PAL));
    make_bars();
    text_init();
    apply_text();
    load_pattern(p);
    adv_apply_std();
    adv_set_output(cur_mode);                // 0x82 pedestal follows the standard
    if (!is_ntsc) {                          // teletext: start the feed the first time, pick up page changes
        ttx_start(v_pio);
        if (drive_ok) apply_teletext();
    }
    wait_frame();
    blank_video = false;
}

static int read_dips(void) {
    int v = 0;
    for (int i = 0; i < 4; i++) if (!gpio_get(PIN_DIP0 + i)) v |= 1 << i;
    return v;
}

// Safe start: after two watchdog restarts in a row (for example a file that makes the settings parser
// or the teletext compiler hang at every start), the board starts without reading SETTINGS.TXT,
// CLOCK.TXT or the .tti files, so the drive stays usable and the bad file can be deleted. The LED
// blinks meanwhile; the next change on the drive, or a power cycle, ends it. 30 s of normal running
// clears the count.
typedef struct { uint32_t magic, count; } crash_count_t;
static crash_count_t __uninitialized_ram(crashes);   // kept over a restart
#define CRASH_MAGIC 0x48535243u
static bool safe_start;

int main(void) {
    if (watchdog_enable_caused_reboot() && crashes.magic == CRASH_MAGIC) crashes.count++;
    else { crashes.magic = CRASH_MAGIC; crashes.count = 0; }
    safe_start = crashes.count >= 2;
    set_sys_clock_khz(135000, true);    // 5 x 27 MHz, exact from the 12 MHz crystal
    gpio_init(PIN_LED); gpio_set_dir(PIN_LED, GPIO_OUT); gpio_put(PIN_LED, 1);   // power-on light
    // Pico 2 GP23 = the on-board buck converter's power-save pin: high = PWM mode always. Less ripple
    // on 3V3 when the load jumps (flash erase / program while copying), a few mA more at idle.
    gpio_init(23); gpio_set_dir(23, GPIO_OUT); gpio_put(23, 1);
    extern char __flash_binary_end;
    drive_ok = (uintptr_t)&__flash_binary_end <= XIP_BASE + INDEX_OFFSET;   // firmware must end below the teletext index (and the disk)
    if (drive_ok) {                             // USB drive: format, default files, erase free space
        drive_init(); ttxc_prepare();
        drive_file_t f;
        if (bootsel_file(&f)) drive_delete(&f);    // a leftover one: delete, no restart
    }

    for (int i = 0; i < 4; i++) {
        gpio_init(PIN_DIP0 + i); gpio_set_dir(PIN_DIP0 + i, GPIO_IN); gpio_pull_up(PIN_DIP0 + i);
    }
    gpio_init(PIN_RESET); gpio_set_dir(PIN_RESET, GPIO_OUT); gpio_put(PIN_RESET, 0);
    gpio_init(PIN_HSYNC); gpio_set_dir(PIN_HSYNC, GPIO_IN); gpio_disable_pulls(PIN_HSYNC);  // spare, not driven
    sleep_ms(2);

    // Watchdog: if the firmware ever hangs (no video frames, no progress), it restarts after 8 s
    // instead of staying stuck. Fed every frame and from the long jobs (indexing, copies). On from
    // here, so a hang while reading the files is caught too (see safe_start).
    watchdog_enable(8000, true);

    static settings_t boot_cfg;
    if (drive_ok && !safe_start) { parse_settings(&boot_cfg); ovr_output = boot_cfg.output; ovr_ntsc = boot_cfg.lines; }
    else boot_cfg.start = -1;
    if (drive_ok && boot_cfg.cs == CS_TOUR) { tour_secs = boot_cfg.cyc; tour_start(); }   // standard=all
    int dips = effective_dips(read_dips());     // SETTINGS.TXT output= / standard= replace SW1..SW3
    is_ntsc = dips & 4;
    int pattern = (dips & 8) ? 1 : 0;           // SW4 = start pattern ...
    if (boot_cfg.start >= 0) pattern = boot_cfg.start;   // ... or SETTINGS.TXT start_pattern
    if (std_tour) pattern = 0;                  // the standards tour shows the PM5644 card
    volatile uint32_t *ws = watchdog_hw->scratch;
    if (watchdog_caused_reboot() && ws[0] == PAT_MAGIC && ws[3] == (ws[1] ^ ws[2] ^ PAT_MAGIC) &&
        ws[1] < N_PATTERNS) {                   // ... unless the firmware restarted itself (watchdog,
        pattern = ws[1];                        // new firmware): same pattern, the clock runs on
        uint32_t lost = watchdog_enable_caused_reboot() ? 9 : 1;    // the hang (8 s) + start-up
        clock_ofs = ((int64_t)ws[2] + lost) * 1000000 - (int64_t)time_us_64();
    }
    ws[0] = 0;
    STD_PAL_P = STD_PAL;   STD_PAL_P.lines = pic_lines_pal;  STD_PAL_P.prog = 1;
    STD_NTSC_P = STD_NTSC; STD_NTSC_P.lines = pic_lines_ntsc; STD_NTSC_P.prog = 1;
    snow_cfg = boot_cfg.snow;                   // zero (off) unless parsed
    bool prog = SHOWN(pattern) == PAT_PICTURE || SHOWN(pattern) == PAT_SNOW;
    S = is_ntsc ? (prog ? &STD_NTSC_P : &STD_NTSC) : (prog ? &STD_PAL_P : &STD_PAL);
    make_bars();
    text_init();
    load_pattern(SHOWN(pattern));

    // Start the 27 MHz stream first so the encoder has a clock while it is configured.
    PIO pio = pio0;
    uint sm = pio_claim_unused_sm(pio, true);
    uint offset = pio_add_program(pio, &bt656_program);
    bt656_program_init(pio, sm, offset, PIN_DATA0, PIN_CLK);
    v_pio = pio; v_sm = sm; v_off = offset;
    video_start(pio, sm);

    uint sm2 = pio_claim_unused_sm(pio, true);
    uint offset2 = pio_add_program(pio, &csync_program);
    csync_program_init(pio, sm2, offset2, PIN_CSYNC);
    v_sm2 = sm2; v_off2 = offset2;
    uint sm3 = pio_claim_unused_sm(pio, true);
    uint offset3 = pio_add_program(pio, &vgasync_program);
    vgasync_program_init(pio, sm3, offset3, PIN_VGA_HSYNC);   // HSYNC, VSYNC, CSYNC TTL
    v_sm3 = sm3; v_off3 = offset3;
    csync_build();
    csync_start(pio, sm2, cs_ch);
    csync_start(pio, sm3, vs_ch);
    pio_enable_sm_mask_in_sync(pio, (1u << sm) | (1u << sm2) | (1u << sm3));   // all start on the same cycle
    if (!is_ntsc) ttx_start(pio);
    audio_start();

    sleep_ms(5);
    gpio_put(PIN_RESET, 1);
    sleep_ms(10);

    i2c_init(I2C_PORT, 400 * 1000);
    gpio_set_function(PIN_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(PIN_SDA); gpio_pull_up(PIN_SCL);   // weak; fit 4.7k external pull-ups too

    // Wait for the encoder to answer on either address; blink the LED meanwhile (wiring / power fault).
    // After 2 s without an answer the USB drive starts anyway, VERSION.TXT saying so: a wiring fault
    // shows as text, and BOOTSEL.TXT still updates the firmware. No video. If the encoder answers
    // later, restart: a clean start (the drive is the computer's by then, its files are not rewritten).
    {
        uint32_t t0 = time_us_32();
        bool fallback = false;
        while (!adv_probe()) {
            gpio_xor_mask(1u << PIN_LED);
            if (!fallback && drive_ok && time_us_32() - t0 > 2000000) {
                fallback = true;
                drive_write_version("Encoder: no answer at I2C 0x2A or 0x2B (wiring, solder joints, power?). "
                                    "No video until it answers.\r\n");
                drive_usb_start();
            }
            uint64_t until = time_us_64() + 100000;
            while (time_us_64() < until) if (fallback) drive_task();
            if (fallback && drive_take_changes()) check_bootsel_file();
            watchdog_update();
        }
        if (fallback) { crashes.magic = 0; watchdog_reboot(0, 0, 10); while (true) tight_loop_contents(); }
    }
    gpio_put(PIN_LED, 1);                           // on: running

    static const int outmode[4] = { 0, 1, 2, 3 };
    adv_init();                                 // with adv_apply_std: standard, timing, teletext, burst
    cur_mode = outmode[dips & 3];
    adv_set_output(cur_mode);
    if (drive_ok) {
        // The encoder's revision code (0xBB bits 7:6), to tell chip versions apart (both boards so far: 1).
        uint8_t bb = adv_read(0xBB);
        char rev[96];
        snprintf(rev, sizeof rev, "Encoder at I2C 0x%02X: revision code %d (register 0xBB = 0x%02X).\r\n",
                 adv_addr, bb >> 6, bb & 0xF8);
        drive_write_version(rev);
        if (!safe_start) { apply_settings(); apply_clock(false); }   // CLOCK.TXT: only a new save sets the clock
        drive_set_write_hook(ttx_fill);                      // teletext stays fed during copies
        drive_usb_start();
        if (!safe_start) apply_teletext();                   // compiles the .tti files if they changed
    }
    uint32_t last_sec = 0xFFFFFFFF;
    int std_change = 0;
    int sw4 = dips & 8, btn_frames = 0;
    while (true) {
        while (!frame_flag) drive_task();              // once per frame (25 / 29.97 Hz); USB meanwhile
        frame_flag = false;
        watchdog_update();
        led_tick();
        if (safe_start) gpio_put(PIN_LED, time_us_64() >> 19 & 1);              // ~1 Hz blink
        else if (crashes.count && time_us_64() > 30000000) crashes.count = 0;  // running fine
        {   // what a watchdog restart brings back (see PAT_MAGIC)
            volatile uint32_t *ws = watchdog_hw->scratch;
            uint32_t now = wall_secs();
            ws[0] = 0; ws[1] = pattern; ws[2] = now; ws[3] = pattern ^ now ^ PAT_MAGIC; ws[0] = PAT_MAGIC;
        }
        uint32_t sec = wall_secs();
        if (drive_take_changes()) {                     // the computer has written to the drive
            check_bootsel_file();
            if (safe_start) { safe_start = false; gpio_put(PIN_LED, 1); }
            apply_clock(true); apply_settings(); apply_teletext();
        }
        if (snow_mode != snow_cfg) set_pattern(SHOWN(pattern));   // snow= changed
        if (is_ntsc) {
            if (!S->prog && cc_enabled) cc_frame();
            if (sec != last_sec && cc_i >= cc_n) { cc_caption(sec); last_sec = sec; }
        } else ttx_fill();
        // Standards tour just switched on: the PM5644 card
        if (tour_enter) { tour_enter = false; if (pattern != 0) { pattern = 0; set_pattern(SHOWN(0)); } }
        // BOOTSEL: next pattern on press (2 frames down = debounced); in the standards tour: next standard
        bool next_std = false;
        if (bootsel_pressed()) {
            if (++btn_frames == 2) {
                if (std_tour) next_std = true;
                else if (!snow_cfg) { pattern = next_shown(pattern); set_pattern(pattern); }
            }
        } else btn_frames = 0;
        if (std_tour && tour_secs && time_us_64() - tour_t0 >= (uint64_t)tour_secs * 1000000u) next_std = true;
        if (next_std) {
            tour_i = (tour_i + 1) % TOUR_N;
            tour_t0 = time_us_64();
            tour_vars();
            if (CS_525(colour_sys) == is_ntsc) {    // same lines: new colour system and names now
                adv_apply_std(); adv_set_output(cur_mode); apply_text();
            }                                       // else the 625 / 525 switch below does it all
        }
        dips = effective_dips(read_dips());
        // SW4 flipped: jump to its pattern (not in the standards tour)
        if ((dips & 8) != sw4) { sw4 = dips & 8; if (!std_tour) { pattern = sw4 ? 1 : 0; set_pattern(SHOWN(pattern)); } }
        // SW3 / standard= changed: wait ~0.2 s to ignore switch bounce, then switch 625 <-> 525 live
        bool change = ((dips & 4) != 0) != is_ntsc;
        if (change) { if (++std_change > 5) { std_change = 0; set_standard(dips & 4, SHOWN(pattern)); } }
        else std_change = 0;
        int m = outmode[dips & 3];
        if (m != cur_mode) { cur_mode = m; adv_set_output(m); }
    }
}
