/*
 * H420X v3 clean 1 kHz firmware (Stage 3b + Stage 4: Pressure + 1 kHz Side Buttons).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdint.h>

#include "tusb.h"
#include "device/dcd.h"

#include "board.h"
#include "gd32f350_regs.h"
#include "report.h"
#include "usb_descriptors.h"
#include "v3_sensing.h"
#include "v3_tracker.h"

#ifndef V3_PRESSURE
#define V3_PRESSURE         0
#endif

#define US_TO_CYC(us)       ((uint32_t)(us) * (CPU_HZ / 1000000UL))
#define FRAME_PERIOD_CYC    (CPU_HZ / 1000UL)      /* 96,000 cycles = 1 ms */
#define IN_EPS_CYC          US_TO_CYC(10U)         /* first burst 10 us after IN XFRC */
#define IN_TIMEOUT_CYC      US_TO_CYC(1100U)
#define PRIME_FRAMES        1024U

#define PEN_STATUS_IN_RANGE   0x80U
#define PEN_STATUS_TIP        0x01U
#define PEN_STATUS_BTN_LOWER  0x02U
#define PEN_STATUS_BTN_UPPER  0x04U
#define PEN_STATUS_AWAY       0x00U

#define SEARCH_MARGIN_AMP     160U     /* per 1x ADC unit (multiplied by ovs_gain=4) */
#define LOCK_CONFIRM_FRAMES   2U
#define LOST_GRACE_FRAMES     4U

void USBFS_IRQHandler(void) {
  dcd_int_handler(0);
}

void tud_mount_cb(void)   { report_fast_reset(); }
void tud_umount_cb(void)  { report_fast_reset(); }
void tud_suspend_cb(bool remote_wakeup_en) { (void)remote_wakeup_en; }
void tud_resume_cb(void)  {}

static void service_usb(void) {
  tud_task();
  report_task();
  uart_poll();
}

static uint32_t wait_for_in(uint8_t published, uint16_t *wait_us_out,
                            uint8_t *timed_out_out) {
  const uint32_t w0 = DWT_CYCCNT;
  service_usb();
  if (!published) {
    *wait_us_out = 0U;
    *timed_out_out = 1U;
    return DWT_CYCCNT;
  }

  uint8_t tmo = 0U;
  uint32_t t_in;
  for (;;) {
    t_in = DWT_CYCCNT;
    if ((USBFS_DIEPINT1 & USBFS_DIEPINT_XFRC) != 0U) {
      break;
    }
    if ((uint32_t)(t_in - w0) > IN_TIMEOUT_CYC) {
      tmo = 1U;
      break;
    }
  }
  USBFS_DIEPINT1 = USBFS_DIEPINT_XFRC;
  report_task();

  const uint32_t us = (t_in - w0) / (CPU_HZ / 1000000UL);
  *wait_us_out = (uint16_t)((us > 255U) ? 255U : us);
  *timed_out_out = tmo;
  return t_in;
}

static void startup_prime(void) {
  uint32_t next_t = DWT_CYCCNT;
  for (uint32_t i = 0U; i < PRIME_FRAMES; i++) {
    next_t += FRAME_PERIOD_CYC;
    while ((int32_t)(DWT_CYCCNT - next_t) < 0) {
      service_usb();
    }
    if (report_fast_ready()) {
      report_set_aux(0U);
      report_publish(0, 0, 0U, PEN_STATUS_AWAY);
      report_task();
    }
  }
}

static uint8_t band_status_bits(uint8_t band) {
  if (band == V3_BAND_UPPER) return PEN_STATUS_BTN_UPPER;
  if (band == V3_BAND_LOWER) return PEN_STATUS_BTN_LOWER;
  return 0U;
}

int main(void) {
  board_init();
  dwt_init();

  const tusb_rhport_init_t rh_init = {
      .role = TUSB_ROLE_DEVICE,
      .speed = TUSB_SPEED_FULL,
  };
  if (!tusb_init(0, &rh_init)) {
    for (;;) {
      uart_poll();
    }
  }
  tud_disconnect();

  report_init();
  v3_sensing_set_service_hook(service_usb);
  __asm volatile ("cpsie i");

  v3_sensing_init();
  tud_connect();

  const uint32_t usb_t0 = DWT_CYCCNT;
  while (!tud_ready() && (uint32_t)(DWT_CYCCNT - usb_t0) < (2UL * CPU_HZ)) {
    service_usb();
  }
  startup_prime();

  v3_tracker_t tracker;
  v3_tracker_init(&tracker);

  const uint8_t gain = v3_sensing_ovs_gain();
  const uint32_t search_margin = (uint32_t)SEARCH_MARGIN_AMP * (uint32_t)gain;

  uint8_t locked = 0U;
  uint8_t confirm_count = 0U;
  uint8_t miss_count = 0U;
  uint8_t last_published = 0U;
  uint8_t sent_away = 1U;
  int32_t last_x = 0, last_y = 0;
  uint32_t frame_counter = 0U;
  uint32_t prev_amp = 0U;
  uint32_t next_start = DWT_CYCCNT + IN_EPS_CYC;

#if V3_PRESSURE
  /* Constant-frequency 1000 Hz tail pressure probe (Band 0: 12p @ T=190 = 505.3 kHz,
   * off=13288, 15.0 us aperture):
   *   - 100% identical every frame -> zero 500 Hz tone on Y (<0.0053 mm aim jitter)
   *   - Hardware-proven 50-count empty gap between max hover (<=116) and min contact (>=156)
   *   - Single scalar, single threshold (L >= 132 on / <= 120 off), zero plug-in ritual. */
  uint16_t p_q10 = 0U;        /* tail * 1024 / y_corr (hover 0..98, contact 108..426) */
#ifdef V3_DIAG_AUX
  uint16_t p_pq9 = 0U;        /* Y0 / Y2 Q9 (optional aux telemetry) */
#endif
  uint16_t p_smooth = 0U;
  uint8_t  p_tip = 0U;
  uint8_t  p_tip_age = 0U;    /* consecutive frames with p_tip==1 (saturates at 255) */
  uint8_t  p_on_cnt = 0U;
  uint8_t  p_off_cnt = 0U;
  uint8_t  p_btn_cool = 0U;
#endif

  for (;;) {
    if (!locked) {
      v3_sensing_led_idle();
      v3_sensing_reset_grid();
      last_published = 0U;
      confirm_count = 0U;
      prev_amp = 0U;
#if V3_PRESSURE
      p_q10 = 0U;
#ifdef V3_DIAG_AUX
      p_pq9 = 0U;
#endif
      p_smooth = 0U;
      p_tip = 0U;
      p_tip_age = 0U;
      p_on_cnt = 0U;
      p_off_cnt = 0U;
      p_btn_cool = 0U;
#endif
      if (!sent_away && report_fast_ready()) {
        report_set_aux(0U);
        report_publish(last_x, last_y, 0U, PEN_STATUS_AWAY);
        report_task();
        sent_away = 1U;
      }

      /* Search normal band first, then upper/lower side-button bands. */
      for (uint8_t b = 0U; b < V3_BAND_COUNT; b++) {
        uint16_t px = 0U, fx = 0U, py = 0U, fy = 0U;
        uint8_t xc = v3_sensing_search_axis(AXIS_X, b, &px, &fx);
        if (xc != 0U && (uint32_t)px >= (uint32_t)fx + search_margin) {
          uint8_t yc = v3_sensing_search_axis(AXIS_Y, b, &py, &fy);
          if (yc != 0U && (uint32_t)py >= (uint32_t)fy + search_margin) {
            v3_sensing_set_band(b);
            v3_tracker_lock(&tracker, xc, yc);
            locked = 1U;
            confirm_count = 0U;
            miss_count = 0U;
            sent_away = 0U;
            next_start = DWT_CYCCNT + IN_EPS_CYC;
            break;
          }
        }
      }
      service_usb();
      continue;
    }

    uint16_t wait_us = 0U;
    uint8_t in_tmo = 0U;
    const uint32_t t_in = wait_for_in(last_published, &wait_us, &in_tmo);
    next_start = t_in + IN_EPS_CYC;

    uint16_t xa[4], ya[4];
    int rc = v3_sensing_read_frame(tracker.center[0], tracker.center[1],
                                   next_start, xa, ya);
    int32_t x = 0, y = 0;
    int tr = (rc == 0) ? v3_tracker_update(&tracker, xa, ya, gain, &x, &y) : -1;

    if (tr == 1) {
      rc = v3_sensing_read_frame(tracker.center[0], tracker.center[1],
                                 DWT_CYCCNT + US_TO_CYC(10U), xa, ya);
      tr = (rc == 0) ? v3_tracker_update(&tracker, xa, ya, gain, &x, &y) : -1;
    }

    /* Block mid-frame button-switch / lift tear frames before publishing:
     *   1. Electromagnetic reciprocity: xa[2] and ya[2] are the same (xc, yc)
     *      coil pair 380 us apart; a >1.5x mismatch means the pen shifted band
     *      mid-frame.
     *   2. Single-frame collapse: a >20% drop in (x_c + y_c) in 1 ms means a
     *      band switch or sudden lift started mid-frame.
     *   3. Outer-coil curvature isotropy: (x1*x3)/x2^2 vs (y1*y3)/y2^2 is
     *      position-invariant; a >2x collapse catches mid-X3/X1/Y3 button tears. */
    if (tr == 0) {
      const uint16_t f56 = v3_sensing_band_floor_56us(v3_sensing_band());
      const uint32_t x_1 = (xa[1] > f56) ? (uint32_t)(xa[1] - f56) : 0U;
      const uint32_t x_c = (xa[2] > f56) ? (uint32_t)(xa[2] - f56) : 0U;
      const uint32_t x_3 = (xa[3] > f56) ? (uint32_t)(xa[3] - f56) : 0U;
      const uint32_t y_1 = (ya[1] > f56) ? (uint32_t)(ya[1] - f56) : 0U;
      const uint32_t y_c = (ya[2] > f56) ? (uint32_t)(ya[2] - f56) : 0U;
      const uint32_t y_3 = (ya[3] > f56) ? (uint32_t)(ya[3] - f56) : 0U;
      const uint32_t cur_amp = x_c + y_c;
      uint8_t cur_tear = 0U;
      if (x_c >= 256U && y_c >= 256U) {
        const uint32_t rx_q8 = (((x_1 >> 3) * (x_3 >> 3)) << 8) / (((x_c >> 3) * (x_c >> 3)) + 1U);
        const uint32_t ry_q8 = (((y_1 >> 3) * (y_3 >> 3)) << 8) / (((y_c >> 3) * (y_c >> 3)) + 1U);
        if (rx_q8 * 8U < ry_q8 * 5U || ry_q8 * 8U < rx_q8 * 5U) {
          cur_tear = 1U;
        }
      }
      if (x_c * 3U < y_c * 2U || y_c * 3U < x_c * 2U ||
          (prev_amp != 0U && cur_amp * 10U < prev_amp * 8U) ||
          cur_tear != 0U) {
        tr = -1;
      } else {
        prev_amp = cur_amp;
      }
    }

    if (tr != 0) {
      /* Event-driven side-button band switch (0 us cost during normal play!):
       * when the current band collapses/flattens, check all 3 bands on this coil. */
      const uint8_t nb = v3_sensing_probe_bands(tracker.center[0], tracker.center[1],
                                                search_margin);
      if (nb < V3_BAND_COUNT && nb != v3_sensing_band()) {
        v3_sensing_set_band(nb);
        confirm_count = LOCK_CONFIRM_FRAMES - 1U;  /* discard 1 transient post-switch frame (3-4 ms switch) */
        miss_count = 0U;
        last_published = 0U;
        prev_amp = 0U;
#if V3_PRESSURE
        p_q10 = 0U;
        p_on_cnt = 0U;
        p_off_cnt = 0U;
        p_btn_cool = 3U;
        if (nb != V3_BAND_NORMAL && p_tip_age < 16U) {
          p_tip = 0U;
          p_tip_age = 0U;
          p_smooth = 0U;
        }
#endif
        continue;
      }
      last_published = 0U;
      if (++miss_count >= LOST_GRACE_FRAMES) {
        locked = 0U;
        v3_tracker_unlock(&tracker);
      }
      continue;
    }

    miss_count = 0U;
    if (confirm_count < LOCK_CONFIRM_FRAMES) {
      confirm_count++;
      last_published = 0U;
      continue;
    }
    v3_sensing_led_tracking();
    frame_counter++;

    const uint8_t cur_b = v3_sensing_band();
    uint8_t status = (uint8_t)(PEN_STATUS_IN_RANGE | band_status_bits(cur_b));
    uint16_t pressure = 0U;

#if V3_PRESSURE
    if (p_tip) {
      status |= PEN_STATUS_TIP;
      pressure = p_smooth;
    }
#ifdef V3_DIAG_AUX
    /* Optional 1000 Hz telemetry in vendor aux bytes (disabled in release for stock-clean HID). */
    {
      const uint16_t hi_b = ((p_q10 >> 1) > 255U) ? 255U : (uint16_t)(p_q10 >> 1);
      const uint16_t lo_b = (p_pq9 <= 256U) ? 0U
                          : (((p_pq9 - 256U) >> 1) > 255U ? 255U : ((p_pq9 - 256U) >> 1));
      report_set_aux((uint16_t)((hi_b << 8) | lo_b));
    }
#else
    report_set_aux(0U);
#endif
#else
    report_set_aux(0U);
#endif
    report_publish(x, y, pressure, status);
    report_task();
    last_x = x;
    last_y = y;
    last_published = 1U;

#if V3_PRESSURE
    /* Post-publish 1000 Hz constant-frequency tail probe (12p, 15 us):
     *   - Band 0: 505.3 kHz @ off=13288 (proven RC22/23: hover 44..98, contact 112..426)
     *   - Band 1: 505.3 kHz (ABOVE 494.8 kHz) @ off=13320 (destructive hover null, rises on press)
     *   - Band 2: 484.8 kHz (ABOVE 475.2 kHz) @ off=13268 (destructive hover null, rises on press) */
    {
      v3_sensing_set_tail_offset((cur_b == V3_BAND_NORMAL) ? V3_B0_TAIL_OFF
                               : ((cur_b == V3_BAND_UPPER) ? 13320U : 13268U));
      const uint32_t p_cyc = (uint32_t)v3_sensing_probe_hi_period(cur_b);
      const uint16_t tail = v3_sensing_tail_probe(tracker.center[0], tracker.center[1],
                                                  p_cyc, t_in + FRAME_PERIOD_CYC);
      if (tail != 0U) {
        const uint16_t f_tail = v3_sensing_tail_floor_hi(cur_b);
        const uint16_t f56 = v3_sensing_band_floor_56us(cur_b);
        const uint32_t t_corr = (tail > f_tail) ? (uint32_t)(tail - f_tail) : 0U;
        const uint32_t y_corr = (ya[2] > f56) ? (uint32_t)(ya[2] - f56) : 1U;
        const uint32_t scale_q = (cur_b == V3_BAND_NORMAL) ? 1024U
                               : ((cur_b == V3_BAND_UPPER) ? 878U : 805U);
        const uint32_t q10_raw = (t_corr * scale_q) / y_corr;
        p_q10 = (uint16_t)((q10_raw > 2047U) ? 2047U : q10_raw);
#ifdef V3_DIAG_AUX
        const uint16_t f_prep = v3_sensing_prep_floor_56us(cur_b);
        const uint32_t y0_corr = (ya[0] > f_prep) ? (uint32_t)(ya[0] - f_prep) : 0U;
        const uint32_t pq9_raw = (y0_corr * 512U) / y_corr;
        p_pq9 = (uint16_t)((pq9_raw > 1023U) ? 1023U : pq9_raw);
#endif

        /* While a side button is held (Band 1 / Band 2), hold pre-button tip & pressure
         * cleanly (0 hover false clicks, no sudden drop to 0 during pen-down). */
        if (cur_b != V3_BAND_NORMAL) {
          p_on_cnt = 0U;
          p_off_cnt = 0U;
          if (y_corr < search_margin) {
            p_tip = 0U;
            p_tip_age = 0U;
            p_smooth = 0U;
          }
          continue;
        }

        const uint16_t on_thr  = 108U;
        const uint16_t off_thr = 100U;
        const uint32_t full_ex = 256U;

        if (p_btn_cool != 0U) {
          p_btn_cool--;
          p_on_cnt = 0U;
          p_off_cnt = 0U;
        } else if (!p_tip) {
          if (y_corr >= search_margin && p_q10 >= on_thr) {
            if (++p_on_cnt >= 2U) {   /* 2 ms confirmation */
              p_tip = 1U;
              p_tip_age = 1U;
              p_off_cnt = 0U;
              p_smooth = 128U;
            }
          } else {
            p_on_cnt = 0U;
          }
          if (!p_tip) {
            p_smooth = 0U;
          }
        } else {
          if (p_tip_age < 255U) {
            p_tip_age++;
          }
          if (y_corr < search_margin || p_q10 <= off_thr) {
            if (++p_off_cnt >= 4U) {  /* 4 ms clean lift release */
              p_tip = 0U;
              p_tip_age = 0U;
              p_on_cnt = 0U;
              p_off_cnt = 0U;
              p_smooth = 0U;
            }
          } else {
            p_off_cnt = 0U;
          }
          if (p_tip) {
            uint32_t ex = (p_q10 > off_thr) ? (uint32_t)(p_q10 - off_thr) : 0U;
            /* With the 25-pulse read step the scalar still reads ~187 in light contact but
             * only ~293 at a hard press (356 is full scale). Keep the light end as it is and
             * stretch the part above 187 so that 293 reaches full scale. */
            if (ex > 87U) ex += ((ex - 87U) * 19U) >> 5;
            if (ex > full_ex) ex = full_ex;
            const uint32_t p_lin = (ex * 8063U) / full_ex;
            uint32_t raw_p = 128U + ((p_lin + (p_lin * p_lin) / 8063U) >> 1);
            if (raw_p > 8191U) raw_p = 8191U;
            p_smooth = (uint16_t)((p_smooth * 7U + raw_p + 4U) >> 3);
          }
        }
      }
    }
#endif
  }
}
