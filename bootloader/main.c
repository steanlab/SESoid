// SESoid fail-safe OTA bootloader (runs at 0x00000, app sits at 0x06000).
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "em_device.h"
#include "em_msc.h"
#include "ota_meta.h"

#define ERASED64 0xFFFFFFFFFFFFFFFFull

static uint32_t page_buf[OTA_PAGE_SIZE / 4u];

static uint32_t crc32_calc(const uint8_t *p, uint32_t n)
{
  static const uint32_t t[16] = {
    0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC,
    0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
    0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
    0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C
  };
  uint32_t crc = 0xFFFFFFFFu;
  while (n--) {
    crc ^= *p++;
    crc = (crc >> 4) ^ t[crc & 15u];
    crc = (crc >> 4) ^ t[crc & 15u];
  }
  return ~crc;
}

static void write64(const volatile uint64_t *dst, uint64_t val)
{
  uint64_t v = val;
  MSC_WriteWord((uint32_t *)(uintptr_t)dst, &v, sizeof(v));
}

static void copy_page(uint32_t dst, uint32_t src)
{
  memcpy(page_buf, (const void *)src, OTA_PAGE_SIZE);
  MSC_ErasePage((uint32_t *)dst);
  MSC_WriteWord((uint32_t *)dst, page_buf, OTA_PAGE_SIZE);
}

static void swap_slots(const volatile uint64_t *a2s, const volatile uint64_t *b2a, const volatile uint64_t *s2b, uint32_t pages)
{
  for (uint32_t p = 0; p < pages; p++) {
    uint32_t pa = OTA_APP_ADDR + p * OTA_PAGE_SIZE;
    uint32_t pb = OTA_STAGE_ADDR + p * OTA_PAGE_SIZE;
    if (a2s[p] == ERASED64) { copy_page(OTA_SCRATCH_ADDR, pa); write64(&a2s[p], 1u); }
    if (b2a[p] == ERASED64) { copy_page(pa, pb);               write64(&b2a[p], 1u); }
    if (s2b[p] == ERASED64) { copy_page(pb, OTA_SCRATCH_ADDR); write64(&s2b[p], 1u); }
  }
}

static void start_trial_watchdog(void)
{
  CMU->CLKEN0 |= CMU_CLKEN0_WDOG0;
  CMU->WDOG0CLKCTRL = (CMU->WDOG0CLKCTRL & ~_CMU_WDOG0CLKCTRL_CLKSEL_MASK) | CMU_WDOG0CLKCTRL_CLKSEL_ULFRCO;
  WDOG0->CFG = (10u << _WDOG_CFG_PERSEL_SHIFT);             // ~8.2 s timeout on ULFRCO
  WDOG0->EN = WDOG_EN_EN;
}

static void boot_app(uint32_t base)
{
  const uint32_t *vec = (const uint32_t *)base;
  uint32_t sp = vec[0];
  uint32_t pc = vec[1];
  if (sp < 0x20000000u || sp > 0x20008000u || pc < base || pc >= OTA_STAGE_ADDR || !(pc & 1u)) {
    return;
  }
  __disable_irq();
  SCB->VTOR = base;
  __DSB();
  __ISB();
  __set_MSP(sp);
  __enable_irq();
  ((void (*)(void))pc)();
}

int main(void)
{
  SystemCoreClockUpdate();
  const volatile ota_meta_t *m = (const volatile ota_meta_t *)OTA_META_ADDR;

  if (m->magic == OTA_MAGIC && m->size > 0u && m->size <= OTA_SLOT_SIZE) {
    uint32_t pages = (m->size + OTA_PAGE_SIZE - 1u) / OTA_PAGE_SIZE;
    if (pages > OTA_SLOT_PAGES) pages = OTA_SLOT_PAGES;

    if (m->swap_done == ERASED64) {
      bool fresh = (m->a2s[0] == ERASED64);
      if (fresh && crc32_calc((const uint8_t *)OTA_STAGE_ADDR, m->size) != m->crc) {
        MSC_Init();
        MSC_ErasePage((uint32_t *)OTA_META_ADDR);
        MSC_Deinit();
      } else {
        MSC_Init();
        swap_slots(m->a2s, m->b2a, m->s2b, OTA_SLOT_PAGES);
        write64(&m->swap_done, 1u);
        MSC_Deinit();
      }
    }

    if (m->swap_done == 1u && m->confirmed == ERASED64 && m->reverted == ERASED64) {
      if (m->trial_booted == ERASED64) {
        MSC_Init();
        write64(&m->trial_booted, 1u);
        MSC_Deinit();
        start_trial_watchdog();
      } else {
        MSC_Init();
        swap_slots(m->rev_a2s, m->rev_b2a, m->rev_s2b, OTA_SLOT_PAGES);
        write64(&m->reverted, 1u);
        MSC_Deinit();
      }
    }
  }

  boot_app(OTA_APP_ADDR);
  for (;;) { __WFI(); }
}