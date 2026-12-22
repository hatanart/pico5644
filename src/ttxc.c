// Teletext from the .tti files on the USB drive (see ttxc.h). Same rules as tools/make_ttx_pages.py:
// subpages by PN, CT rotation, FL -> X/27/0, rows 1..25 as text, rows 26 / 28 / 27 (designation
// 4+) as Hamming 24/18 triplets. Packets go out in the order of the file's lines.
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>
#include "pico/stdlib.h"
#include "drive.h"
#include "ttxc.h"

#define LINE_MAX  200
#define FILE_SUBS 128                       // subpages per file (more are ignored)

static char line[LINE_MAX];

static const uint8_t HAM[16] = { 0x15, 0x02, 0x49, 0x5E, 0x64, 0x73, 0x38, 0x2F,
                                 0xD0, 0xC7, 0x8C, 0x9B, 0xA1, 0xB6, 0xFD, 0xEA };

static uint8_t par(uint8_t c) { c &= 0x7F; return c | ((__builtin_popcount(c) & 1) ? 0 : 0x80); }

static void ham2418(uint32_t v, uint8_t *out) {
    static const uint8_t pos[18] = { 3, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15, 17, 18, 19, 20, 21, 22, 23 };
    uint32_t w = 0;
    for (int i = 0; i < 18; i++) if (v >> i & 1) w |= 1u << (pos[i] - 1);
    for (int pb = 1; pb <= 16; pb <<= 1) {
        int n = 0;
        for (int b = 1; b < 24; b++) if ((b & pb) && b != pb && (w >> (b - 1) & 1)) n++;
        if (!(n & 1)) w |= 1u << (pb - 1);
    }
    if (!(__builtin_popcount(w) & 1)) w |= 1u << 23;
    out[0] = w; out[1] = w >> 8; out[2] = w >> 16;
}

// tti text -> 7-bit codes (ESC c = control code c - 0x40; 0x80..0x9F = control codes)
static int decode(const char *s, uint8_t *out, int max) {
    int n = 0;
    for (const uint8_t *p = (const uint8_t *)s; *p && n < max; p++) {
        if (*p == 0x1B && p[1]) { out[n++] = (p[1] - 0x40) & 0x7F; p++; }
        else out[n++] = (*p >= 0x80 && *p <= 0x9F) ? *p - 0x80 : *p & 0x7F;
    }
    return n;
}

static int hexval(const char *s, int n) {
    int v = 0;
    for (int i = 0; i < n && s[i]; i++) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) break;
        v = v * 16 + d;
    }
    return v;
}

static int readline(drive_reader_t *r, char *buf) {
    int n = 0, c;
    while ((c = drive_getc(r)) >= 0 && c != '\n') if (c != '\r' && n < LINE_MAX - 1) buf[n++] = c;
    buf[n] = 0;
    return (c < 0 && n == 0) ? -1 : n;
}


// ---------- vbit.conf ----------
static uint8_t ttxc_tmpl[32], ttxc_status[20];
static uint16_t ttxc_ipage, ttxc_isub, ttxc_ni;

static void header_template(void) {
    static const char def[] = "PICO5644 %%# %%a %d %%b\x03%H:%M:%S";
    static char t[LINE_MAX];
    strcpy(t, def);
    drive_file_t f;
    memset(ttxc_status, ' ', sizeof ttxc_status);
    ttxc_ipage = 0x100; ttxc_isub = 0x3F7F; ttxc_ni = 0;
    if (drive_find("vbit.conf", &f)) {
        drive_reader_t r; drive_open(&r, &f);
        while (readline(&r, line) >= 0) {
            if (!strncmp(line, "header_template=", 16)) strcpy(t, line + 16);
            if (!strncmp(line, "initial_teletext_page=", 22)) {      // PPP or PPP:SSSS (hex), as vbit2
                const char *v = line + 22;
                int l = strlen(v), mp = hexval(v, 3), sc = l >= 8 && v[3] == ':' ? hexval(v + 4, 4) : 0x3F7F;
                bool ok = l >= 3 && mp >= 0x100 && mp <= 0x8FF && (mp & 0xFF) != 0xFF && !(sc & 0xC080);
                for (int i = 0; i < 3 && i < l; i++) if (!isxdigit((unsigned char)v[i])) ok = false;
                if (ok) { ttxc_ipage = mp; ttxc_isub = sc; }
            }
            if (!strncmp(line, "network_identification_code=", 28)) {   // 4 hex digits, e.g. FA6F
                const char *v = line + 28;
                bool ok = strlen(v) >= 4;
                for (int i = 0; i < 4 && ok; i++) if (!isxdigit((unsigned char)v[i])) ok = false;
                if (ok) ttxc_ni = hexval(v, 4);
            }
            if (!strncmp(line, "status_display=", 15)) {
                uint8_t c[40]; int n = decode(line + 15, c, 40);
                for (int i = 0; i < n && i < 20; i++) ttxc_status[i] = c[i];
            }
        }
    }
    static uint8_t c[LINE_MAX];
    int n = decode(t, c, LINE_MAX), o = 0;
    static const struct { const char *tok; uint8_t m, len; } tk[] = {
        { "%%#", 0x81, 3 }, { "%%a", 0x85, 3 }, { "%%b", 0x86, 3 }, { "%H", 0x82, 2 }, { "%M", 0x83, 2 },
        { "%S", 0x84, 2 }, { "%d", 0x87, 2 }, { "%e", 0x88, 2 }, { "%m", 0x89, 2 }, { "%y", 0x8A, 2 } };
    for (int i = 0; i < n && o < 32;) {
        int k;
        for (k = 0; k < (int)(sizeof tk / sizeof tk[0]); k++) {
            int l = strlen(tk[k].tok), j;
            for (j = 0; j < l && i + j < n && c[i + j] == (uint8_t)tk[k].tok[j]; j++) ;
            if (j == l) {
                for (int q = 0; q < tk[k].len && o < 32; q++) ttxc_tmpl[o++] = tk[k].m;
                i += l;
                break;
            }
        }
        if (k == (int)(sizeof tk / sizeof tk[0])) ttxc_tmpl[o++] = c[i++];
    }
    while (o < 32) ttxc_tmpl[o++] = ' ';
}

// ---------- Index (flash, two areas) ----------
static const ttxc_hdr_t *area(int k) { return (const ttxc_hdr_t *)flash_ptr(INDEX_OFFSET + k * INDEX_BYTES); }

const ttxc_hdr_t *ttxc_active(void) {
    const ttxc_hdr_t *a = area(0), *b = area(1);
    bool va = a->magic == TTXC_MAGIC, vb = b->magic == TTXC_MAGIC;
    if (va && vb) return (int32_t)(b->gen - a->gen) > 0 ? b : a;
    return va ? a : vb ? b : NULL;
}

static uint8_t *wbuf;                       // 4 KB: the drive's cache block, borrowed
static uint32_t wpos, wsect, wbase;
static bool wfull;
static void (*yield_fn)(void);

static void wflush(void) {
    if (!wpos) return;
    if (wsect >= INDEX_BYTES / 4096) { wfull = true; wpos = 0; return; }
    memset(wbuf + wpos, 0xFF, 4096 - wpos);
    flash_write_sector(wbase + wsect * 4096, wbuf);
    wsect++; wpos = 0;
    if (yield_fn) yield_fn();
}

static void wput(const void *d, uint32_t n) {
    const uint8_t *p = d;
    while (n) {
        uint32_t k = 4096 - wpos < n ? 4096 - wpos : n;
        memcpy(wbuf + wpos, p, k);
        wpos += k; p += k; n -= k;
        if (wpos == 4096) wflush();
    }
}

static ttxc_sub_t fsubs[FILE_SUBS];         // one file's subpages
static uint16_t fpage[FILE_SUBS];
static ttxc_hdr_t hdr;

static bool index_fn(const drive_file_t *f, void *ctx) {
    (void)ctx;
    int l = strlen(f->name);
    if (l <= 4 || strcasecmp(f->name + l - 4, ".tti") || f->name[0] == '.') return true;
    drive_reader_t r; drive_open(&r, f);
    int ns = 0, ct = 8, cycles = 0, pf = 0;   // pf: the last PF coding (also before the first PN)
    bool pf_set = false;                      // this subpage has its own PF line
    ttxc_sub_t *cur = NULL;
    char title[12];
    memset(title, ' ', sizeof title);
    bool have_title = false;
    while (readline(&r, line) >= 0) {
        if (!have_title && !strncmp(line, "DE,", 3)) {                 // description: TOP title
            int n = 0;
            for (const char *t = line + 3; *t && n < 12; t++) title[n++] = (*t >= 0x20 && *t < 0x7F) ? *t : ' ';
            have_title = n > 0;
            continue;
        }
        if (!strncmp(line, "PN,", 3)) {
            if (ns == FILE_SUBS) { cur = NULL; continue; }
            cur = &fsubs[ns];
            fpage[ns++] = hexval(line + 3, 3);
            *cur = (ttxc_sub_t){ r.pos, r.cluster, strlen(line + 3) >= 5 ? hexval(line + 6, 2) : 0, 0x8000, pf };
            pf_set = false;
        } else if (!strncmp(line, "CT,", 3)) {
            ct = atoi(line + 3);
            const char *c = strchr(line + 3, ',');
            cycles = c && (c[1] == 'C' || c[1] == 'c');
        } else if (cur && !strncmp(line, "SC,", 3)) cur->subcode = hexval(line + 3, 4);
        else if (cur && !strncmp(line, "PS,", 3)) cur->ps = hexval(line + 3, 4);
        else if (!strncmp(line, "PF,", 3)) {           // PF,<function>,<coding> (vbit2): how rows 1..25 are coded
            pf = strlen(line) >= 6 ? hexval(line + 5, 1) & 7 : 0;
            if (cur) { cur->coding = pf; pf_set = true; }
        } else if (cur && !pf_set && !strncmp(line, "OL,28,", 6)) {   // X/28/0,2,3,4 without PF: coding from its first triplet
            uint8_t c[4];
            if (decode(line + 6, c, 4) == 4 && ((c[0] & 15) <= 4 && (c[0] & 15) != 1))
                cur->coding = (((c[1] & 0x3F) | (c[2] & 0x3F) << 6 | (c[3] & 0x3F) << 12) >> 4) & 7;
        }
    }
    for (int i = 0; i < ns;) {                       // consecutive subpages with the same number = a page
        int j = i;
        while (j < ns && fpage[j] == fpage[i]) j++;
        ttxc_page_t pg = { fpage[i], j - i, ct < 1 ? 1 : ct > 255 ? 255 : ct, cycles, 0, f->size, { 0 } };
        memcpy(pg.title, title, sizeof title);
        wput(&pg, sizeof pg);
        bool any_sc = false;                         // 1, 2, .. only if SC gives none (a real 0000 stays)
        for (int k = i; k < j; k++) if (fsubs[k].subcode) any_sc = true;
        for (int k = i; k < j; k++) {
            if (j - i > 1 && !any_sc) fsubs[k].subcode = k - i + 1;
            wput(&fsubs[k], sizeof fsubs[k]);
        }
        hdr.npages++; hdr.nsubs += j - i;
        i = j;
    }
    if (yield_fn) yield_fn();
    return !wfull;
}

static uint32_t hash_v;
static bool hash_fn(const drive_file_t *f, void *ctx) {
    int l = strlen(f->name);
    bool tti = l > 4 && !strcasecmp(f->name + l - 4, ".tti") && f->name[0] != '.';
    if (!tti && strcasecmp(f->name, "vbit.conf")) return true;
    uint32_t h = hash_v;
    for (const char *p = f->name; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    for (int i = 0; i < 4; i++) h = (h ^ (uint8_t)(f->size >> 8 * i)) * 16777619u;     // the index holds
    for (int i = 0; i < 2; i++) h = (h ^ (uint8_t)(f->cluster >> 8 * i)) * 16777619u;  // positions on the disk
    drive_reader_t r; drive_open(&r, f);
    int c;
    while ((c = drive_getc(&r)) >= 0) h = (h ^ c) * 16777619u;
    hash_v = h;
    void (*y)(void) = ctx;
    if (y) y();
    return true;
}

uint32_t ttxc_hash(void (*yield)(void)) {
    hash_v = 2166136261u;
    drive_list(hash_fn, (void *)yield);
    return hash_v;
}

void ttxc_prepare(void) {                    // power-up, before the video: erase the spare index area
    const ttxc_hdr_t *act = ttxc_active();
    int k = (act == area(0)) ? 1 : 0;
    flash_preerase(INDEX_OFFSET + k * INDEX_BYTES, INDEX_BYTES);
}

bool ttxc_index(uint32_t hash, void (*yield)(void)) {
    const ttxc_hdr_t *act = ttxc_active();
    int k = (act == area(0)) ? 1 : 0;              // write the area that is not on air
    wbase = INDEX_OFFSET + k * INDEX_BYTES;
    wbuf = drive_borrow_buffer();
    yield_fn = yield; wfull = false;
    memset(wbuf, 0xFF, 4096);
    flash_write_sector(wbase, wbuf);               // invalidate it first
    memset(&hdr, 0, sizeof hdr);
    header_template();
    memcpy(hdr.tmpl, ttxc_tmpl, 32); memcpy(hdr.status, ttxc_status, 20);
    hdr.init_page = ttxc_ipage; hdr.init_sub = ttxc_isub; hdr.ni = ttxc_ni;
    wpos = 0; wsect = 1;
    drive_list(index_fn, NULL);
    wflush();
    if (wfull || !hdr.npages) return false;
    hdr.magic = TTXC_MAGIC; hdr.gen = act ? act->gen + 1 : 1; hdr.hash = hash;
    memset(wbuf, 0xFF, 4096);
    memcpy(wbuf, &hdr, sizeof hdr);
    flash_write_sector(wbase, wbuf);               // header last: now this area is the active one
    return true;
}

// ---------- Packets on the fly ----------
void ttxc_open(const ttxc_page_t *p, const ttxc_sub_t *s, ttxc_iter_t *it) {
    drive_reader_t *r = &it->start;
    r->size = p->size; r->pos = s->pos; r->cluster = s->cluster;
    r->in_cluster = s->pos % drive_cluster_bytes();
    it->r = it->start;
    it->phase = 0;
    it->coding = s->coding;
}

static void mrag(uint8_t *p, int mag, int row) { p[0] = HAM[(mag & 7) | (row & 1) << 3]; p[1] = HAM[row >> 1]; }

// The subpage's lines are read three times: Fastext links (X/27/0, the first FL line), then the
// enhancement packets (X/27/4+, X/28, X/26), then the rows 1..25, so the links and enhancements
// arrive right after the header, before the rows, as decoders expect (and as vbit2 sends them).
// Row 1..25 bytes by the page's PF coding (ETS 300 706 9.4.2.1; in the file, coded values are
// chr(0x40 | value)). Missing bytes: spaces, HAM[0] or 0x7F triplet characters, as vbit2.
static void code_row(uint8_t *d, uint8_t *c, int n, int coding) {
    int z0 = 0;
    if (coding == 5) {                                // per packet: byte 0 gives this row's coding
        coding = n ? c[0] & 15 : 0;
        d[0] = HAM[coding]; z0 = 1;
        if (coding > 4) coding = 0;
    }
    switch (coding) {
    case 1: for (int z = z0; z < 40; z++) d[z] = z < n ? c[z] : ' '; break;           // 8-bit data
    case 2:                                                                             // 13 triplets
        for (int z = n; z < 40; z++) c[z] = 0x7F;
        if (!z0) d[0] = HAM[c[0] & 15];
        for (int t = 0; t < 13; t++)
            ham2418((c[1 + 3 * t] & 0x3F) | (c[2 + 3 * t] & 0x3F) << 6 | (uint32_t)(c[3 + 3 * t] & 0x3F) << 12, d + 1 + 3 * t);
        break;
    case 3: for (int z = z0; z < 40; z++) d[z] = HAM[z < n ? c[z] & 15 : 0]; break;    // Hamming 8/4
    case 4:                                                                             // AIT: 2 x (8 Hamming, 12 text)
        for (int z = z0; z < 40; z++) d[z] = (z % 20) < 8 ? HAM[z < n ? c[z] & 15 : 0] : par(z < n ? c[z] : ' ');
        break;
    default: for (int z = z0; z < 40; z++) d[z] = par(z < n ? c[z] : ' ');             // 7-bit text
    }
}

bool ttxc_packet(ttxc_iter_t *it, int mag, uint8_t out[42]) {
    static uint8_t c[80];
    for (;;) {
        if (readline(&it->r, line) < 0 || !strncmp(line, "PN,", 3)) {   // end of this subpage's lines
            if (it->phase >= 2) return false;
            it->phase++;
            it->r = it->start;
            continue;
        }
        uint8_t *d = out + 2;
        if (!strncmp(line, "FL,", 3)) {                              // X/27/0: 6 links, any subpage
            if (it->phase != 0) continue;
            const char *p = line + 3;
            int n = 0;
            d[n++] = HAM[0];
            for (int q = 0; q < 6; q++) {
                int l = p && *p ? hexval(p, 3) : 0x8FF;
                p = p ? strchr(p, ',') : NULL;
                if (p) p++;
                int m = (l >> 8) & 7, pg = l & 0xFF, rel = m ^ (mag & 7);
                d[n++] = HAM[pg & 15]; d[n++] = HAM[pg >> 4]; d[n++] = HAM[0xF];
                d[n++] = HAM[0x7 | (rel & 1) << 3]; d[n++] = HAM[0xF];
                d[n++] = HAM[0x3 | (rel >> 1 & 1) << 2 | (rel >> 2 & 1) << 3];
            }
            d[n++] = HAM[0xF]; d[n++] = 0; d[n++] = 0;
            mrag(out, mag, 27);
            it->phase = 1; it->r = it->start;                         // one link packet: on to phase 1
            return true;
        }
        if (it->phase == 0 || strncmp(line, "OL,", 3)) continue;
        int row = atoi(line + 3);
        const char *text = strchr(line + 3, ',');
        if (!text) continue;
        int n = decode(text + 1, c, 80);
        if (it->phase == 2 && row >= 1 && row <= 25) {
            code_row(d, c, n, it->coding);
        } else if (it->phase == 1 && (row == 26 || row == 28 || (row == 27 && n && (c[0] & 15) >= 4))) {
            for (int z = n; z < 40; z++) c[z] = 0x7F;
            d[0] = HAM[c[0] & 15];
            for (int t = 0; t < 13; t++)
                ham2418((c[1 + 3 * t] & 0x3F) | (c[2 + 3 * t] & 0x3F) << 6 | (uint32_t)(c[3 + 3 * t] & 0x3F) << 12, d + 1 + 3 * t);
        } else continue;
        mrag(out, mag, row);
        return true;
    }
}
