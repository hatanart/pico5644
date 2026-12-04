// Compiled teletext pages ("blob"): made by tools/make_ttx_pages.py (built-in pages) or by
// ttxc.c from the .tti files on the USB drive (stored in flash at STORE_OFFSET).
//
//   ttx_blob_t header, then at data_ofs: npages x
//     ttx_bpage_t, then nsub x ( ttx_bsub_t, npkt x 42 bytes (MRAG + 40), padding to 4 bytes )
//
// Header template: 32 characters; markers 0x81 page number (3), 0x82 / 0x83 / 0x84 hours /
// minutes / seconds (2 each), 0x85 day name (3), 0x86 month name (3), 0x87 day (2, leading 0),
// 0x88 day (2, leading space), 0x89 month (2), 0x8A year (2).
#pragma once
#include <stdint.h>

#define TTX_BLOB_MAGIC 0x32585454u           // "TTX2"

typedef struct {
    uint32_t magic, hash, data_ofs;
    uint16_t npages, nsubs;
    uint8_t tmpl[32];
    uint8_t status[20];                       // vbit.conf status_display (sent in packet 8/30)
} ttx_blob_t;

typedef struct { uint16_t page, nsub; uint8_t ct, cycles; uint16_t pad; } ttx_bpage_t;   // page: mpp
typedef struct { uint16_t subcode, ps, npkt, pad; } ttx_bsub_t;

#define TTX_SUB_BYTES(n) ((uint32_t)sizeof(ttx_bsub_t) + (((n) * 42u + 3u) & ~3u))
