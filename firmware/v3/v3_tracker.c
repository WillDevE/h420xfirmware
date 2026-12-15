/*
 * H420X v3 clean deterministic three-coil log-domain tracker.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "v3_tracker.h"

#define HYST_SHIFT     6U      /* 1/64 ownership hysteresis (stops boundary ping-pong) */
#define DEFER_SHIFT    2U      /* re-read immediately if neighbor > 125% center */
#define WEAK_PEAK_BASE 150U
#define CUBIC_K_X      0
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

static int32_t log2q(uint32_t a) {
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

static int32_t log_position(uint8_t center, const uint16_t a[3],
                            int32_t p, int32_t k) {
  const int32_t ll = log2q(a[0]);
  const int32_t lm = log2q(a[1]);
  const int32_t lr = log2q(a[2]);

  int32_t den = 2 * (2 * lm - ll - lr);
  if (den <= 0) den = 1;

  int32_t num = lr - ll;
  if (num > LOG_NUM_LIMIT) num = LOG_NUM_LIMIT;
  else if (num < -LOG_NUM_LIMIT) num = -LOG_NUM_LIMIT;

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

int v3_tracker_update(v3_tracker_t *t, const uint16_t xa[4], const uint16_t ya[4],
                      uint8_t ovs_gain, int32_t *x_out, int32_t *y_out) {
  const uint16_t *ax[2] = { &xa[1], &ya[1] };
  const int32_t pitch[2] = { 1267, 1248 };
  const int32_t cubic[2] = { CUBIC_K_X, CUBIC_K_Y };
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
    if ((uint64_t)v[1] * (uint64_t)v[1] * 256ULL <
        (uint64_t)v[0] * (uint64_t)v[2] * 291ULL) {
      return -1;
    }
  }

  int32_t pos[2];
  for (unsigned a = 0U; a < 2U; a++) {
    pos[a] = log_position(t->center[a], ax[a], pitch[a], cubic[a]);
    t->center[a] = next_c[a];
  }
  if (pos[0] < 0) pos[0] = 0;
  if (pos[0] > 21200) pos[0] = 21200;
  if (pos[1] < 0) pos[1] = 0;
  if (pos[1] > 13200) pos[1] = 13200;
  *x_out = pos[0];
  *y_out = pos[1];
  return 0;
}
