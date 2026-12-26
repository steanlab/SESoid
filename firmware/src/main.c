// SES V300: main loop with EM1 idle sleep and EM2 deep sleep (woken by timer or PA8 NFC field-detect).
#include <stdbool.h>
#include "em_device.h"
#include "sl_system_init.h"
#include "sl_system_process_action.h"
#include "sl_power_manager.h"
#include "sl_sleeptimer.h"
#include "sl_rail_util_init.h"
#include "rail.h"
#include "em_cmu.h"
#include "em_gpio.h"
#include "ble_nfc.h"

void app_init(void);
void app_process_action(void);
bool app_sleep_ok(void);
bool app_deep_ok(void);

#define DEEP_MS 5000u
static sl_sleeptimer_timer_handle_t wake_timer;
static void wake_cb(sl_sleeptimer_timer_handle_t *t, void *d) { (void)t; (void)d; }

void GPIO_EVEN_IRQHandler(void)
{
  uint32_t flags = GPIO_IntGet();
  GPIO_IntClear(flags);
  if (flags & (1u << 8)) nfc_fd_irq();
}

static void pa8_exti(bool en)
{
  CMU_ClockEnable(cmuClock_GPIO, true);
  if (en) {
    GPIO_PinModeSet(gpioPortA, 8, gpioModeInputPullFilter, 1);
    GPIO_ExtIntConfig(gpioPortA, 8, 8, false, true, true);
    GPIO_IntClear(1u << 8);
    NVIC_ClearPendingIRQ(GPIO_EVEN_IRQn);
    NVIC_EnableIRQ(GPIO_EVEN_IRQn);
  } else {
    GPIO_IntDisable(1u << 8);
    GPIO_IntClear(1u << 8);
    NVIC_DisableIRQ(GPIO_EVEN_IRQn);
    NVIC_ClearPendingIRQ(GPIO_EVEN_IRQn);
  }
}

int main(void)
{
  __enable_irq();
  sl_system_init();
  sl_power_manager_add_em_requirement(SL_POWER_MANAGER_EM1);
  app_init();

  RAIL_Handle_t rh = sl_rail_util_get_handle(SL_RAIL_UTIL_HANDLE_INST0);
  RAIL_ConfigSleep(rh, RAIL_SLEEP_CONFIG_TIMERSYNC_DISABLED);
  uint32_t lf_hz = sl_sleeptimer_get_timer_frequency();
  if (lf_hz == 0) lf_hz = 32768u;

  while (1) {
    sl_system_process_action();
    app_process_action();
    if (app_deep_ok()) {
      bool can_sleep = false;
      if (RAIL_Sleep(0, &can_sleep) == RAIL_STATUS_NO_ERROR && can_sleep) {
        uint64_t k0 = sl_sleeptimer_get_tick_count64();
        if (sl_sleeptimer_restart_timer_ms(&wake_timer, DEEP_MS, wake_cb, NULL, 0, 0) == SL_STATUS_OK) {
          nfc_deep_prep(true);
          pa8_exti(true);
          sl_power_manager_remove_em_requirement(SL_POWER_MANAGER_EM1);
          sl_power_manager_sleep();
          sl_power_manager_add_em_requirement(SL_POWER_MANAGER_EM1);
          pa8_exti(false);
          nfc_deep_prep(false);
          sl_sleeptimer_stop_timer(&wake_timer);
        }
        uint64_t ticks = sl_sleeptimer_get_tick_count64() - k0;
        uint32_t slept_us = (uint32_t)((ticks * 1000000ull) / lf_hz);
        RAIL_Wake(slept_us);
        continue;
      }
    }
    if (app_sleep_ok() && sl_sleeptimer_restart_timer_ms(&wake_timer, 2, wake_cb, NULL, 0, 0) == SL_STATUS_OK) {
      sl_power_manager_sleep();
    }
  }
}