// Teletext from the .tti files on the USB drive, sent straight from the files.
// ttxc_index() writes an index (where each page / subpage starts in which file) to flash; two
// index areas take turns, so the old index stays on air while the new one is written. Packets are
// made on the fly from the file lines (ttxc_packet). Editing one file re-indexes in about a second
// and the other pages keep going.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "drive.h"

#define INDEX_OFFSET 0x0C0000u              // 2 x 64 KB in flash, below the drive
#define INDEX_BYTES  0x010000u
#define TTXC_MAGIC   0x34444E49u            // "IND4" (with titles, initial page, network ID, PF coding)

typedef struct {
    uint32_t magic, gen;                    // generation: the newest valid area is the active one
    uint32_t hash;                          // of the .tti files and vbit.conf (names, sizes, clusters, contents)
    uint16_t npages, nsubs;
    uint8_t tmpl[32];                       // header template (markers as ttx_blob.h), from vbit.conf
    uint8_t status[20];                     // vbit.conf status_display (sent in packet 8/30)
    uint16_t init_page, init_sub;           // vbit.conf initial_teletext_page (8/30): mpp, subcode
    uint16_t ni, pad;                       // vbit.conf network_identification_code (8/30)
} ttxc_hdr_t;
// From byte 4096 of the area: npages x ( ttxc_page_t, nsub x ttxc_sub_t ), in directory order.
typedef struct { uint16_t page, nsub; uint8_t ct, cycles; uint16_t pad; uint32_t size; char title[12]; } ttxc_page_t;  // page: mpp; size: its file's; title: DE (TOP)
typedef struct { uint32_t pos; uint16_t cluster, subcode, ps, coding; } ttxc_sub_t; // file position after PN; coding: PF (0 = text)

#define TTXC_FIRST(h) ((const ttxc_page_t *)((const uint8_t *)(h) + 4096))
#define TTXC_NEXT(p)  ((const ttxc_page_t *)((const ttxc_sub_t *)((p) + 1) + (p)->nsub))
#define TTXC_SUB(p, k) ((const ttxc_sub_t *)((p) + 1) + (k))

const ttxc_hdr_t *ttxc_active(void);        // the current index, or NULL
void ttxc_prepare(void);                    // power-up: erase the spare index area (before the video)
uint32_t ttxc_hash(void (*yield)(void));    // fingerprint of the .tti files and vbit.conf
bool ttxc_index(uint32_t hash, void (*yield)(void));   // rebuild into the other area; false: no pages
typedef struct { drive_reader_t r, start; uint8_t phase, coding; } ttxc_iter_t;   // position in a subpage
void ttxc_open(const ttxc_page_t *p, const ttxc_sub_t *s, ttxc_iter_t *it);
bool ttxc_packet(ttxc_iter_t *it, int mag, uint8_t out[42]);     // next packet; false: end of subpage
