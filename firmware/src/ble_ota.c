// SES V300: internal flash OTA staging & trial confirmation, see ble_ota.h
#include <string.h>
#include "ble_ota.h"
#include "ble_up.h"
#include "ble_sys.h"
#include "ble_diag.h"
#include "em_msc.h"
#include "rail.h"

#define ERASED64 0xFFFFFFFFFFFFFFFFull

static bool reboot_pending;
static uint32_t reboot_at_us;
static bool confirmed_done;

bool ota_erase_meta(void)
{
  MSC_Init();
  MSC_Status_TypeDef st = MSC_ErasePage((uint32_t *)OTA_META_ADDR);
  MSC_Deinit();
  return st == mscReturnOk;
}

bool ota_erase_page(uint32_t page_idx)
{
  if (page_idx >= OTA_SLOT_PAGES) return false;
  MSC_Init();
  MSC_Status_TypeDef st = MSC_ErasePage((uint32_t *)(OTA_STAGE_ADDR + page_idx * OTA_PAGE_SIZE));
  MSC_Deinit();
  return st == mscReturnOk;
}

bool ota_write_page(uint32_t offset, const uint8_t *d256)
{
  uint32_t buf[64];
  if (offset + 256u > OTA_SLOT_SIZE || (offset & 3u)) return false;
  memcpy(buf, d256, 256u);
  MSC_Init();
  MSC_Status_TypeDef st = MSC_WriteWord((uint32_t *)(OTA_STAGE_ADDR + offset), buf, 256u);
  MSC_Deinit();
  return st == mscReturnOk;
}

bool ota_commit(uint32_t total, uint32_t crc)
{
  if (total < 256u || total > OTA_SLOT_SIZE) return false;
  const uint32_t *vec = (const uint32_t *)OTA_STAGE_ADDR;
  uint32_t sp = vec[0], pc = vec[1];
  // Sanity check: must be an EFR32FG22 app linked for OTA_APP_ADDR (0x06000)
  if (sp < 0x20000000u || sp > 0x20008000u || pc < OTA_APP_ADDR || pc >= OTA_STAGE_ADDR || !(pc & 1u)) {
    return false;
  }
  if (up_crc32(0, (const uint8_t *)OTA_STAGE_ADDR, total) != crc) return false;

  uint32_t hdr[4] = { OTA_MAGIC, total, crc, 0u };
  MSC_Init();
  MSC_Status_TypeDef st = MSC_WriteWord((uint32_t *)OTA_META_ADDR, hdr, sizeof(hdr));
  MSC_Deinit();
  if (st != mscReturnOk) return false;

  reboot_pending = true;
  reboot_at_us = RAIL_GetTime() + 600000u;     // let the 0x94 END notification leave first
  return true;
}

void ota_poll(uint32_t uptime_s)
{
  if (reboot_pending && (int32_t)(RAIL_GetTime() - reboot_at_us) >= 0) {
    sys_reboot();
  }
  if (!confirmed_done && uptime_s >= 5u && g_diag.stage >= 2u) {
    const volatile ota_meta_t *m = (const volatile ota_meta_t *)OTA_META_ADDR;
    if (m->magic == OTA_MAGIC && m->swap_done == 1u &&
        m->trial_booted == 1u && m->confirmed == ERASED64 && m->reverted == ERASED64) {
      uint64_t one = 1u;
      MSC_Init();
      MSC_WriteWord((uint32_t *)(uintptr_t)&m->confirmed, &one, sizeof(one));
      MSC_Deinit();
    }
    confirmed_done = true;
  }
}