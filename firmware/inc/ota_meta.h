// SES V300: internal flash layout & fail-safe OTA metadata (EFR32FG22, 256 KiB = 32 x 8 KiB pages).
//   0x00000..0x03FFF ( 16 KiB): bootloader (sesoid_boot)
//   0x04000..0x05FFF (  8 KiB): OTA metadata page (each 64-bit word written at most once per erase)
//   0x06000..0x21FFF (112 KiB): Slot A (active firmware, max 14 pages = 114 688 B)
//   0x22000..0x3DFFF (112 KiB): Slot B (OTA staging / backup of previous working firmware)
//   0x3E000..0x3FFFF (  8 KiB): Scratch page for power-fail safe Slot A <-> Slot B swap
#ifndef OTA_META_H
#define OTA_META_H

#include <stdint.h>

#define OTA_PAGE_SIZE    8192u
#define OTA_SLOT_PAGES   14u
#define OTA_SLOT_SIZE    (OTA_SLOT_PAGES * OTA_PAGE_SIZE)   // 114 688 bytes

#define OTA_BOOT_ADDR    0x00000u
#define OTA_META_ADDR    0x04000u
#define OTA_APP_ADDR     0x06000u
#define OTA_STAGE_ADDR   0x22000u
#define OTA_SCRATCH_ADDR 0x3E000u

#define OTA_MAGIC        0x41544F53u                        // "SOTA"

typedef struct {
  uint32_t magic;
  uint32_t size;
  uint32_t crc;
  uint32_t reserved;
  uint64_t swap_done;                                       // 1 = Slot B swapped into Slot A
  uint64_t trial_booted;                                    // 1 = new Slot A booted once under watchdog
  uint64_t confirmed;                                       // 1 = new Slot A confirmed healthy
  uint64_t reverted;                                        // 1 = trial failed, Slot B restored to Slot A
  uint64_t a2s[OTA_SLOT_PAGES];                             // swap progress: page p copied A -> Scratch
  uint64_t b2a[OTA_SLOT_PAGES];                             // swap progress: page p copied B -> A
  uint64_t s2b[OTA_SLOT_PAGES];                             // swap progress: page p copied Scratch -> B
  uint64_t rev_a2s[OTA_SLOT_PAGES];                         // rollback progress
  uint64_t rev_b2a[OTA_SLOT_PAGES];
  uint64_t rev_s2b[OTA_SLOT_PAGES];
} ota_meta_t;

#endif
