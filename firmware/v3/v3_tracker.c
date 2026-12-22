/*
 * H420X v3 clean deterministic three-coil log-domain tracker.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "v3_tracker.h"
#include "v3_sensing.h"

#define HYST_SHIFT     6U      /* 1/64 ownership hysteresis (stops boundary ping-pong) */
#define DEFER_SHIFT    2U      /* re-read immediately if neighbor > 125% center */
#define WEAK_PEAK_BASE 150U
#define CUBIC_K_X      18000   /* removes a 22-25 unit coil-periodic X error */
#define CUBIC_K_Y      12000
#define LOG_NUM_LIMIT  (1 << 20)

#define CENTER_LO      2U
#define CENTER_HI_X    18U
#define CENTER_HI_Y    12U

static const uint16_t log2_frac[65] = {
    0, 1466, 2909, 4331, 5732, 7112, 8473, 9814, 11136, 12440, 13727,
    14996, 16248, 17484, 18704, 19909, 21098, 22272, 23433, 24579,
    25711, 26830, 27936, 29029, 30109, 31178, 32234, 33279, 34312,
    35334, 36346, 37346, 38336, 39316, 40286, 41246, 42196, 43137,
    44068, 44990, 45904, 46809, 47705, 48593, 49472, 50344, 51207,
    52063, 52911, 53751, 54584, 55410, 56229, 57040, 57845, 58643,
    59434, 60219, 60997, 61769, 62534, 63294, 64047, 64794, 0,
};

static inline __attribute__((always_inline))   /* saves the call overhead before the probe */
int32_t log2q(uint32_t a) {
  unsigned n = 31U - (unsigned)__builtin_clz(a | 1U);
  uint32_t m = (a | 1U) << (31U - n);
  unsigned i = (m >> 25) & 63U;
  uint32_t r = (m >> 9) & 0xFFFFU;
  uint32_t lo = log2_frac[i];
  uint32_t hi = log2_frac[i + 1U] | (((i + 1U) & 64U) << 10);
  return (int32_t)((n << 16) + lo + (((hi - lo) * r) >> 16));
}

static uint8_t clamp_center(uint8_t axis, int32_t c) {
  const int32_t hi = (axis == 0U) ? (int32_t)CENTER_HI_X : (int32_t)CENTER_HI_Y;
  if (c < (int32_t)CENTER_LO) return CENTER_LO;
  if (c > hi) return (uint8_t)hi;
  return (uint8_t)c;
}

static uint8_t peak_index(const uint16_t a[3]) {
  const uint32_t keep = (uint32_t)a[1] + ((uint32_t)a[1] >> HYST_SHIFT);
  if ((uint32_t)a[0] <= keep && (uint32_t)a[2] <= keep) {
    return 1U;
  }
  return ((uint32_t)a[2] > (uint32_t)a[0]) ? 2U : 0U;
}

/* The log curvature (field width) carries most of the read noise between coils. Signal
 * strength at the field peak predicts it from the same three reads with far less noise, so
 * the fit uses 3/4 measured + 1/4 predicted width. Same report only, no stored state.
 * Fitted on hover and drag circles from four sessions; the correction is limited to 1/32. */
static const int32_t width_q[2][4] = {
    { 18233, 8747, 21336, -3442 },
    { 25412, 8704, 9325, 2353 },
};

/* 32-bit arithmetic only: the pressure probe follows the fit with a fixed deadline, and a
 * late probe loses its ring phase (light contact drops out). */
static inline __attribute__((always_inline)) int32_t blend_width(int32_t w, int32_t num, int32_t lm,
                                                                 const int32_t q[4]) {
  if (w < 1024) return w;
  int32_t u = (num * 1024) / (w >> 5);                   /* offset / pitch, Q16 */
  if (u > 39322) u = 39322;
  else if (u < -39322) u = -39322;
  const int32_t u2 = (u * u) >> 16;
  const int32_t m = (lm + (((w >> 2) * u2) >> 15) - (12 << 16)) >> 4;   /* Q12 */
  const int32_t pred = q[0] + ((q[1] * u2) >> 16) + ((q[2] * m) >> 12) +
                       ((q[3] * ((m * m) >> 14)) >> 10);
  const int32_t lim = w >> 3;
  int32_t d = pred - w;
  if (d > lim) d = lim;
  else if (d < -lim) d = -lim;
  return w + (d >> 2);
}

static inline __attribute__((always_inline))   /* constant pitch and cubic: no divides by pitch */
int32_t log_position(uint8_t center, const uint16_t a[3],
                            int32_t p, int32_t k) {
  const int32_t ll = log2q(a[0]);
  const int32_t lm = log2q(a[1]);
  const int32_t lr = log2q(a[2]);

  int32_t den = 2 * (2 * lm - ll - lr);
  if (den <= 0) den = 1;

  int32_t num = lr - ll;
  if (num > LOG_NUM_LIMIT) num = LOG_NUM_LIMIT;
  else if (num < -LOG_NUM_LIMIT) num = -LOG_NUM_LIMIT;

  if (den > 1) den = 2 * blend_width(den >> 1, num, lm, width_q[(p == 1267) ? 0 : 1]);

  int32_t o = (p * num) / den;
  if (o > p) o = p;
  else if (o < -p) o = -p;

  const int32_t q = (o * o - (p * p) / 4) / p;
  o += (k * (q * o / p)) >> 16;

  return ((int32_t)center - 2) * p + p / 2 + o;
}

void v3_tracker_init(v3_tracker_t *t) {
  t->center[0] = 10U;
  t->center[1] = 7U;
  t->valid = 0U;
}

void v3_tracker_lock(v3_tracker_t *t, uint8_t x_center, uint8_t y_center) {
  t->center[0] = clamp_center(0U, (int32_t)x_center);
  t->center[1] = clamp_center(1U, (int32_t)y_center);
  t->valid = 1U;
}

void v3_tracker_unlock(v3_tracker_t *t) {
  t->valid = 0U;
}

__attribute__((optimize("O3")))   /* speed only: the pressure probe follows with a fixed deadline */
int v3_tracker_update(v3_tracker_t *t, const uint16_t xa[4], const uint16_t ya[4],
                      uint8_t ovs_gain, int32_t *x_out, int32_t *y_out) {
  const uint16_t *ax[2] = { &xa[1], &ya[1] };
  const uint32_t weak_thr = (uint32_t)WEAK_PEAK_BASE * (uint32_t)ovs_gain;

  uint8_t next_c[2];
  uint8_t need_reread = 0U;

  for (unsigned a = 0U; a < 2U; a++) {
    const uint16_t *v = ax[a];
    uint16_t pk = v[0];
    if (v[1] > pk) pk = v[1];
    if (v[2] > pk) pk = v[2];
    if ((uint32_t)pk <= weak_thr) {
      t->valid = 0U;
      return -1;
    }

    const uint8_t p_idx = peak_index(v);
    int32_t nc = (int32_t)t->center[a] + (int32_t)p_idx - 1;
    next_c[a] = clamp_center((uint8_t)a, nc);

    if (next_c[a] != t->center[a]) {
      const uint32_t big = (uint32_t)v[1] + ((uint32_t)v[1] >> DEFER_SHIFT);
      if ((uint32_t)v[p_idx] > big) {
        need_reread = 1U;
      }
    }
  }

  if (need_reread) {
    uint8_t moved = (uint8_t)(next_c[0] != t->center[0] || next_c[1] != t->center[1]);
    t->center[0] = next_c[0];
    t->center[1] = next_c[1];
    if (moved) {
      return 1;
    }
  }

  for (unsigned a = 0U; a < 2U; a++) {
    const uint16_t *v = ax[a];
    if (2U * (uint32_t)v[1] <= (uint32_t)v[0] + (uint32_t)v[2]) {
      return -1;
    }
    /* Reject flat/empty-floor windows (curvature < ~12000 Q16 -> m^2 < 1.136*l*r).
     * Eliminates ghost tracking on high lift without a hardcoded floor constant. */
    /* Same test in 32 bits: c < s * 35/256 with c = m^2 - l*r, s = l*r. */
    const uint32_t s = (uint32_t)v[0] * v[2];
    const uint32_t m2 = (uint32_t)v[1] * v[1];
    const uint32_t lim = 35U * (s >> 8) + ((35U * (s & 255U) + 255U) >> 8);
    if (m2 < s + lim) {
      return -1;
    }
  }

  int32_t pos[2];
  const int32_t mid_x = ((int32_t)t->center[0] - 2) * 1267 + 633;
  const int32_t mid_y = ((int32_t)t->center[1] - 2) * 1248 + 624;
  pos[0] = log_position(t->center[0], &xa[1], 1267, CUBIC_K_X);
  pos[1] = log_position(t->center[1], &ya[1], 1248, CUBIC_K_Y);
  t->center[0] = next_c[0];
  t->center[1] = next_c[1];
  /* Fitted on the normal read timing only, so not applied while a side button is held.
   * X runs slightly long towards each coil edge, so the next coil took over with a jump back
   * (24-39 units). Fixed curve measured on hover and drag circles, u = offset / pitch:
   * d = u * (-24.8 - 26 u - 57.2 uy^2). The uy term is the pen ring left by the last Y read. */
  if (v3_sensing_band() == V3_BAND_NORMAL) {
    int32_t u = ((pos[0] - mid_x) * 26483) >> 10;          /* Q15 */
    int32_t v = ((pos[1] - mid_y) * 26887) >> 10;
    if (u > 21299) u = 21299; else if (u < -21299) u = -21299;
    if (v > 21299) v = 21299; else if (v < -21299) v = -21299;
    const int32_t k = -6349 - ((6656 * u) >> 15) - ((14643 * ((v * v) >> 15)) >> 15);
    pos[0] += (u * k + (1 << 22)) >> 23;
    /* The Y edge scale follows the prep / Y centre ratio of this same report (pen resonance), and
     * grows when the pen is held high: d = uy * (10.4 - 442 (Y0/Y2 - 0.9) + 27.4 (8800 - Y2)/2000).
     * Both terms are clamped to the measured range. */
    int32_t p = (int32_t)(((uint32_t)ya[0] << 15) / ya[2]) - 29491;
    if (p > 3277) p = 3277; else if (p < -2621) p = -2621;
    int32_t h = 8800 - (int32_t)ya[2];
    if (h < 0) h = 0; else if (h > 2400) h = 2400;
    pos[1] += (v * (2662 - ((p * 221) >> 6) + ((h * 7) >> 1)) + (1 << 22)) >> 23;
  }
  if (pos[0] < 0) pos[0] = 0;
  if (pos[0] > 21200) pos[0] = 21200;
  if (pos[1] < 0) pos[1] = 0;
  if (pos[1] > 13200) pos[1] = 13200;
  *x_out = pos[0];
  *y_out = pos[1];
  return 0;
}

