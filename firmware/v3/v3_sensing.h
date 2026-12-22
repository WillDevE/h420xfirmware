/*
 * H420X v3 sensing engine (96 MHz, Stage 3b + Stage 4: 1 kHz Pressure + Side Buttons).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef H420X_V3_SENSING_H
#define H420X_V3_SENSING_H

#include <stdint.h>
#include "sensing.h"

#define V3_MODE_COUNT 4U

/* Normal-band read step: 25 pulses, 11958 cycles. That is 3 excitation periods shorter than
 * v3.0.0 with the same pen-ring phase, settle and aperture. An interference tone that used to
 * alternate sign from read to read now lands in phase on all three coils, where the fit
 * cancels it. The tail offset keeps the burst-end-to-probe delay of v3.0.0 plus one ring
 * period. */
#define V3_B0_PULSES    25U
#define V3_B0_STEP      11958U
#define V3_B0_TAIL_OFF  13244U

/* Active pen frequency band (0 = normal/tip, 1 = upper button, 2 = lower button). */
#define V3_BAND_NORMAL 0U
#define V3_BAND_UPPER  1U
#define V3_BAND_LOWER  2U
#define V3_BAND_COUNT  3U

typedef void (*v3_service_fn)(void);

void v3_sensing_init(void);
void v3_sensing_set_service_hook(v3_service_fn fn);
void v3_sensing_set_mode(uint8_t mode);
void v3_sensing_set_band(uint8_t band);
uint8_t v3_sensing_band(void);
void v3_sensing_reset_grid(void);
uint8_t v3_sensing_adc_ok(void);
uint8_t v3_sensing_ovs_gain(void);

void v3_sensing_led_idle(void);
void v3_sensing_led_tracking(void);

/* Search an axis at `band`, returning 1-based best coil + peak & empty floor. */
uint8_t v3_sensing_search_axis(uint8_t axis, uint8_t band,
                               uint16_t *peak_out, uint16_t *floor_out);

/* Fast 3-band probe on (x_center, y_center) when active band collapses/flattens.
 * Returns winning band (0..2) if excess > margin, else 0xFF (pen away). */
uint8_t v3_sensing_probe_bands(uint8_t x_center, uint8_t y_center, uint32_t margin);

/* 7-read 1 kHz cadence frame in the active band (Y0 prep + Y1..Y3 + X1..X3). */
int v3_sensing_read_frame(uint8_t x_center, uint8_t y_center, uint32_t start_at,
                          uint16_t xa[4], uint16_t ya[4]);

/* Post-publish tail pressure probe on (x_center, y_center) at `period` cycles. */
void v3_sensing_set_tail_offset(uint32_t cyc_after_x3);
uint16_t v3_sensing_tail_probe(uint8_t x_center, uint8_t y_center,
                               uint32_t period, uint32_t next_in_at);

/* Boot-measured opposite-corner empty-coil floors (14-bit 4x OVS units). */
uint16_t v3_sensing_floor_56us(void);
uint16_t v3_sensing_floor_20us(void);
uint16_t v3_sensing_band_floor_56us(uint8_t band);
uint16_t v3_sensing_prep_floor_56us(uint8_t band);
uint16_t v3_sensing_tail_floor_hi(uint8_t band);
uint16_t v3_sensing_tail_floor_hi2(uint8_t band);
uint8_t v3_sensing_probe_hi_period(uint8_t band);
uint8_t v3_sensing_probe_hi2_period(uint8_t band);

uint8_t v3_sensing_last_first_late(void);
uint8_t v3_sensing_last_any_late(void);
uint8_t v3_sensing_last_adc_timeout(void);

#endif /* H420X_V3_SENSING_H */
