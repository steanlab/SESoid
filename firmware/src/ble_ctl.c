// SES V300 (not badge154): control protocol, see ble_ctl.h
#include <string.h>
#include "ble_ctl.h"
#include "ble_att.h"
#include "ble_slide.h"
#include "ble_panel.h"
#include "ble_sys.h"
#include "ble_up.h"
#include "ble_flash.h"
#include "ble_acc.h"
#include "ble_batt.h"
#include "ble_ll.h"
#include "ble_diag.h"
#include "ble_nfc.h"
#include "rail.h"

#define PACE_US 12000u            // minimum time between two notifications of a burst

static bool want_status, want_cfg, want_slots_req, want_batt;
static uint8_t slots_left;
static uint8_t hw_left;
static uint32_t last_tx_us, reboot_at_us;
static bool reboot_pending;
static uint8_t res_op, res_status;
static bool want_result;
static bool want_nfc, nfc_sent;
static uint8_t nfc_left = 7, nfc_bk_left = 0xFF;
static bool tap_pending;
static uint32_t tap_t0, tap_next_try;

static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

void ctl_reset(void)
{
  want_status = want_cfg = want_slots_req = want_batt = want_result = false;
  want_nfc = false; nfc_left = 7; nfc_bk_left = 0xFF; nfc_sent = true;
  nfc_reset(); slots_left = FL_SLOTS + 1u; hw_left = 4;
}

static void queue_result(uint8_t op, uint8_t status)
{
  res_op = op; res_status = status; want_result = true;
}

bool ctl_gate(const uint8_t *v, uint8_t len)
{
  if (len == 0) return false;
  bool danger = v[0] == 0x36 || v[0] == 0x25 || (v[0] == 0x10 && len >= 2 && v[1] == 2) ||
                (v[0] == 0x3F && len >= 2 && v[1] == 0x22);
  if (!danger || acc_danger_ok(slide_uptime_s())) return false;
  queue_result(v[0], SLR_LOCKED);
  return true;
}

bool ctl_write(const uint8_t *v, uint8_t len)
{
  if (len == 0 || v[0] < 0x30 || v[0] > 0x3F) return false;
  switch (v[0]) {
    case 0x30: want_status = true; break;
    case 0x31:
      slide_rescan();                                    // the table is read again, then it is sent
      want_slots_req = true;
      break;
    case 0x32: queue_result(0x32, len == 2 ? slide_show(v[1]) : SLR_BAD_SLOT); break;
    case 0x33: queue_result(0x33, slide_next()); break;
    case 0x34:
      if (len == 8 || len == 9 || len == 11 || len == 12 || len == 14 || len == 15) {
        slide_cfg_t c = *slide_cfg();                                  // fields the message does not carry stay as they are
        c.enabled = v[1]; c.mode = v[2]; c.interval_min = (uint16_t)(v[3] | (v[4] << 8)); c.mask = (uint16_t)((c.mask & 0xFF00u) | v[5]);
        c.temp_c = (int8_t)v[6]; c.tx_dbm = (int8_t)v[7];
        if (len >= 9) c.nfc = v[8];                                    // fw 1.7 pages send 9 bytes, older ones 8
        if (len >= 11) { c.mask = (uint16_t)(v[5] | (v[9] << 8)); c.clean_n = v[10]; }
        if (len >= 12) c.clean_mode = v[11];
        if (len >= 15) c.flags = v[14];
        if (len >= 14) { c.batt_low = v[12]; c.batt_crit = v[13]; }                // thresholds: 2000 + 10 * value mV                           // fw 2.0: what a cleaning does   // fw 2.0: slot bits 8..10 and the full-redraw period
        slide_set_cfg(&c);
      }
      want_cfg = true;
      break;
    case 0x35: want_cfg = true; break;
    case 0x36:
      if (len == 2 && v[1] == 0xA5) { reboot_pending = true; reboot_at_us = RAIL_GetTime() + 400000u; uint8_t r = 0xB5; att_notify(&r, 1); }
      break;
    case 0x37: hw_left = 0; break;
    case 0x38:
      queue_result(0x38, len == 2 && v[1] >= 0x10 ? slide_clean((uint8_t)(v[1] - 0x10)) : len == 2 ? (panel_busy() ? SLR_PANEL_BUSY : (!up_idle() ? SLR_FLASH_BUSY : (panel_show_fill(v[1]) ? SLR_OK : SLR_PANEL_BUSY))) : SLR_BAD_SLOT);
      break;
    case 0x39:
      queue_result(0x39, panel_busy() ? SLR_PANEL_BUSY : (panel_show_splash() ? SLR_OK : SLR_PANEL_BUSY));
      break;
    case 0x3F:
      if (len < 2) { queue_result(0x3F, SLR_BAD_SLOT); break; }
      if ((v[1] >= 0x10 && v[1] <= 0x14) || (v[1] >= 0x20 && v[1] <= 0x22)) {
        uint8_t ok = SLR_OK; bool start = false;
        if (v[1] == 0x12 && len == 2) { nfc_stop(); want_nfc = true; }
        else if (v[1] == 0x13 && len == 2) { want_nfc = true; nfc_left = (nfc_state()->mode == NFC_M_SNAP && nfc_state()->state >= 2) ? 0 : 7; nfc_bk_left = (nfc_state()->mode == NFC_M_BACKUP && nfc_state()->state == 2) ? 0 : 0xFF; }
        else if (v[1] == 0x10 && len == 2) { start = true; ok = nfc_snapshot_start() ? SLR_OK : SLR_BAD_SLOT; }
        else if (v[1] == 0x14 && len == 2) { start = true; ok = nfc_backup_start() ? SLR_OK : SLR_BAD_SLOT; }
        else if (v[1] == 0x20 && len == 19) { if (!nfc_wbuf_set(v[2], v + 3)) queue_result(0x3F, SLR_BAD_SLOT); }
        else if (v[1] == 0x21 && len == 4 && v[3] == 0xA5) { start = true; ok = nfc_write_start(v[2]) ? SLR_OK : SLR_BAD_SLOT; }
        else if (v[1] == 0x22 && len == 4 && v[2] == 0xA5) { start = true; ok = nfc_unlock_start(v[3]) ? SLR_OK : SLR_BAD_SLOT; }
        else queue_result(0x3F, SLR_BAD_SLOT);
        if (start) { if (ok == SLR_OK) nfc_sent = false; queue_result(0x3F, ok); want_nfc = true; }
      } else queue_result(0x3F, SLR_BAD_SLOT);
      break;
    default: break;
  }
  return true;
}

static void send_status(void)
{
  uint8_t r[18];
  r[0] = 0xB0; r[1] = (uint8_t)panel_status(); r[2] = panel_error(); r[3] = (uint8_t)panel_source(); r[4] = panel_shown();
  r[5] = (uint8_t)g_diag.pn_state;
  wr32(r + 6, slide_next_in_s()); wr32(r + 10, slide_uptime_s());
  r[14] = (uint8_t)panel_count(); r[15] = (uint8_t)(panel_count() >> 8);
  r[16] = (uint8_t)g_diag.pn_crc_bad;
  r[17] = (uint8_t)((slide_cfg()->enabled ? 1u : 0u) | (up_idle() ? 2u : 0u) | (slide_scanning() ? 4u : 0u));
  att_notify(r, 18);
}

// NFC chip report: 0xBC idx data(16) for the blocks (idx 0..5), 0xBC 6 regs_ok r0..r6 for the session registers, 0xBD status,
// 0xBE pin cnt_lo_field(4) cnt_hi_field(4) cnt_lo_nofield(4) cnt_hi_nofield(4) per watched pin, 0xBF block data(16) per backup block
static void send_nfc_part(uint8_t idx)
{
  const nfc_t *c = nfc_state();
  uint8_t r[18];
  r[0] = 0xBC; r[1] = idx;
  if (idx < NFC_BLOCKS) { memcpy(r + 2, c->blocks[idx], 16); att_notify(r, 18); }
  else { r[2] = c->regs_ok; memcpy(r + 3, c->regs, NFC_REGS); att_notify(r, 3 + NFC_REGS); }
}

static void send_nfc_bk(uint8_t b)
{
  uint8_t r[18];
  r[0] = 0xBF; r[1] = b; memcpy(r + 2, nfc_backup_block(b), 16);
  att_notify(r, 18);
}

static void send_nfc_status(void)
{
  const nfc_t *c = nfc_state();
  uint8_t r[16];
  r[0] = 0xBD; r[1] = c->state; r[2] = c->mode; r[3] = c->fail;
  r[4] = (uint8_t)((c->ns_valid ? 1u : 0u) | (c->field_now ? 2u : 0u) | (c->field_ever ? 4u : 0u));
  r[5] = c->regs[NFC_LIVE_NS_REG]; r[6] = (uint8_t)c->events; r[7] = (uint8_t)(c->events >> 8);
  r[8] = (uint8_t)c->live_s; r[9] = (uint8_t)(c->live_s >> 8); r[10] = (uint8_t)c->polls; r[11] = (uint8_t)(c->polls >> 8); r[12] = c->regs_ok;
  r[13] = c->op_res; r[14] = c->op_blk; r[15] = c->fd_n;
  att_notify(r, 16);
}

static void send_cfg(void)
{
  const slide_cfg_t *c = slide_cfg();
  uint8_t r[17];
  int16_t a = slide_tx_actual_ddbm();
  r[0] = 0xB4; r[1] = 1; r[2] = c->enabled; r[3] = c->mode; r[4] = (uint8_t)c->interval_min; r[5] = (uint8_t)(c->interval_min >> 8);
  r[6] = (uint8_t)c->mask; r[7] = (uint8_t)c->temp_c; r[8] = (uint8_t)c->tx_dbm; r[9] = (uint8_t)a; r[10] = (uint8_t)((uint16_t)a >> 8);
  r[11] = c->nfc; r[12] = nfc_tap_count();
  r[13] = (uint8_t)(c->mask >> 8); r[14] = c->clean_n; r[15] = c->clean_mode; r[16] = c->flags;
  att_notify(r, 17);
}

// battery report: 0xC0 level mv(2) low_thr crit_thr age_s(2) [chip_temp_dc(2) temp_used]   level 0 ok, 1 low, 2 critical; mv 0 = not measured yet; thresholds 2000 + 10 * value mV
static void send_batt(void)
{
  uint8_t r[11];
  uint32_t age = batt_age_s(slide_uptime_s());
  uint16_t mv = batt_mv();
  r[0] = 0xC0; r[1] = batt_level(); r[2] = (uint8_t)mv; r[3] = (uint8_t)(mv >> 8);
  r[4] = slide_cfg()->batt_low; r[5] = slide_cfg()->batt_crit;
  if (age > 0xFFFFu) age = 0xFFFFu;
  r[6] = (uint8_t)age; r[7] = (uint8_t)(age >> 8);
  int16_t t = sys_temp_dc();                                    // chip temperature in tenths of a degree, 0x8000 = not ready
  r[8] = (uint8_t)t; r[9] = (uint8_t)((uint16_t)t >> 8); r[10] = (uint8_t)panel_temp_used();
  att_notify(r, 11);
}

static void send_slot(uint8_t s)
{
  const slot_info_t *i = slide_slot(s);
  uint8_t r[11];
  r[0] = 0xB1; r[1] = s;
  r[2] = (uint8_t)((i->valid ? 1u : 0u) | (i->show ? 2u : 0u) | ((slide_cfg()->mask & (1u << s)) ? 4u : 0u) | (slide_current() == s ? 8u : 0u));
  wr32(r + 3, i->total); wr32(r + 7, i->crc);
  att_notify(r, 11);
}

// hardware information, 4 fragments
//   0: fw major, fw minor, reset cause (4), uptime s (4), part word (4)
//   1: EUI64 (8), flash KB (2), RAM KB (2)                     (the unique ID: the page shows it only on screen)
//   2: flash JEDEC (3), panel chip ID (2), panel error, panel refresh ms (4), updates (2), crc mismatches
//   3: connection interval us (4), connections (2), last RSSI (1, signed dBm), tx actual (2, tenth dBm), watchdog on, log entries used
static void send_hw(uint8_t idx)
{
  uint8_t r[20];
  memset(r, 0, sizeof(r));
  r[0] = 0xB6; r[1] = idx;
  switch (idx) {
    case 0:
      r[2] = FW_VERSION_MAJOR; r[3] = FW_VERSION_MINOR; wr32(r + 4, sys_reset_cause()); wr32(r + 8, slide_uptime_s()); wr32(r + 12, sys_part());
      att_notify(r, 16);
      break;
    case 1: {
      if (acc_danger_ok(slide_uptime_s())) sys_eui64(r + 2);       // the chip ID only within 60 s after a tap (zeros and the flag in byte 14 otherwise)
      else r[14] = 1;
      uint32_t m = sys_mem_kb();
      r[10] = (uint8_t)m; r[11] = (uint8_t)(m >> 8); r[12] = (uint8_t)(m >> 16); r[13] = (uint8_t)(m >> 24);
      att_notify(r, 15);
      break;
    }
    case 2:
      r[2] = (uint8_t)(g_diag.fl_jedec >> 16); r[3] = (uint8_t)(g_diag.fl_jedec >> 8); r[4] = (uint8_t)g_diag.fl_jedec;
      r[5] = (uint8_t)g_diag.pn_chip; r[6] = (uint8_t)(g_diag.pn_chip >> 8);
      r[7] = panel_error(); wr32(r + 8, g_diag.pn_refresh_ms);
      r[12] = (uint8_t)panel_count(); r[13] = (uint8_t)(panel_count() >> 8); r[14] = (uint8_t)g_diag.pn_crc_bad;
      att_notify(r, 15);
      break;
    default:
      wr32(r + 2, g_diag.interval_us); r[6] = (uint8_t)g_diag.conns; r[7] = (uint8_t)(g_diag.conns >> 8);
      r[8] = (uint8_t)g_diag.last_rssi; r[9] = (uint8_t)slide_tx_actual_ddbm(); r[10] = (uint8_t)((uint16_t)slide_tx_actual_ddbm() >> 8);
      r[11] = (uint8_t)g_diag.sys_wdog; r[12] = (uint8_t)g_diag.sl_log_next;
      att_notify(r, 13);
      break;
  }
}

void ctl_poll(void)
{
  uint32_t now = RAIL_GetTime();
  nfc_tap_enable(true);
  nfc_poll();
  { uint32_t a, b, c, d, e; nfc_tap_diag(&a, &b, &c, &d, &e); g_diag.tap_fd = e; g_diag.tap_ns = a; g_diag.tap_polls = b; g_diag.tap_naks = c; g_diag.tap_field = d;
    g_diag.tap_count = nfc_tap_count(); g_diag.acc_left_s = acc_left_s(slide_uptime_s()); g_diag.uptime_s = slide_uptime_s(); }
  if (nfc_tap_take()) {
    acc_open(slide_uptime_s(), ACC_TAP_S);
    acc_danger_arm(slide_uptime_s());
    if (slide_cfg()->nfc) { tap_pending = true; tap_t0 = now; tap_next_try = now; }
  }
  if (tap_pending && (int32_t)(now - tap_next_try) >= 0) {
    uint8_t r = slide_next();
    if (r == SLR_OK || r == SLR_BAD_SLOT || (uint32_t)(now - tap_t0) > 90000000u) tap_pending = false; else tap_next_try = now + 1000000u;
  }
  if (reboot_pending && (int32_t)(now - reboot_at_us) >= 0) sys_reboot();

  uint8_t st, er, sr, sh;
  if (slide_panel_event(&st, &er, &sr, &sh)) {
    uint8_t r[5] = { 0xB7, st, er, sr, sh };
    att_notify(r, 5);
    last_tx_us = now;
  }
  if ((uint32_t)(now - last_tx_us) < PACE_US) return;
  if (ll_outbox_free() < 4) return;                                         // keep room in the queue for the write responses

  if (nfc_state()->state >= 2 && !nfc_sent) {
    nfc_sent = true; want_nfc = true;
    if (nfc_state()->mode == NFC_M_SNAP) nfc_left = 0;
    if (nfc_state()->mode == NFC_M_BACKUP && nfc_state()->state == 2) nfc_bk_left = 0;
  }
  if (nfc_changed()) want_nfc = true;
  if (nfc_left <= NFC_BLOCKS) { send_nfc_part(nfc_left++); last_tx_us = now; return; }
  if (nfc_bk_left < NFC_BK_BLOCKS) { send_nfc_bk(nfc_bk_left++); if (nfc_bk_left >= NFC_BK_BLOCKS) nfc_bk_left = 0xFF; last_tx_us = now; return; }
  if (want_nfc && nfc_state()->state != 1) { send_nfc_status(); want_nfc = false; last_tx_us = now; return; }
  if (want_result) { uint8_t r[3] = { 0xB3, res_op, res_status }; att_notify(r, 3); want_result = false; last_tx_us = now; return; }
  if (want_slots_req && !slide_scanning()) { want_slots_req = false; slots_left = 1; }
  if (slots_left <= FL_SLOTS) { send_slot(slots_left++); last_tx_us = now; return; }
  if (want_cfg) { send_cfg(); want_cfg = false; want_batt = true; last_tx_us = now; return; }
  if (want_batt) { send_batt(); want_batt = false; last_tx_us = now; return; }
  if (hw_left < 4) { send_hw(hw_left++); last_tx_us = now; return; }
  if (want_status) { send_status(); want_status = false; last_tx_us = now; return; }
}
