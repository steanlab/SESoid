// SES V300: NFC chip over I2C, see ble_nfc.h
#include <string.h>
#include "ble_nfc.h"
#include "ble_ll.h"
#include "em_device.h"
#include "rail.h"

#define ADDR          0x55u
#define HALF_US       5u            // half a clock period: about 60 kHz
#define STRETCH_US    8000u         // the chip holds SCL low while its EEPROM stores a block (~4 ms)
#define PWRDN_US      200000u       // supply off before a write, to reset the chip
#define PWRUP_US      30000u        // after the supply is switched on
#define PACE_US       1000u
#define LIVE_NAK_MAX  10u
#define TAP_PERIOD_US 200000u
#define TAP_ABSENT_POLLS 2u         // a tap needs at least 2 polls (400 ms) without a field before the phone arrives
#define TAP_RETRY_US  5000000u
#define ACK_POLL_MAX  100u          // 100 ms: a block write takes about 4 ms
#define WRITE_RETRY_MAX 40u         // a refused write is tried again every 50 ms (2 s)

// the three pins: PC5 supply (port 2, pin 5), PD2 SDA and PD3 SCL (port 3, pins 2 and 3)
#define PWR_P 2
#define PWR_N 5
#define SDA_P 3
#define SDA_N 2
#define SCL_P 3
#define SCL_N 3

const uint8_t nfc_block_addr[NFC_BLOCKS] = { 0x00, 0x01, 0x02, 0x38, 0x3A, 0xFE };

typedef enum { NS_IDLE = 0, NS_PWRDN, NS_PWRUP, NS_RUN, NS_TAP_UP, NS_TAP } ns_t;

static nfc_t nf;
static ns_t ns;
static bool nf_changed;
static uint8_t step, sub, ackn;
static uint32_t nf_next, nf_t0;
static uint8_t nak_run;
static uint32_t sv_mode[3], sv_dout[3];
static const uint8_t pin_p[3] = { PWR_P, SDA_P, SCL_P };
static const uint8_t pin_n[3] = { PWR_N, SDA_N, SCL_N };
static uint8_t bk[NFC_BK_BLOCKS][16];
static uint8_t wbuf[NFC_WBUF_BLOCKS][16];
static uint8_t wbuf_have, wn;
static uint8_t ub0[16], ub38[16], tmp[16];
static uint8_t un_b0;
// tap
static bool tap_en, tap_hold, tap_base, tap_prev;
static bool tap_wait_rel, fd_seen_low, deep_idle;
static uint8_t tap_absent, tap_pending, tap_count;
static uint32_t tap_retry_at;
static uint32_t tap_polls, tap_naks;
static uint8_t tap_field;
static bool tap_wait;

const nfc_t *nfc_state(void) { return &nf; }
const uint8_t *nfc_backup_block(uint8_t blk) { return blk < NFC_BK_BLOCKS ? bk[blk] : bk[0]; }
bool nfc_changed(void) { bool c = nf_changed; nf_changed = false; return c; }
bool nfc_tap_take(void) { if (!tap_pending) return false; tap_pending = 0; return true; }
uint8_t nfc_tap_count(void) { return tap_count; }
bool nfc_tap_running(void) { return ns == NS_TAP || ns == NS_TAP_UP; }
void nfc_tap_enable(bool on) { tap_en = on; }
void nfc_hold(bool hold) { tap_hold = hold; }

static uint32_t get_mode(int p, int n) { return n < 8 ? (GPIO->P[p].MODEL >> (n * 4)) & 0xFu : (GPIO->P[p].MODEH >> ((n - 8) * 4)) & 0xFu; }
static void set_mode(int p, int n, uint32_t m)
{
  if (n < 8) GPIO->P[p].MODEL = (GPIO->P[p].MODEL & ~(0xFu << (n * 4))) | (m << (n * 4));
  else       GPIO->P[p].MODEH = (GPIO->P[p].MODEH & ~(0xFu << ((n - 8) * 4))) | (m << ((n - 8) * 4));
}
static void cfg(int p, int n, uint32_t mode, uint32_t dout)
{
  if (dout) GPIO->P[p].DOUT |= 1u << n; else GPIO->P[p].DOUT &= ~(1u << n);
  set_mode(p, n, mode);
}
static uint32_t rd(int p, int n) { return ((uint32_t)GPIO->P[p].DIN >> n) & 1u; }

// FD pin (PA8): open drain, pulled low while an RF field is present
#define FD_P 0
#define FD_N 8
#define FD_PERIOD_US 5000u
static bool fd_on;
static uint8_t fd_sv_m, fd_sv_d, fd_hi, fd_lo, fd_armed;
static uint32_t fd_t, tap_fd_count;
static volatile bool fd_irq_pending;

void nfc_fd_irq(void) { fd_irq_pending = true; }

static void fd_tap_on(bool keep_armed)
{
  if (!fd_on) {
    fd_sv_m = (uint8_t)get_mode(FD_P, FD_N);
    fd_sv_d = (uint8_t)((GPIO->P[FD_P].DOUT >> FD_N) & 1u);
    cfg(FD_P, FD_N, 2, 1);
    fd_on = true;
  }
  if (!keep_armed) { fd_hi = 0; fd_lo = 0; fd_armed = 0; }
}
static void fd_tap_off(void)
{
  if (fd_on) {
    cfg(FD_P, FD_N, fd_sv_m, fd_sv_d);
    fd_on = false;
  }
}

static void tap_emit(bool from_fd)
{
  if (tap_wait_rel) return;                  // already emitted for this field arrival
  tap_wait_rel = true;
  tap_count++;
  if (!tap_pending) tap_pending = 1;
  if (from_fd) {
    fd_seen_low = true;
    tap_fd_count++;
    tap_base = true;
    tap_prev = 1;
    tap_absent = 0;
  } else {
    fd_armed = 0;
    fd_hi = 0;
  }
}

static void fd_tap_sample(uint32_t now)
{
  if (!fd_on || (uint32_t)(now - fd_t) < FD_PERIOD_US) return;
  fd_t = now;
  if (rd(FD_P, FD_N)) {
    if (fd_hi < 255) fd_hi++;
    fd_lo = 0;
    if (fd_hi >= 80) {                       // high for 400 ms: ready for the next tap
      fd_armed = 1;
      if (fd_seen_low) { tap_wait_rel = false; fd_seen_low = false; }
    }
  } else {
    if (fd_lo < 255) fd_lo++;
    fd_hi = 0;
    if (fd_armed && fd_lo >= 3) {            // low for 15 ms: a field arrived
      fd_armed = 0;
      tap_emit(true);
    }
  }
}

void nfc_tap_diag(uint32_t *ns_, uint32_t *polls, uint32_t *naks, uint32_t *field, uint32_t *fdtaps)
{
  *ns_ = (uint32_t)ns;
  *polls = tap_polls;
  *naks = tap_naks;
  *field = tap_field | ((uint32_t)rd(FD_P, FD_N) << 1);
  *fdtaps = tap_fd_count;
}

bool nfc_deep_ok(void)
{
  if (tap_pending || fd_irq_pending || fd_lo > 0 || (fd_on && rd(FD_P, FD_N) == 0)) return false;
  return ns == NS_IDLE || ns == NS_TAP;
}

static void wait_us(uint32_t us) { uint32_t t0 = RAIL_GetTime(); while ((uint32_t)(RAIL_GetTime() - t0) < us) { } }

// ---- bit-banged I2C master
static bool bus_err;
static uint8_t wr_nak = 0xFF, wretry;
static const uint8_t addr = ADDR;
static void sda_rel(void) { cfg(SDA_P, SDA_N, 2, 1); }
static void sda_low(void) { cfg(SDA_P, SDA_N, 4, 0); }
static void scl_low(void) { cfg(SCL_P, SCL_N, 4, 0); }
static void scl_rel(void)
{
  cfg(SCL_P, SCL_N, 2, 1);
  if (bus_err) return;
  uint32_t t0 = RAIL_GetTime();
  while (!rd(SCL_P, SCL_N)) { if ((uint32_t)(RAIL_GetTime() - t0) > STRETCH_US) { bus_err = true; return; } }
}
static void i2c_start(void) { sda_rel(); scl_rel(); if (bus_err) return; wait_us(HALF_US); sda_low(); wait_us(HALF_US); scl_low(); wait_us(HALF_US); }
static void i2c_stop(void) { sda_low(); wait_us(HALF_US); scl_rel(); wait_us(HALF_US); sda_rel(); wait_us(HALF_US); }
static bool i2c_wbyte(uint8_t b)
{
  for (int k = 7; k >= 0 && !bus_err; k--) {
    if ((b >> k) & 1u) sda_rel(); else sda_low();
    wait_us(HALF_US); scl_rel(); wait_us(HALF_US); scl_low(); wait_us(HALF_US);
  }
  if (bus_err) return false;
  sda_rel(); wait_us(HALF_US); scl_rel(); if (bus_err) return false;
  wait_us(HALF_US);
  bool ack = rd(SDA_P, SDA_N) == 0;
  scl_low(); wait_us(HALF_US);
  return ack;
}
static uint8_t i2c_rbyte(bool ack)
{
  uint8_t v = 0;
  sda_rel();
  for (int k = 0; k < 8 && !bus_err; k++) {
    wait_us(HALF_US); scl_rel(); if (bus_err) break;
    wait_us(HALF_US);
    v = (uint8_t)((v << 1) | rd(SDA_P, SDA_N));
    scl_low();
  }
  if (bus_err) return 0;
  if (ack) sda_low(); else sda_rel();
  wait_us(HALF_US); scl_rel(); wait_us(HALF_US); scl_low(); wait_us(HALF_US);
  sda_rel();
  return v;
}

static bool read_mem(uint8_t first, bool two, uint8_t second, uint8_t *buf, uint8_t len)
{
  bool ok;
  bus_err = false;
  i2c_start();
  ok = !bus_err && i2c_wbyte((uint8_t)(addr << 1));
  if (ok) ok = i2c_wbyte(first);
  if (ok && two) ok = i2c_wbyte(second);
  if (ok) { i2c_start(); ok = !bus_err && i2c_wbyte((uint8_t)((addr << 1) | 1u)); }
  if (ok) for (uint8_t i = 0; i < len && !bus_err; i++) buf[i] = i2c_rbyte(i + 1 < len);
  i2c_stop();
  return ok && !bus_err;
}
static bool read_block(uint8_t blk, uint8_t *buf) { return read_mem(blk, false, 0, buf, 16); }
static bool read_reg(uint8_t rega, uint8_t *v) { return read_mem(0xFE, true, rega, v, 1); }

static bool write_block(uint8_t blk, const uint8_t *d)
{
  bool ok;
  bus_err = false; wr_nak = 0xFF;
  i2c_start();
  ok = !bus_err && i2c_wbyte((uint8_t)(addr << 1));
  if (!ok) wr_nak = 0;
  if (ok) { ok = i2c_wbyte(blk); if (!ok) wr_nak = 1; }
  for (int i = 0; ok && !bus_err && i < 16; i++) { ok = i2c_wbyte(d[i]); if (!ok) wr_nak = (uint8_t)(2 + i); }
  i2c_stop();
  return ok && !bus_err;
}
static bool ack_poll(void)
{
  bus_err = false;
  i2c_start();
  bool ok = !bus_err && i2c_wbyte((uint8_t)(addr << 1));
  i2c_stop();
  return ok && !bus_err;
}

// ---- power and pins
static void pins_save_on(void)
{
  CMU->CLKEN0 |= CMU_CLKEN0_GPIO;
  for (int k = 0; k < 3; k++) { sv_mode[k] = get_mode(pin_p[k], pin_n[k]); sv_dout[k] = (GPIO->P[pin_p[k]].DOUT >> pin_n[k]) & 1u; }
  sda_rel(); scl_rel();
  cfg(PWR_P, PWR_N, 4, 1);
}
static void pins_back(void)
{
  for (int k = 0; k < 3; k++) cfg(pin_p[k], pin_n[k], sv_mode[k], sv_dout[k]);
}

static void finish(uint8_t state)
{
  if (ns != NS_IDLE) pins_back();
  ns = NS_IDLE; nf.state = state; nf_changed = true;
}
static void leave_tap(void) { fd_tap_off(); pins_back(); ns = NS_IDLE; }

void nfc_stop(void)
{
  deep_idle = false;
  fd_irq_pending = false;
  if (ns == NS_TAP || ns == NS_TAP_UP) leave_tap();
  else if (ns != NS_IDLE) finish(nf.state == 1 ? 2 : nf.state);
}
void nfc_reset(void) { nfc_stop(); }

void nfc_deep_prep(bool enter)
{
  if (enter) {
    fd_irq_pending = false;
    if (ns == NS_TAP || ns == NS_TAP_UP) {
      pins_back();
      ns = NS_IDLE;
    }
    fd_tap_on(true);
    if (rd(FD_P, FD_N)) fd_armed = 1;
    deep_idle = true;
  } else if (deep_idle) {
    bool woke_fd = fd_irq_pending;
    fd_irq_pending = false;
    if (woke_fd || rd(FD_P, FD_N) == 0) {
      deep_idle = false;
      if (woke_fd && fd_armed) {
        fd_armed = 0;
        tap_emit(true);
      }
      if (tap_en && !tap_hold && !tap_wait) {
        pins_save_on();
        fd_tap_on(true);
        ns = NS_TAP_UP;
        nf_next = RAIL_GetTime() + PWRUP_US;
        tap_base = false;
        nak_run = 0;
      }
    }
  }
}

static bool begin(uint8_t mode)
{
  nfc_stop();
  memset(&nf, 0, sizeof(nf));
  nf.state = 1; nf.mode = mode;
  pins_save_on();
  ns = NS_PWRUP; step = 0; sub = 0; ackn = 0; nak_run = 0;
  wretry = 0; wr_nak = 0xFF;
  nf_t0 = RAIL_GetTime(); nf_next = nf_t0 + PWRUP_US;
  if (mode == NFC_M_WRITE) {
    cfg(PWR_P, PWR_N, 4, 0); ns = NS_PWRDN; nf_next = nf_t0 + PWRDN_US;
  }
  nf_changed = true;
  return true;
}
bool nfc_snapshot_start(void) { return begin(NFC_M_SNAP); }
bool nfc_backup_start(void) { return begin(NFC_M_BACKUP); }
bool nfc_unlock_start(uint8_t b0) { un_b0 = b0; return begin(NFC_M_UNLOCK); }

bool nfc_wbuf_set(uint8_t idx, const uint8_t *d16)
{
  if (idx >= NFC_WBUF_BLOCKS) return false;
  if (idx == 0) wbuf_have = 0;
  memcpy(wbuf[idx], d16, 16); wbuf_have |= (uint8_t)(1u << idx);
  return true;
}

bool nfc_write_start(uint8_t nblocks)
{
  if (nblocks < 1 || nblocks > NFC_WBUF_BLOCKS) return false;
  if ((wbuf_have & ((1u << nblocks) - 1u)) != ((1u << nblocks) - 1u)) return false;
  if (wbuf[0][0] != 0x03 || wbuf[0][1] == 0 || wbuf[0][1] == 0xFF || 2u + wbuf[0][1] > 16u * nblocks) return false;
  wn = nblocks;
  return begin(NFC_M_WRITE);
}

// ---- jobs: one transaction per call (gated by BLE free window)
static bool job_snap(void)
{
  if (ll_free_us() < 3500u) return false;
  if (step < NFC_BLOCKS) {
    if (!read_block(nfc_block_addr[step], nf.blocks[step])) nf.fail |= (uint8_t)(1u << step);
  } else {
    uint8_t r = (uint8_t)(step - NFC_BLOCKS), v = 0;
    if (read_reg(r, &v)) { nf.regs[r] = v; nf.regs_ok |= (uint8_t)(1u << r); } else nf.fail |= 0x40u;
  }
  step++;
  if (step >= NFC_BLOCKS + NFC_REGS) {
    bool any = (nf.fail & 0x3Fu) != 0x3Fu || nf.regs_ok;
    finish(any ? 2 : 3);
  }
  return true;
}

static bool job_backup(void)
{
  if (ll_free_us() < 3500u) return false;
  if (!read_block(step, bk[step]) && nf.op_res == NFC_R_OK) { nf.op_res = NFC_R_NOACK; nf.op_blk = step; }
  step++;
  if (step >= NFC_BK_BLOCKS) finish(nf.op_res == NFC_R_OK ? 2 : 3);
  return true;
}

static void fail_op(uint8_t res, uint8_t blk)
{
  nf.op_res = res; nf.op_blk = blk;
  if (nf.mode == NFC_M_WRITE || nf.mode == NFC_M_UNLOCK) {
    uint8_t v = 0;
    nf.fail = wr_nak;
    if (read_reg(NFC_LIVE_NS_REG, &v)) { nf.regs[NFC_LIVE_NS_REG] = v; nf.regs_ok |= (uint8_t)(1u << NFC_LIVE_NS_REG); nf.ns_valid = 1; nf.field_now = v & 1u; }
  }
  finish(3);
}

static bool job_write(void)
{
  uint8_t blk = (uint8_t)(1u + step);
  if (ll_free_us() < (sub == 1 ? 1500u : 4000u)) return false;
  if (sub == 0) {
    if (!write_block(blk, wbuf[step])) {
      if (++wretry < WRITE_RETRY_MAX) { nf_next = RAIL_GetTime() + 50000u; return false; }
      fail_op(NFC_R_NOACK, blk); return true;
    }
    sub = 1; ackn = 0; wretry = 0;
  } else if (sub == 1) {
    if (ack_poll()) sub = 2; else if (++ackn >= ACK_POLL_MAX) fail_op(NFC_R_GONE, blk);
  } else {
    if (!read_block(blk, tmp)) { fail_op(NFC_R_NOACK, blk); return true; }
    if (memcmp(tmp, wbuf[step], 16) != 0) { fail_op(NFC_R_VERIFY, blk); return true; }
    sub = 0; step++;
    if (step >= wn) finish(2);
  }
  return true;
}

static bool job_unlock(void)
{
  uint32_t need = (step == 2 || step == 6) ? 1500u : 4000u;
  if (ll_free_us() < need) return false;
  switch (step) {
    case 0:
      if (!read_block(0x00, ub0)) { fail_op(NFC_R_NOACK, 0x00); return true; }
      if (ub0[0] != 0x04 || ub0[12] != 0xE1) { fail_op(NFC_R_REFUSED, 0x00); return true; }
      ub0[0] = un_b0;
      ub0[10] = 0x00; ub0[11] = 0x00;
      step = 1; break;
    case 1:
      if (!write_block(0x00, ub0)) {
        if (++wretry < WRITE_RETRY_MAX) { nf_next = RAIL_GetTime() + 50000u; return false; }
        fail_op(NFC_R_NOACK, 0x00); return true;
      }
      step = 2; ackn = 0; wretry = 0; break;
    case 2: if (ack_poll()) step = 3; else if (++ackn >= ACK_POLL_MAX) fail_op(NFC_R_GONE, 0x00); break;
    case 3:
      if (!read_block(0x00, tmp)) { fail_op(NFC_R_GONE, 0x00); return true; }
      if (tmp[10] != 0 || tmp[11] != 0 || tmp[12] != ub0[12] || tmp[13] != ub0[13] || tmp[14] != ub0[14]) { fail_op(NFC_R_VERIFY, 0x00); return true; }
      step = 4; break;
    case 4:
      if (!read_block(0x38, ub38)) { fail_op(NFC_R_NOACK, 0x38); return true; }
      ub38[8] = 0x00; ub38[9] = 0x00; ub38[10] = 0x00;
      step = 5; break;
    case 5:
      if (!write_block(0x38, ub38)) {
        if (++wretry < WRITE_RETRY_MAX) { nf_next = RAIL_GetTime() + 50000u; return false; }
        fail_op(NFC_R_NOACK, 0x38); return true;
      }
      step = 6; ackn = 0; wretry = 0; break;
    case 6: if (ack_poll()) step = 7; else if (++ackn >= ACK_POLL_MAX) fail_op(NFC_R_GONE, 0x38); break;
    default:
      if (!read_block(0x38, tmp)) { fail_op(NFC_R_NOACK, 0x38); return true; }
      if (tmp[8] != 0 || tmp[9] != 0 || tmp[10] != 0) { fail_op(NFC_R_VERIFY, 0x38); return true; }
      finish(2);
      break;
  }
  return true;
}

// ---- tap mode
static bool tap_step(uint32_t now)
{
  uint8_t v = 0;
  if (tap_hold || !tap_en) { leave_tap(); return true; }
  if (ll_free_us() < 1500u) return false;
  if (read_reg(NFC_LIVE_NS_REG, &v)) {
    nak_run = 0;
    uint8_t f = v & 1u;
    tap_polls++;
    tap_field = f;
    if (!tap_base) {
      tap_base = true; tap_prev = f; tap_absent = f ? 0 : 100;
    } else {
      if (f) {
        if (!tap_prev && tap_absent >= TAP_ABSENT_POLLS) tap_emit(false);
        tap_absent = 0;
      } else {
        if (tap_absent < 100) tap_absent++;
        if (!fd_seen_low && tap_absent >= TAP_ABSENT_POLLS) tap_wait_rel = false;
      }
      tap_prev = f;
    }
  } else if (tap_naks++, ++nak_run >= LIVE_NAK_MAX) {
    leave_tap();
    tap_retry_at = now + TAP_RETRY_US;
    tap_wait = true;
  }
  return true;
}

void nfc_poll(void)
{
  uint32_t now = RAIL_GetTime();
  if (ns == NS_IDLE) {
    if (deep_idle) {
      fd_tap_sample(now);
      if (rd(FD_P, FD_N) != 0) return;
      deep_idle = false;
    }
    if (tap_wait && (int32_t)(now - tap_retry_at) >= 0) tap_wait = false;
    if (tap_en && !tap_hold && !tap_wait) {
      pins_save_on();
      fd_tap_on(fd_on);
      ns = NS_TAP_UP;
      nf_next = now + PWRUP_US;
      tap_base = false;
      nak_run = 0;
    }
    return;
  }
  if (ns == NS_TAP || ns == NS_TAP_UP) fd_tap_sample(now);
  if ((int32_t)(now - nf_next) < 0) return;
  switch (ns) {
    case NS_IDLE: break;
    case NS_PWRDN: cfg(PWR_P, PWR_N, 4, 1); ns = NS_PWRUP; nf_next = now + PWRUP_US; break;
    case NS_PWRUP: ns = NS_RUN; nf_next = now; break;
    case NS_TAP_UP: ns = NS_TAP; nf_next = now; break;
    case NS_TAP:
      if (tap_step(now)) nf_next = now + TAP_PERIOD_US;
      break;
    case NS_RUN:
      switch (nf.mode) {
        case NFC_M_SNAP:   if (job_snap()) nf_next = now + PACE_US; break;
        case NFC_M_BACKUP: if (job_backup()) nf_next = now + PACE_US; break;
        case NFC_M_WRITE:  if (job_write()) nf_next = now + PACE_US; break;
        case NFC_M_UNLOCK: if (job_unlock()) nf_next = now + PACE_US; break;
        default:           break;
      }
      break;
  }
}