/*
 * H420X v3 clean deterministic three-coil log-domain tracker.
 *
 * Same-frame fit only: no smoothing, no filtering, no online learners.
 * Geometry and constants:
 *   - Edge extension: X 2..18, Y 2..12
 *   - Ownership hysteresis: 1/64 (stops boundary ping-pong)
 *   - Odd cubic correction: X = 18000, Y = 12000
 *   - Fixed edge corrections for X and Y from the same report's reads
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef H420X_V3_TRACKER_H
#define H420X_V3_TRACKER_H

#include <stdint.h>

typedef struct {
  uint8_t center[2];
  uint8_t valid;
} v3_tracker_t;

void v3_tracker_init(v3_tracker_t *t);
void v3_tracker_lock(v3_tracker_t *t, uint8_t x_center, uint8_t y_center);
void v3_tracker_unlock(v3_tracker_t *t);

/* Returns:
 *   0 = valid position in *x_out, *y_out
 *   1 = neighbor exceeded center by >25%: center updated, caller may re-read
 *  -1 = weak signal (lost lock)
 */
int v3_tracker_update(v3_tracker_t *t, const uint16_t xa[4], const uint16_t ya[4],
                      uint8_t ovs_gain, int32_t *x_out, int32_t *y_out);

#endif /* H420X_V3_TRACKER_H */
