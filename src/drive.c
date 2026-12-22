// USB drive: FAT12 disk in flash + USB mass storage (TinyUSB). See drive.h.
#include <string.h>
#include <ctype.h>
#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "tusb.h"
#include "pico/unique_id.h"
#include "drive.h"
#include "version.h"                   // PICO5644_BUILD, PICO5644_DATE (made by tools/version.cmake)

#define SECTOR      512u
#define NSECT       (DRIVE_BYTES / SECTOR)            // 6400
#define BLK         4096u                             // flash erase block = 8 disk sectors
#define WRITEBACK_MS 1000                             // write the cache back after this idle time
#define SETTLE_MS   1500                              // computer done writing: read the files

// ---------- Flash writes that keep the video running ----------
// Erase / program stall all flash reads. The video IRQ (DMA_IRQ_0) and all DMA run from RAM, so
// only the other interrupts (USB, timers: their code is in flash) are switched off meanwhile.
// An erase (45 ms per 4 KB) disturbs the picture a little (supply current), so it is avoided
// where possible: data that only clears bits (e.g. onto erased flash) is just programmed, and
// free space is erased at power-up before the video starts (drive_init, flash_preerase).
static void __no_inline_not_in_flash_func(flash_do)(uint32_t offset, const uint8_t *data, uint32_t erase) {
    if (erase) flash_range_erase(offset, erase);
    if (data) flash_range_program(offset, data, BLK);
}

static void (*write_hook)(void);
void drive_set_write_hook(void (*fn)(void)) { write_hook = fn; }

static void flash_op(uint32_t offset, const uint8_t *data, uint32_t erase) {
    uint64_t en = 0;
    for (uint i = 0; i < NUM_IRQS; i++)
        if (i != DMA_IRQ_0 && irq_is_enabled(i)) { en |= 1ull << i; irq_set_enabled(i, false); }
    flash_do(offset, data, erase);
    for (uint i = 0; i < NUM_IRQS; i++) if (en >> i & 1) irq_set_enabled(i, true);
    if (write_hook) write_hook();                  // e.g. keep teletext fed during long copies
}

void flash_write_sector(uint32_t offset, const uint8_t *data) {
    const uint8_t *old = (const uint8_t *)(XIP_BASE + offset);
    bool same = true, program_only = true;
    for (uint32_t i = 0; i < BLK; i++) {
        if (old[i] != data[i]) same = false;
        if ((old[i] & data[i]) != data[i]) { program_only = false; break; }
    }
    if (same) return;
    flash_op(offset, data, program_only ? 0 : BLK);
}

static bool blank(uint32_t offset, uint32_t len) {
    const uint32_t *p = (const uint32_t *)(XIP_BASE + offset);
    for (uint32_t i = 0; i < len / 4; i++) if (p[i] != 0xFFFFFFFFu) return false;
    return true;
}

// Erase [offset, offset + len) where it is not blank yet (64 KB blocks when aligned: faster).
void flash_preerase(uint32_t offset, uint32_t len) {
    for (uint32_t o = offset; o < offset + len;) {
        uint32_t n = (o % 0x10000 == 0 && o + 0x10000 <= offset + len) ? 0x10000 : BLK;
        if (!blank(o, n)) flash_op(o, NULL, n);
        o += n;
    }
}

const uint8_t *flash_ptr(uint32_t offset) { return (const uint8_t *)(XIP_BASE + offset); }

// ---------- Disk sectors with a write-back cache ----------
// SLOTS blocks of 4 KB in RAM. Data blocks (sequential, written onto erased flash: program only)
// leave the cache first; the FAT and directory blocks (their changes need erases) stay until the
// computer has been idle for WRITEBACK_MS, so a copy causes one short burst of erases at the end
// instead of a few per file.
#define SLOTS 5
static uint8_t cache[SLOTS][BLK] __attribute__((aligned(4)));
static int slot_blk[SLOTS] = { -1, -1, -1, -1, -1 };
static bool slot_dirty[SLOTS];
static uint32_t slot_used[SLOTS], use_count;
static uint32_t last_write_ms, changed_ms;
static bool changes_pending, any_dirty;
static uint32_t meta_blocks;                  // blocks below this hold FAT / directory sectors (fs_mount)

static void slot_flush(int i) {
    if (slot_blk[i] >= 0 && slot_dirty[i]) flash_write_sector(DRIVE_OFFSET + slot_blk[i] * BLK, cache[i]);
    slot_dirty[i] = false;
}

void drive_flush(void) {
    for (int i = 0; i < SLOTS; i++) slot_flush(i);
    any_dirty = false;
}

static int slot_find(int b) {
    for (int i = 0; i < SLOTS; i++) if (slot_blk[i] == b) return i;
    return -1;
}

// Sectors outside the disk (only a broken boot sector or FAT points there) read as zeros and are
// not written, so nothing outside the disk area of the flash is ever touched.
static const uint8_t *sector_ptr(uint32_t lba) {
    static const uint8_t zero[SECTOR];
    if (lba >= NSECT) return zero;
    int i = slot_find(lba / 8);
    if (i >= 0) return cache[i] + (lba % 8) * SECTOR;
    return flash_ptr(DRIVE_OFFSET + lba * SECTOR);
}

static void sector_write(uint32_t lba, const uint8_t *data) {
    if (lba >= NSECT) return;
    int b = lba / 8, i = slot_find(b);
    if (i < 0) {                                       // victim: empty, else a data block, else the oldest
        int v = -1;
        for (int k = 0; k < SLOTS && v < 0; k++) if (slot_blk[k] < 0) v = k;
        if (v < 0) {
            uint32_t best = UINT32_MAX;
            for (int k = 0; k < SLOTS; k++)
                if ((uint32_t)slot_blk[k] >= meta_blocks && slot_used[k] < best) { best = slot_used[k]; v = k; }
        }
        if (v < 0) {
            uint32_t best = UINT32_MAX;
            for (int k = 0; k < SLOTS; k++) if (slot_used[k] < best) { best = slot_used[k]; v = k; }
        }
        slot_flush(v);
        memcpy(cache[v], flash_ptr(DRIVE_OFFSET + b * BLK), BLK);
        slot_blk[v] = b;
        i = v;
    }
    memcpy(cache[i] + (lba % 8) * SECTOR, data, SECTOR);
    slot_dirty[i] = true; any_dirty = true;
    slot_used[i] = ++use_count;
}

// A 4 KB work buffer (teletext index writer): the cache is written back and emptied first.
uint8_t *drive_borrow_buffer(void) {
    drive_flush();
    for (int i = 0; i < SLOTS; i++) slot_blk[i] = -1;
    return cache[0];
}

// ---------- FAT12 / FAT16 ----------
static struct {
    bool ok, fat16;
    uint32_t spc, fat_start, nfats, fat_secs, root_start, root_entries, data_start, nclusters;
} fs;

static uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | (uint32_t)rd16(p + 2) << 16; }

static bool fs_mount(void) {
    const uint8_t *b = sector_ptr(0);
    fs.ok = false;
    if (b[510] != 0x55 || b[511] != 0xAA || rd16(b + 11) != SECTOR) return false;
    fs.spc = b[13];
    fs.fat_start = rd16(b + 14);
    fs.nfats = b[16];
    fs.root_entries = rd16(b + 17);
    uint32_t total = rd16(b + 19) ? rd16(b + 19) : rd32(b + 32);
    fs.fat_secs = rd16(b + 22);
    if (!fs.spc || !fs.nfats || !fs.fat_secs || total > NSECT) return false;
    fs.root_start = fs.fat_start + fs.nfats * fs.fat_secs;
    fs.data_start = fs.root_start + (fs.root_entries * 32 + SECTOR - 1) / SECTOR;
    if (fs.spc & (fs.spc - 1) || fs.data_start + fs.spc > total) return false;
    fs.nclusters = (total - fs.data_start) / fs.spc;
    fs.fat16 = fs.nclusters >= 4085;
    if (fs.nclusters > 65524 || fs.fat_secs * SECTOR * 2 / (fs.fat16 ? 4 : 3) < fs.nclusters + 2)
        return false;                                  // not FAT12/16, or the FAT is too short
    meta_blocks = (fs.data_start + 7) / 8;
    fs.ok = true;
    return true;
}

static uint16_t fat_get(uint16_t c) {
    if (fs.fat16) {
        uint32_t o = c * 2;
        return rd16(sector_ptr(fs.fat_start + o / SECTOR) + o % SECTOR);
    }
    uint32_t o = c + c / 2;
    uint8_t lo = sector_ptr(fs.fat_start + o / SECTOR)[o % SECTOR];
    uint8_t hi = sector_ptr(fs.fat_start + (o + 1) / SECTOR)[(o + 1) % SECTOR];
    uint16_t v = lo | hi << 8;
    return (c & 1) ? v >> 4 : v & 0xFFF;
}

static bool fat_end(uint16_t c) { return c < 2 || c >= (fs.fat16 ? 0xFFF8 : 0xFF8); }

static void sector_patch(uint32_t lba, uint32_t ofs, uint8_t v) {
    static uint8_t s[SECTOR];
    memcpy(s, sector_ptr(lba), SECTOR);
    s[ofs] = v;
    sector_write(lba, s);
}

static void fat_set(uint16_t c, uint16_t v) {
    for (uint32_t k = 0; k < fs.nfats && fs.fat16; k++) {
        uint32_t o = c * 2, lba = fs.fat_start + k * fs.fat_secs + o / SECTOR;
        sector_patch(lba, o % SECTOR, v & 0xFF);
        sector_patch(lba, o % SECTOR + 1, v >> 8);
    }
    for (uint32_t k = 0; k < fs.nfats && !fs.fat16; k++) {
        uint32_t base = fs.fat_start + k * fs.fat_secs, o = c + c / 2;
        uint8_t lo = sector_ptr(base + o / SECTOR)[o % SECTOR];
        uint8_t hi = sector_ptr(base + (o + 1) / SECTOR)[(o + 1) % SECTOR];
        uint16_t w = lo | hi << 8;
        w = (c & 1) ? (w & 0x000F) | (v << 4) : (w & 0xF000) | (v & 0xFFF);
        sector_patch(base + o / SECTOR, o % SECTOR, w & 0xFF);
        sector_patch(base + (o + 1) / SECTOR, (o + 1) % SECTOR, w >> 8);
    }
}

// Root directory walk with long file names (LFN entries before their 8.3 entry).
void drive_list(bool (*fn)(const drive_file_t *f, void *ctx), void *ctx) {
    if (!fs.ok) return;
    char lfn[64]; bool have_lfn = false, lfn_long = false;   // lfn_long: did not fit, use the 8.3 name
    uint32_t lfn_first = 0;
    for (uint32_t i = 0; i < fs.root_entries; i++) {
        const uint8_t *e = sector_ptr(fs.root_start + i * 32 / SECTOR) + (i * 32) % SECTOR;
        if (e[0] == 0) break;
        if (e[0] == 0xE5) { have_lfn = false; continue; }
        if (e[11] == 0x0F) {                                   // long name part
            int seq = (e[0] & 0x1F) - 1;
            if (e[0] & 0x40) { memset(lfn, 0, sizeof lfn); have_lfn = true; lfn_long = false; lfn_first = i; }
            static const uint8_t pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
            for (int k = 0; k < 13; k++) {
                int idx = seq * 13 + k;
                uint16_t ch = rd16(e + pos[k]);
                if (!ch || ch == 0xFFFF) continue;
                if (idx < (int)sizeof lfn - 1) lfn[idx] = ch < 0x80 ? ch : '?';
                else lfn_long = true;
            }
            continue;
        }
        if (e[11] & 0x18) { have_lfn = false; continue; }      // volume label, directory
        drive_file_t f;
        f.cluster = rd16(e + 26);
        f.size = rd32(e + 28);
        f.dir_first = have_lfn ? lfn_first : i; f.dir_last = i;
        if (have_lfn && lfn[0] && !lfn_long) { strncpy(f.name, lfn, sizeof f.name - 1); f.name[sizeof f.name - 1] = 0; }
        else {
            int n = 0;
            for (int k = 0; k < 8 && e[k] != ' '; k++) f.name[n++] = e[k];
            if (e[8] != ' ') { f.name[n++] = '.'; for (int k = 8; k < 11 && e[k] != ' '; k++) f.name[n++] = e[k]; }
            f.name[n] = 0;
        }
        have_lfn = false;
        if (!fn(&f, ctx)) return;
    }
}

struct find_ctx { const char *name; drive_file_t *out; bool found; };
static bool find_fn(const drive_file_t *f, void *c) {
    struct find_ctx *x = c;
    if (strcasecmp(f->name, x->name)) return true;
    *x->out = *f; x->found = true;
    return false;
}

bool drive_find(const char *name, drive_file_t *f) {
    struct find_ctx x = { name, f, false };
    drive_list(find_fn, &x);
    return x.found;
}

// Delete a root directory file: free its cluster chain, mark its entries 0xE5, write back to flash.
// The computer's own view of the drive is stale afterwards: use it just before a restart
// (BOOTSEL.TXT), or at power-up before USB starts.
void drive_delete(const drive_file_t *f) {
    if (!fs.ok) return;
    uint16_t c = f->cluster;
    for (uint32_t n = 0; !fat_end(c) && c < fs.nclusters + 2 && n < fs.nclusters; n++) {
        uint16_t next = fat_get(c);
        fat_set(c, 0);
        c = next;
    }
    for (uint32_t i = f->dir_first; i <= f->dir_last && i < fs.root_entries; i++)
        sector_patch(fs.root_start + i * 32 / SECTOR, (i * 32) % SECTOR, 0xE5);
    drive_flush();
}

void drive_open(drive_reader_t *r, const drive_file_t *f) {
    r->cluster = f->cluster; r->pos = 0; r->size = f->size; r->in_cluster = 0;
}

int drive_getc(drive_reader_t *r) {
    if (r->pos >= r->size || fat_end(r->cluster) || r->cluster >= fs.nclusters + 2) return -1;
    if (r->pos >= fs.nclusters * fs.spc * SECTOR) return -1;   // looped chain (e.g. read mid-save)
    uint32_t cbytes = fs.spc * SECTOR;
    uint32_t lba = fs.data_start + (r->cluster - 2) * fs.spc + r->in_cluster / SECTOR;
    int c = sector_ptr(lba)[r->in_cluster % SECTOR];
    r->pos++;
    if (++r->in_cluster == cbytes) { r->in_cluster = 0; r->cluster = fat_get(r->cluster); }
    return c;
}

uint32_t drive_cluster_bytes(void) { return fs.spc * SECTOR; }

int drive_read(const drive_file_t *f, char *buf, int max) {
    drive_reader_t r; drive_open(&r, f);
    int n = 0, c;
    while (n < max - 1 && (c = drive_getc(&r)) >= 0) buf[n++] = c;
    buf[n] = 0;
    return n;
}

// ---------- Our own format and the default files ----------
static const char DEF_VERSION[] =
    "pico5644 firmware " PICO5644_VERSION " (" PICO5644_BUILD "), built " PICO5644_DATE "\r\n"
    "https://github.com/hatanart/pico5644\r\n"
    "(Written by the firmware at power-up; editing it changes nothing.)\r\n";

static const char DEF_CLOCK[] =
    "# Set the clock: replace the line below with the date and time, then save.\r\n"
    "# Format: YYYY-MM-DD HH:MM:SS (24 h), e.g. 2026-11-30 17:25:00\r\n"
    "# The clock runs from the moment you save. After power-off it starts at 00:00:00.\r\n"
    "YYYY-MM-DD HH:MM:SS\r\n";
static const char DEF_SETTINGS[] =
    "# PICO5644 settings. Lines starting with # are ignored. A wrong value keeps the default.\r\n"
    "# Delete this file to get the defaults back (it is recreated at the next power-up).\r\n"
    "#\r\n"
    "# Text in the test cards, centred: PM5644 upper box (8 characters), lower box (12),\r\n"
    "# FuBK name box (13). Empty = empty box. In FuBK a space in the middle place shows the\r\n"
    "# centre line, e.g. YLE TV1. Characters: A-Z 0-9 ' % & ( ) + , - . : \xC3\x84 \xC3\x96 \xC3\x9C \xC3\x98 \xC3\x86 \xC3\x80 \xC3\x81 \xC3\x82 "
    "\xC3\x89 \xC3\x88 \xC3\x8A \xC3\x8E \xC3\x8F \xC3\x94 \xC3\x9B \xC3\x91 \xC3\x9F\r\n"
    "text_upper=PICO5644\r\n"
    "text_lower=TEST PATTERN\r\n"
    "text_fubk=PICO 5644\r\n"
    "#\r\n"
    "# Sync on all RGB outputs (RGB mode), for monitors that sync on green.\r\n"
    "# SCART TVs: keep off and use the CSYNC output.\r\n"
    "rgb_sync=off\r\n"
    "# 1 kHz test tone on the audio outputs: on / off, level 0..100 %\r\n"
    "audio=on\r\n"
    "audio_level=50\r\n"
    "# Teletext (625 lines) and closed captions (525 lines): on / off. Both off (and wss / cgms off)\r\n"
    "# = nothing but sync and black above the picture, e.g. when setting up height on an old TV.\r\n"
    "teletext=on\r\n"
    "captions=on\r\n"
    "# Teletext order. serial: page after page through all magazines, as Ceefax (a TV searching\r\n"
    "# for a page counts through every number). parallel: the magazines at the same time (the\r\n"
    "# counter rolls within the magazine you are searching).\r\n"
    "teletext_mode=serial\r\n"
    "# The DIP switches can be replaced here. off = the switch decides, anything else bypasses it.\r\n"
    "# output (SW1, SW2): composite, s-video, component, rgb (or 0..3)\r\n"
    "output=off\r\n"
    "# standard (SW3): pal, pal-n (625 lines); ntsc, ntsc-443, pal-m, pal-60, ntsc-j (525 lines).\r\n"
    "# ntsc-j = NTSC as in Japan: black at 0 IRE (no 7.5 IRE setup).\r\n"
    "# With off, SW3 decides: PAL or NTSC.\r\n"
    "# standard=all: tour of all of them on the PM5644 card, the boxes name the one on air.\r\n"
    "# Next one with the BOOTSEL button, or every standard_cycle seconds (0 = button only).\r\n"
    "standard=off\r\n"
    "standard_cycle=0\r\n"
    "# Patterns (numbers start at 0):\r\n"
    "#  0 PM5644                           9 green field\r\n"
    "#  1 FuBK (625) / SMPTE bars (525)   10 blue field\r\n"
    "#  2 crosshatch                      11 black field\r\n"
    "#  3 dots                            12 multiburst\r\n"
    "#  4 circles                         13 overscan markers\r\n"
    "#  5 colour bars                     14 white window\r\n"
    "#  6 greyscale + PLUGE               15 multiburst without burst\r\n"
    "#  7 white field                     16 picture (non-interlaced)\r\n"
    "#  8 red field\r\n"
    "# start_pattern (SW4): pattern at power-up, 0..16. With off, SW4 decides\r\n"
    "# (OFF = PM5644, ON = FuBK / SMPTE bars). Flipping SW4 or pressing BOOTSEL still changes it.\r\n"
    "start_pattern=off\r\n"
    "# Patterns the BOOTSEL button skips, per standard, for example 3,5,7-10 (none = show all).\r\n"
    "# A hidden start pattern (SW4 or start_pattern) is still shown at power-up.\r\n"
    "hide_pattern_pal=none\r\n"
    "hide_pattern_ntsc=none\r\n"
    "# Name sent in teletext packet 8/30 (TVs show it as the channel name), 20 characters\r\n"
    "station=PICO5644 TEST CARD\r\n"
    "#\r\n"
    "# Widescreen signalling (625 lines, line 23): off, 4:3, 14:9-letterbox, 14:9-letterbox-top,\r\n"
    "# 16:9-letterbox, 16:9-letterbox-top, >16:9-letterbox, 14:9-full, 16:9-full\r\n"
    "wss=off\r\n"
    "# WSS flags (on / off): film mode (else camera), Colour Plus, helper signals, teletext\r\n"
    "# subtitles, surround sound, copyright asserted, copying restricted\r\n"
    "wss_film=off\r\n"
    "wss_colour_plus=off\r\n"
    "wss_helper=off\r\n"
    "wss_teletext_subtitles=off\r\n"
    "# open subtitles: off, inside (the picture), outside\r\n"
    "wss_open_subtitles=off\r\n"
    "wss_surround=off\r\n"
    "wss_copyright=off\r\n"
    "wss_copy_restricted=off\r\n"
    "#\r\n"
    "# CGMS-A copy protection (525 lines, lines 20 / 283): off, copy-free, copy-once,\r\n"
    "# copy-no-more, copy-never. Aspect flag: 4:3 or 16:9\r\n"
    "cgms=off\r\n"
    "cgms_aspect=4:3\r\n"
    "#\r\n"
    "# Fine tuning (0 = factory): subcarrier frequency in ppm (-500..500), subcarrier phase in\r\n"
    "# degrees, chroma delay 0 / 4 / 8 clocks, picture shift in samples (-16..16, even; + = right)\r\n"
    "subcarrier_ppm=0\r\n"
    "subcarrier_phase=0\r\n"
    "chroma_delay=0\r\n"
    "h_shift=0\r\n"
    "# Picture page (non-interlaced) only: lines up (-) / down (+), -8..8, and field length\r\n"
    "# (PAL 310..316, default 312; NTSC 258..266, default 261)\r\n"
    "picture_v_shift_pal=0\r\n"
    "picture_v_shift_ntsc=0\r\n"
    "picture_field_lines_pal=312\r\n"
    "picture_field_lines_ntsc=261\r\n"
    "#\r\n"
    "# Sync outputs for VGA / 15 kHz monitors, 3.3 V: HSYNC on GP26 (Pico pin 31), VSYNC on GP27\r\n"
    "# (pin 32), composite sync on GP28 (pin 34). Polarity: negative (low = sync) or positive\r\n"
    "hsync_polarity=negative\r\n"
    "vsync_polarity=negative\r\n"
    "csync_ttl_polarity=negative\r\n"
    "#\r\n"
    "# Output level trim in percent, -7.5..+7.5 (all outputs; 0 = nominal 1 V)\r\n"
    "output_gain=0\r\n"
    "# Component (YPbPr) colour difference levels: 700 (EBU / SMPTE), betacam (1000 mV), mii (648 mV);\r\n"
    "# component_setup=on adds the 7.5 IRE pedestal on Y\r\n"
    "component_levels=700\r\n"
    "component_setup=off\r\n"
    "#\r\n"
    "# Snow: an old TV with no station (non-interlaced noise, no colour, hiss instead of the tone),\r\n"
    "# e.g. for film and stage props. While on, the BOOTSEL button and SW4 change nothing; teletext\r\n"
    "# and wss keep their own settings (turn them off for a real \"no station\").\r\n"
    "snow=off\r\n"
    "#\r\n"
    "# Expert: ADV7391 register overrides on top of everything else, comma separated:\r\n"
    "#   reg=value (set), reg|bits (OR), reg&mask (AND); hex 0x.. or decimal.\r\n"
    "#   Example: adv_regs=0x84|0x40   (the encoder's own colour bars)\r\n"
    "adv_regs=\r\n";

// Our format: FAT16, 1 sector per cluster, 2048 root entries (128 sectors: ~900 long-named files), 2 FATs.
#define ROOT_ENTRIES 2048
#define ROOT_SECS (ROOT_ENTRIES * 32 / SECTOR)
static uint32_t fat_size(void) {
    uint32_t fsz = 1;
    for (int i = 0; i < 4; i++) fsz = ((NSECT - 1 - ROOT_SECS - 2 * fsz) + 2) * 2 / SECTOR + 1;
    return fsz;
}

// Our FATs still in place (only the boot sector is broken)? Both copies start with the media
// byte F8 and FF FF FF, and their first sectors match.
static bool our_fats_intact(void) {
    const uint8_t *a = sector_ptr(1), *b = sector_ptr(1 + fat_size());
    return a[0] == 0xF8 && a[1] == 0xFF && a[2] == 0xFF && a[3] == 0xFF && !memcmp(a, b, SECTOR);
}

// boot_only: rewrite just the boot sector of our format, keeping the FATs, directory and files.
static void format_disk(bool boot_only) {
    uint32_t root = ROOT_SECS, fsz = fat_size();
    static uint8_t s[SECTOR];
    memset(s, 0, SECTOR);
    static const uint8_t head[11] = { 0xEB, 0x3C, 0x90, 'M', 'S', 'W', 'I', 'N', '4', '.', '1' };
    memcpy(s, head, 11);
    s[11] = 0x00; s[12] = 0x02;                                 // 512 bytes per sector
    s[13] = 1;                                                  // sectors per cluster
    s[14] = 1; s[15] = 0;                                       // reserved sectors
    s[16] = 2;                                                  // FATs
    s[17] = ROOT_ENTRIES & 0xFF; s[18] = ROOT_ENTRIES >> 8;
    s[19] = NSECT & 0xFF; s[20] = NSECT >> 8;
    s[21] = 0xF8;
    s[22] = fsz & 0xFF; s[23] = fsz >> 8;
    s[24] = 32; s[26] = 2;                                      // sectors per track, heads
    s[36] = 0x80; s[38] = 0x29;
    s[39] = 0x44; s[40] = 0x56; s[41] = 0x44; s[42] = 0x56;     // serial
    memcpy(s + 43, "PICO5644   FAT16   ", 19);
    s[510] = 0x55; s[511] = 0xAA;
    sector_write(0, s);
    if (boot_only) { drive_flush(); fs_mount(); return; }
    memset(s, 0, SECTOR);
    for (uint32_t lba = 1; lba < 1 + 2 * fsz + root; lba++) sector_write(lba, s);
    s[0] = 0xF8; s[1] = 0xFF; s[2] = 0xFF; s[3] = 0xFF;          // FAT16 entries 0 and 1
    sector_write(1, s); sector_write(1 + fsz, s);
    memset(s, 0, SECTOR);                                       // volume label entry
    memcpy(s, "PICO5644   ", 11); s[11] = 0x08;
    sector_write(1 + 2 * fsz, s);
    drive_flush();
    fs_mount();
}

// Create an 8.3 file (name already in "NAME    EXT" form) in contiguous free clusters.
static void create_file(const char name83[11], const char *data, uint32_t len, uint8_t attr) {
    uint32_t need = (len + SECTOR * fs.spc - 1) / (SECTOR * fs.spc);
    uint16_t first = 0;
    for (uint16_t c = 2, run = 0; c < fs.nclusters + 2; c++) {        // first free run
        if (fat_get(c)) { run = 0; continue; }
        if (++run == need) { first = c - need + 1; break; }
    }
    if (!first && need) return;
    static uint8_t s[SECTOR];
    for (uint32_t i = 0; i < need; i++) {
        for (uint32_t k = 0; k < fs.spc; k++) {
            uint32_t o = (i * fs.spc + k) * SECTOR;
            memset(s, 0, SECTOR);
            if (o < len) memcpy(s, data + o, len - o < SECTOR ? len - o : SECTOR);
            sector_write(fs.data_start + (first - 2 + i) * fs.spc + k, s);
        }
        fat_set(first + i, i + 1 < need ? first + i + 1 : 0xFFFF);
    }
    for (uint32_t i = 0; i < fs.root_entries; i++) {                   // free directory entry
        uint32_t lba = fs.root_start + i * 32 / SECTOR, o = (i * 32) % SECTOR;
        const uint8_t *e = sector_ptr(lba) + o;
        if (e[0] != 0 && e[0] != 0xE5) continue;
        memcpy(s, sector_ptr(lba), SECTOR);
        memset(s + o, 0, 32);
        memcpy(s + o, name83, 11);
        s[o + 11] = attr;                                              // 0x20 archive, 0x08 label
        s[o + 16] = 0x21; s[o + 24] = 0x21;                            // dates: 1980-01-01
        s[o + 26] = need ? first & 0xFF : 0; s[o + 27] = need ? first >> 8 : 0;
        s[o + 28] = len & 0xFF; s[o + 29] = len >> 8; s[o + 30] = len >> 16;
        sector_write(lba, s);
        return;
    }
}

// A volume label entry in the root directory (Windows' full format zeroes it with everything else).
static bool has_label(void) {
    for (uint32_t i = 0; i < fs.root_entries; i++) {
        const uint8_t *e = sector_ptr(fs.root_start + i * 32 / SECTOR) + (i * 32) % SECTOR;
        if (e[0] == 0) return false;                                   // end of the directory
        if (e[0] != 0xE5 && (e[11] & 0x0F) != 0x0F && (e[11] & 0x08)) return true;
    }
    return false;
}

// VERSION.TXT: the running firmware's, plus a line from the caller (the encoder's revision); rewritten
// only when it differs (an update, another board's chip). Called once the encoder has answered.
void drive_write_version(const char *extra) {
    static char want[sizeof DEF_VERSION + 96], cur[sizeof want + 16];
    int w = snprintf(want, sizeof want, "%s%s", DEF_VERSION, extra);
    if (w >= (int)sizeof want) w = sizeof want - 1;
    drive_file_t f;
    int n = drive_find("VERSION.TXT", &f) ? drive_read(&f, cur, sizeof cur) : -1;
    if (n != w || memcmp(cur, want, n)) {
        if (n >= 0) drive_delete(&f);
        create_file("VERSION TXT", want, w, 0x20);
        drive_flush();
    }
}

void drive_init(void) {
    if (!fs_mount() && our_fats_intact()) format_disk(true);   // repair a broken boot sector
    if (!fs_mount()) format_disk(false);
    // FAT entries 0 and 1 (media byte F8, end marker): back if zeroed (a full format's zero-fill)
    if (!fat_get(0)) fat_set(0, fs.fat16 ? 0xFFF8 : 0xFF8);
    if (!fat_get(1)) fat_set(1, fs.fat16 ? 0xFFFF : 0xFFF);
    if (!has_label()) create_file("PICO5644   ", NULL, 0, 0x08);
    drive_file_t f;
    {
        if (!drive_find("CLOCK.TXT", &f))    create_file("CLOCK   TXT", DEF_CLOCK, sizeof DEF_CLOCK - 1, 0x20);
        if (!drive_find("SETTINGS.TXT", &f)) create_file("SETTINGSTXT", DEF_SETTINGS, sizeof DEF_SETTINGS - 1, 0x20);
    }
    drive_flush();
    // Erase the free space now, before the video starts: 4 KB blocks whose sectors are all free
    // clusters (runs of 16 at once). Copying onto it later needs no erases.
    if (!fs.ok) return;
    uint32_t first = (fs.data_start + 7) / 8, last = NSECT / 8;      // whole 4 KB blocks in the data area
    for (uint32_t b = first; b < last;) {
        uint32_t run = 0;
        while (b + run < last) {
            bool free = true;
            for (uint32_t k = 0; k < 8 && free; k++) {
                uint32_t c = (8 * (b + run) + k - fs.data_start) / fs.spc + 2;
                if (c >= fs.nclusters + 2 || fat_get(c)) free = false;
            }
            if (!free) break;
            run++;
        }
        if (run) flash_preerase(DRIVE_OFFSET + b * BLK, run * BLK);
        b += run + 1;
    }
}

// ---------- USB ----------
void drive_usb_start(void) { tud_init(BOARD_TUD_RHPORT); }

bool drive_busy(void) { return changes_pending; }

uint32_t drive_last_write_ms(void) { return changed_ms; }

bool drive_take_changes(void) {
    if (!changes_pending || to_ms_since_boot(get_absolute_time()) - changed_ms < SETTLE_MS) return false;
    drive_flush();
    fs_mount();
    changes_pending = false;
    return true;
}

void drive_task(void) {
    tud_task();
    if (any_dirty && to_ms_since_boot(get_absolute_time()) - last_write_ms > WRITEBACK_MS) drive_flush();
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8], uint8_t product_id[16], uint8_t product_rev[4]) {
    (void)lun;
    memcpy(vendor_id, "PICO5644", 8);
    memcpy(product_id, "Test pattern    ", 16);
    memset(product_rev, ' ', 4);
    memcpy(product_rev, PICO5644_VERSION, strlen(PICO5644_VERSION) < 4 ? strlen(PICO5644_VERSION) : 4);
}

bool tud_msc_test_unit_ready_cb(uint8_t lun) { (void)lun; return true; }

void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size) {
    (void)lun; *block_count = NSECT; *block_size = SECTOR;
}

bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject) {
    (void)lun; (void)power_condition; (void)start; (void)load_eject;
    drive_flush();
    return true;
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize) {
    (void)lun;
    if (lba >= NSECT) return -1;
    memcpy(buffer, sector_ptr(lba) + offset, bufsize);
    return bufsize;
}

bool tud_msc_is_writable_cb(uint8_t lun) { (void)lun; return true; }

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize) {
    if (lba >= NSECT) return -1;
    static uint8_t s[SECTOR];
    memcpy(s, sector_ptr(lba), SECTOR);
    memcpy(s + offset, buffer, bufsize);
    if (lba == 0) {                                        // the layout table and 55 AA stay ours
        const uint8_t *cur = sector_ptr(0);
        if (memcmp(s + 11, cur + 11, 36 - 11) || memcmp(s + 510, cur + 510, 2)) {
            tud_msc_set_sense(lun, SCSI_SENSE_DATA_PROTECT, 0x27, 0x00);   // write protected
            return -1;
        }
    }
    sector_write(lba, s);
    last_write_ms = changed_ms = to_ms_since_boot(get_absolute_time());
    changes_pending = true;
    return bufsize;
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const scsi_cmd[16], void *buffer, uint16_t bufsize) {
    (void)buffer; (void)bufsize;
    switch (scsi_cmd[0]) {
    case 0x1E: return 0;                                   // prevent / allow medium removal
    case 0x35: drive_flush(); return 0;                    // synchronize cache
    default:
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
        return -1;
    }
}

// ---------- Descriptors ----------
static const tusb_desc_device_t desc_device = {
    .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE, .bcdUSB = 0x0200,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x1209, .idProduct = 0x0001,               // pid.codes test PID: development only
    .bcdDevice = PICO5644_BCD, .iManufacturer = 1, .iProduct = 2, .iSerialNumber = 3, .bNumConfigurations = 1 };

const uint8_t *tud_descriptor_device_cb(void) { return (const uint8_t *)&desc_device; }

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_MSC_DESC_LEN)
static const uint8_t desc_config[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, CONFIG_TOTAL_LEN, 0x00, 100),
    TUD_MSC_DESCRIPTOR(0, 0, 0x01, 0x81, 64),
};
const uint8_t *tud_descriptor_configuration_cb(uint8_t index) { (void)index; return desc_config; }

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    static uint16_t d[32];
    static const char *const str[] = { "", "PICO5644", "PM5644 test pattern generator", NULL };
    static char serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];   // RP2350: chip ID from OTP, 16 hex digits
    int n;
    if (index == 0) { d[1] = 0x0409; n = 1; }
    else {
        if (index >= sizeof str / sizeof str[0]) return NULL;
        const char *s = str[index];
        if (index == 3) { pico_get_unique_board_id_string(serial, sizeof serial); s = serial; }
        n = strlen(s);
        if (n > 31) n = 31;
        for (int i = 0; i < n; i++) d[1 + i] = s[i];
    }
    d[0] = (TUSB_DESC_STRING << 8) | (2 * n + 2);
    return d;
}
