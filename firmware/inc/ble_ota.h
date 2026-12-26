// SES V300: internal flash OTA staging (Slot B) & trial-boot confirmation.
#ifndef BLE_OTA_H
#define BLE_OTA_H

#include <stdint.h>
#include <stdbool.h>
#include "ota_meta.h"

bool ota_erase_meta(void);
bool ota_erase_page(uint32_t page_idx);                    // 0..OTA_SLOT_PAGES-1 in Slot B
bool ota_write_page(uint32_t offset, const uint8_t *d256); // 256 bytes, page-aligned inside Slot B
bool ota_commit(uint32_t total, uint32_t crc);             // verify CRC + vector table, write meta, schedule reboot
void ota_poll(uint32_t uptime_s);                          // confirm trial boot after 5 s & execute pending reboot

#endif