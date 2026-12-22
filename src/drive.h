// USB drive: a small FAT12 disk in the Pico's flash, shown to the computer over USB (mass storage).
// The computer reads and writes it; the firmware reads the files (CLOCK.TXT,
// SETTINGS.TXT, vbit.conf, *.tti) when the computer has stopped writing for a moment.
// Flash is written while the video keeps running: the video IRQ and all DMA use RAM only, and
// every other interrupt is held off during each erase / program (see drive.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define DRIVE_OFFSET   0x0E0000u        // flash offset of the disk: the rest of the 4 MB flash
#define DRIVE_BYTES    0x320000u        // 3.125 MB (firmware below 0x0C0000, teletext index 0x0C0000)

typedef struct {                        // a file on the disk (read-only view)
    uint16_t cluster;                   // first cluster
    uint32_t size;
    char name[64];                      // long name if there is one, else 8.3 ("NAME.EXT")
    uint16_t dir_first, dir_last;       // its root directory entries (long name parts .. 8.3 entry)
} drive_file_t;

typedef struct {                        // sequential reader over a file's clusters
    uint16_t cluster;
    uint32_t pos, size, in_cluster;
} drive_reader_t;

void drive_init(void);                  // check / format the disk, create missing default files
void drive_usb_start(void);
void drive_write_version(const char *extra);   // VERSION.TXT + extra line; before drive_usb_start
void drive_task(void);                  // USB work + write-back; call often from the main loop
bool drive_take_changes(void);          // true once after the computer has stopped writing
bool drive_busy(void);                  // the computer has written and not yet settled
uint32_t drive_last_write_ms(void);     // when the computer last wrote (ms since power-up)
void drive_set_write_hook(void (*fn)(void));   // called after every flash write
void drive_flush(void);                 // write the cached block to flash
uint8_t *drive_borrow_buffer(void);     // the 4 KB cache as a work buffer (no USB meanwhile)

// Files in the root directory. drive_list calls fn for each file; return false to stop.
void drive_list(bool (*fn)(const drive_file_t *f, void *ctx), void *ctx);
bool drive_find(const char *name, drive_file_t *f);                   // case-insensitive
void drive_delete(const drive_file_t *f);                             // free its clusters, mark it deleted, write to flash
int drive_read(const drive_file_t *f, char *buf, int max);            // whole (small) file
void drive_open(drive_reader_t *r, const drive_file_t *f);
int drive_getc(drive_reader_t *r);                                    // -1 at the end
uint32_t drive_cluster_bytes(void);

// Safe flash writes (whole 4 KB sectors, offsets from the start of flash). Video keeps running.
void flash_write_sector(uint32_t offset, const uint8_t *data);        // 4 KB: program (erase only if needed)
void flash_preerase(uint32_t offset, uint32_t len);                    // erase where not blank (before video)
const uint8_t *flash_ptr(uint32_t offset);                            // read through XIP
