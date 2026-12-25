// SES V300: boot splash picture generator (black background, 4-color logo, white split-style title and text), see ble_splash.h.
// Stored as column bitmaps in ble_splash_data.h (made by tools/make_splash.py).
#include "ble_splash.h"
#include "ble_splash_data.h"

#define CODE_BLACK 0u
#define CODE_WHITE 1u

static inline uint32_t bm_get(const uint8_t *d, int hb, int du, int dv)
{
  return (d[du * hb + (dv >> 3)] >> (dv & 7)) & 1u;
}

#ifdef SPL_LOGO_W
static inline uint32_t bm2_get(const uint8_t *d, int hb, int du, int dv)
{
  return (d[du * hb + (dv >> 2)] >> ((dv & 3) * 2)) & 3u;
}
#endif

// panel pixel code of the picture pixel (u, v): 0 black, 1 white, 2 yellow, 3 red
static uint32_t pixel_code(int u, int v)
{
  int du, dv;
#ifdef SPL_LOGO_W
  du = u - SPL_LOGO_X;
  dv = v - SPL_LOGO_Y;
  if (du >= 0 && du < SPL_LOGO_W && dv >= 0 && dv < SPL_LOGO_H) {
    return bm2_get(spl_logo, SPL_LOGO_HB, du, dv);
  }
#endif
  du = u - SPL_TITLE_X;
  dv = v - SPL_TITLE_Y;
  if (du >= 0 && du < SPL_TITLE_W && dv >= 0 && dv < SPL_TITLE_H) {
    return bm_get(spl_title, SPL_TITLE_HB, du, dv) ? CODE_WHITE : CODE_BLACK;
  }
  du = u - SPL_FOOT_X;
  dv = v - SPL_FOOT_Y;
  if (du >= 0 && du < SPL_FOOT_W && dv >= 0 && dv < SPL_FOOT_H) {
    return bm_get(spl_foot, SPL_FOOT_HB, du, dv) ? CODE_WHITE : CODE_BLACK;
  }
  return CODE_BLACK;
}

void splash_gen_line(int line, uint8_t *out)
{
#ifdef SPLASH_FPC_RIGHT
  int u = PANEL_LINES - 1 - line;
#else
  int u = line;
#endif
#ifdef SPL_LOGO_W
  int in_logo = (u >= SPL_LOGO_X && u < SPL_LOGO_X + SPL_LOGO_W);
#else
  int in_logo = 0;
#endif
  int in_title = (u >= SPL_TITLE_X && u < SPL_TITLE_X + SPL_TITLE_W);
  int in_foot = (u >= SPL_FOOT_X && u < SPL_FOOT_X + SPL_FOOT_W);
  if (!in_logo && !in_title && !in_foot) {
    for (int i = 0; i < PANEL_LINE_BYTES; i++) out[i] = 0;
    return;
  }
  for (int i = 0; i < PANEL_LINE_BYTES; i++) {
    uint32_t b = 0;
    for (int j = 0; j < 4; j++) {
      int p = i * 4 + j;
#ifdef SPLASH_FPC_RIGHT
      int v = p;
#else
      int v = PANEL_PIX - 1 - p;
#endif
      b = (b << 2) | pixel_code(u, v);
    }
    out[i] = (uint8_t)b;
  }
}