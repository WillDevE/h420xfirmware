/*
 * H420X v3 sensing engine (96 MHz, Stage 3b + Stage 4).
 *
 * Key upgrades:
 *   - True opposite-corner empty-coil floor calibration at boot (min of (X1,Y1)
 *     and (X19,Y13) with actual TX/RX excitation -> cancels both integrator DC
 *     and coil/mux feedthrough with zero hardcoded constants).
 *   - 100% tail-probe coverage (15 us aperture, 5 us decay gap -> ~52 us total,
 *     fits every frame with ~25 us IN-wait margin, eliminating the 250 Hz on/off
 *     Y modulation seen in Stage 3a).
 *   - Event-driven 3-band 1 kHz side button tracking:
 *       Band 0 (Normal): T=186 (516.1 kHz), 28p prep / 26p used
 *       Band 1 (Upper):  T=192 (500.0 kHz), 26p prep / 24p used
 *       Band 2 (Lower):  T=204 (470.6 kHz), 24p prep / 22p used
 *     Zero extra reads during normal play; 3-read band probe only on collapse.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "v3_sensing.h"
#include "gd32f350_regs.h"

#define V3_FRAME_CYC            96000U   /* 1000.00 us */
#ifndef V3_PRESSURE
#define V3_PRESSURE             0
#endif

#define V3_DWELL_LEAD_CYC       384U     /* 4.00 us TX mux lead before PA3 rise */
#define V3_PA15_SETTLE_CYC      224U     /* 2.33 us PA15 low before PA3 rise */
#define V3_LEAD_EXTRA_CYC       12U      /* 0.125 us */
#define V3_TRAIL_EXTRA_CYC      223U     /* 2.32 us */
#define V3_PA2_LOW_CYC          624U     /* 6.50 us after PA3 fall */
#define V3_ADC1_AFTER_PA2_CYC   5224U    /* 54.42 us + 4.33 us 4x OVS (7-read 28p global optimum) */
#define V3_PA2_HIGH_EXTRA_CYC   348U     /* 3.63 us minimum after ADC trigger */
#define V3_MAX_WAIT_CYC         28800U   /* 300 us safety cap */

/* Tail pressure probe (100% constant per band -> ZERO 500 Hz tone on Y!):
 *   Band 0: 12p @ T=190 (505.3 kHz), off=13288 (proven RC22/23 hover 44..98, contact 112..426)
 *   Band 1: 12p @ T=190 (505.3 kHz, ABOVE 494.8 kHz), off=13320 (destructive hover null, rises on press)
 *   Band 2: 12p @ T=198 (484.8 kHz, ABOVE 475.2 kHz), off=13268 (destructive hover null, rises on press) */
#define V3_TAIL_PULSES          12U
#define V3_TAIL_ADC1_CYC        1440U    /* 15.00 us hardware-proven integration aperture */
#define V3_TAIL_AFTER_X3_DEF    V3_B0_TAIL_OFF   /* Band 0 constant cycle-exact offset (mod 4 == 0) */
#define V3_TAIL_WORK_CYC        5140U    /* 53.54 us at T=182 (+13 cyc per extra period cyc) */
#define V3_TAIL_IN_RESERVE_CYC  480U     /* 5.0 us reserve before next IN */

/* GD32F350 ADC_OVSAMPCTL: OVSEN=1, OVSR=1 (4x), OVSS=0 (14-bit raw sum 0..16380). */
#define ADC_OVSAMP_4X_RAW       ((1UL << 0) | (1UL << 2))

typedef struct {
  uint8_t  period;       /* excitation period in 96 MHz cycles */
  uint8_t  probe_hi;     /* +8 kHz tail pressure probe period */
  uint8_t  probe_hi2;    /* +16 kHz bin-11 hover-rejection probe period */
  uint8_t  prep_pulses;  /* Y0 prep pulses */
  uint8_t  used_pulses;  /* Y1..Y3, X1..X3 pulses */
  uint16_t prep_step;    /* Y0 -> Y1 step */
  uint16_t used_step;    /* Y1..X3 step (same ring phase class mod period) */
} v3_band_cfg_t;

static const v3_band_cfg_t band_table[V3_BAND_COUNT] = {
  /* 0: Normal (516.1 kHz, tail 505.3 kHz): symmetric 7-read 28p ALL-7 (0 circle seam jumps!) */
  { 186U, 190U, 190U, V3_B0_PULSES, V3_B0_PULSES, V3_B0_STEP, V3_B0_STEP },
  /* 1: Upper side button (494.8 kHz): symmetric 24p ALL-7, step%194=56 (0.289 quadrature -> 0 seam ping-pong) */
  { 194U, 190U, 190U, 24U, 24U, 12084U, 12084U },
  /* 2: Lower side button (475.2 kHz): symmetric 22p ALL-7, step%202=58 (0.287 quadrature -> 0 seam ping-pong) */
  { 202U, 198U, 198U, 22U, 22U, 11976U, 11976U },
};

static uint8_t cur_band = V3_BAND_NORMAL;
static uint8_t adc_ok;
static v3_service_fn service_hook;

static uint32_t grid_ref;
static uint8_t  grid_valid;
static uint32_t last_x3_start;
static uint32_t tail_after_x3 = V3_TAIL_AFTER_X3_DEF;

static uint16_t boot_floor_56us;
static uint16_t boot_floor_20us;
static uint16_t boot_band_floor[V3_BAND_COUNT];
static uint16_t boot_prep_floor[V3_BAND_COUNT];
static uint16_t boot_tail_floor_hi[V3_BAND_COUNT];
static uint16_t boot_tail_floor_hi2[V3_BAND_COUNT];

static uint8_t last_first_late;
static uint8_t last_any_late;
static uint8_t last_adc_timeout;

static inline uint32_t irq_save(void) {
  uint32_t mask;
  __asm volatile ("mrs %0, primask\n cpsid i" : "=r"(mask) :: "memory");
  return mask;
}

static inline void irq_restore(uint32_t mask) {
  __asm volatile ("msr primask, %0" :: "r"(mask) : "memory");
}

static inline void wait_until(uint32_t deadline) {
  while ((int32_t)(DWT_CYCCNT - deadline) < 0) {
  }
}

__attribute__((naked, noinline, aligned(4)))
static void wait_exact(uint32_t deadline) {
  __asm volatile(
    "  ldr    r2, 3f\n"
    "  sub    r1, r0, #40\n"
    "1:\n"
    "  ldr    r3, [r2]\n"
    "  subs   r3, r3, r1\n"
    "  bmi    1b\n"
    "  ldr    r3, [r2]\n"
    "  subs   r3, r0, r3\n"
    "  subs   r3, #12\n"
    "  usat   r3, #5, r3\n"
    "  adr    r1, 2f\n"
    "  sub.w  r1, r1, r3, lsl #2\n"
    "  orr.w  r1, r1, #1\n"
    "  bx     r1\n"
    "  .p2align 2\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "  add.w  r12, r12, #0\n"
    "2:\n"
    "  bx     lr\n"
    "  .p2align 2\n"
    "3:\n"
    "  .word  0xE0001004\n"
  );
}

static inline void mux_select_tx(const mux_entry_t *e) {
  GPIOB_OCTL &= (e->selector >> 16);
  GPIOA_OCTL = (GPIOA_OCTL & ~0xE0U) | (e->mask & 0xE0U);
}

static inline void mux_select_rx(const mux_entry_t *e) {
  GPIOA_OCTL = (GPIOA_OCTL & ~0xE0U) | (e->mask & 0xE0U);
  GPIOB_OCTL &= (e->selector >> 16);
}

/* Snap `s` up to LCM(4, period) lattice anchored at `grid_ref + 96000`
 * (2*186 = 372 cyc = 3.875 us max wait; locks both ring phase and 24 MHz ADC phase). */
static uint32_t align_grid(uint32_t s, uint32_t period) {
  if (!grid_valid) {
    return s;
  }
  const uint32_t mult = ((period & 1U) != 0U) ? 4U : (((period & 3U) != 0U) ? 2U : 1U);
  const uint32_t grid = period * mult;
  const uint32_t anchor = grid_ref + V3_FRAME_CYC - 16U * grid;
  const int32_t delta = (int32_t)(s - anchor);
  if (delta <= 0) {
    return s;
  }
  const uint32_t rem = (uint32_t)delta % grid;
  return s + ((rem != 0U) ? (grid - rem) : 0U);
}

static uint16_t read_one_custom(const mux_entry_t *tx, const mux_entry_t *rx,
                                uint32_t *t_io, uint8_t is_first,
                                uint32_t period, uint8_t pulses,
                                uint32_t adc1_cyc, uint8_t *late_out,
                                uint8_t *tmo_out) {
  const uint32_t high = period >> 1;

  const uint32_t pre = *t_io - V3_DWELL_LEAD_CYC;
  const int32_t rem = (int32_t)(pre - DWT_CYCCNT);
  if (rem > 64 && rem <= (int32_t)V3_MAX_WAIT_CYC) {
    wait_exact(pre);
  } else if (rem > 0 && rem <= (int32_t)V3_MAX_WAIT_CYC) {
    wait_until(pre);
  }

  GPIOB_OCTL |= 0x78U;
  mux_select_tx(tx);
  gpio_mode(GPIOA_BASE, 15U, GPIO_MODE_OUTPUT);
  GPIOA_BC = (1UL << 15);

  const uint32_t earliest = DWT_CYCCNT + V3_PA15_SETTLE_CYC;
  uint32_t start = *t_io;
  if ((int32_t)(earliest - start) > 0) {
    start = earliest;
    *late_out = 1U;
  } else {
    *late_out = 0U;
  }
  (void)is_first;
  *t_io = start;

  wait_exact(start);
  GPIOA_BOP = (1UL << 3);

  uint32_t edge = start + high + V3_LEAD_EXTRA_CYC;
  for (unsigned i = 0U; i < pulses; i++) {
    wait_exact(edge);
    GPIOA_BOP = (1UL << 15);
    wait_exact(edge + high);
    GPIOA_BC = (1UL << 15);
    edge += period;
  }

  const uint32_t t_end = edge + high + V3_TRAIL_EXTRA_CYC;
  wait_exact(t_end);
  GPIOA_BC = (1UL << 3);
  gpio_mode(GPIOA_BASE, 15U, GPIO_MODE_INPUT);
  gpio_pull(GPIOA_BASE, 15U, GPIO_PULL_NONE);
  GPIOB_OCTL |= 0x78U;
  mux_select_rx(rx);

  const uint32_t t_lo = t_end + V3_PA2_LOW_CYC;
  wait_exact(t_lo);
  GPIOA_BC = (1UL << 2);

  const uint32_t t_adc = t_lo + adc1_cyc;
  ADC_SAMPT1 = (ADC_SAMPT1 & ~(7UL << 12)) | (ADC_SAMPT_13_5 << 12);
  ADC_STAT = 0U;
  wait_exact(t_adc);
  ADC_CTL1 |= ADC_CTL1_SWRCST;

  uint32_t tmo = 20000U;
  while ((ADC_STAT & ADC_STAT_EOC) == 0U) {
    if (--tmo == 0U) {
      *tmo_out = 1U;
      GPIOA_BOP = (1UL << 2);
      GPIOB_OCTL |= 0x78U;
      return 0U;
    }
  }
  delay_cycles_exact(12U);
  const uint16_t val = (uint16_t)(ADC_RDATA & 0xFFFFU);
  ADC_STAT = 0U;

  wait_until(t_adc + V3_PA2_HIGH_EXTRA_CYC);
  GPIOA_BOP = (1UL << 2);
  GPIOB_OCTL |= 0x78U;
  return val;
}

static void pa1_led_init(void) {
  /* Plain static GPIO output on PA1 (no TIMER1 PWM clock next to PA4 ADC). */
  gpio_mode(GPIOA_BASE, 1U, GPIO_MODE_OUTPUT);
  GPIOA_BOP = (1UL << 1);
}

/* Measure true empty-coil + TX-feedthrough floor at boot by sampling two
 * opposite corners (X1,Y1) and (X19,Y13) and taking the minimum. */
static uint16_t measure_corner_floor(uint32_t period, uint8_t pulses, uint32_t adc1_cyc) {
  uint32_t sum_a = 0U, sum_b = 0U;
  for (unsigned i = 0U; i < 4U; i++) {
    uint8_t late = 0U, tmo = 0U;
    uint32_t t = DWT_CYCCNT + V3_DWELL_LEAD_CYC + 64U;
    sum_a += read_one_custom(&x_mux[0], &y_mux[0], &t, 0U, period, pulses, adc1_cyc, &late, &tmo);
    delay_us(40U);
    t = DWT_CYCCNT + V3_DWELL_LEAD_CYC + 64U;
    sum_b += read_one_custom(&x_mux[COIL_COUNT_X - 1U], &y_mux[COIL_COUNT_Y - 1U],
                             &t, 0U, period, pulses, adc1_cyc, &late, &tmo);
    delay_us(40U);
  }
  const uint16_t fa = (uint16_t)(sum_a >> 2);
  const uint16_t fb = (uint16_t)(sum_b >> 2);
  return (fa < fb) ? fa : fb;
}

void v3_sensing_led_idle(void)     { GPIOA_BOP = (1UL << 1); }
void v3_sensing_led_tracking(void) { GPIOA_BC  = (1UL << 1); }
void v3_sensing_set_service_hook(v3_service_fn fn) { service_hook = fn; }
uint8_t v3_sensing_adc_ok(void)    { return adc_ok; }
uint8_t v3_sensing_ovs_gain(void)  { return 4U; }
void v3_sensing_reset_grid(void)   { grid_valid = 0U; }
void v3_sensing_set_mode(uint8_t mode) { (void)mode; grid_valid = 0U; }

void v3_sensing_set_band(uint8_t band) {
  if (band >= V3_BAND_COUNT) band = V3_BAND_NORMAL;
  if (band != cur_band) {
    cur_band = band;
    grid_valid = 0U;
  }
}

uint8_t v3_sensing_band(void) {
  return cur_band;
}

void v3_sensing_init(void) {
  adc_ok = 0U;
  RCU_AHBEN |= RCU_AHBEN_GPIOA | RCU_AHBEN_GPIOB;
  RCU_APB2EN |= RCU_APB2EN_ADC;

  pa1_led_init();

  for (unsigned pin = 2U; pin <= 3U; pin++) {
    gpio_mode(GPIOA_BASE, pin, GPIO_MODE_OUTPUT);
  }
  for (unsigned pin = 5U; pin <= 7U; pin++) {
    gpio_mode(GPIOA_BASE, pin, GPIO_MODE_OUTPUT);
  }
  gpio_mode(GPIOA_BASE, 15U, GPIO_MODE_OUTPUT);
  for (unsigned pin = 3U; pin <= 7U; pin++) {
    gpio_mode(GPIOB_BASE, pin, GPIO_MODE_OUTPUT);
  }

  GPIO_OSPD0(GPIOA_BASE) = (1UL << 2) | (3UL << 18) | (3UL << 20) | (3UL << 30);
  GPIO_OSPD1(GPIOA_BASE) = 0UL;
  GPIO_OSPD0(GPIOB_BASE) = (1UL << 14);
  GPIO_OSPD1(GPIOB_BASE) = 0UL;

  GPIOA_BC = (1UL << 15) | (1UL << 3);
  GPIOA_BOP = (1UL << 2);
  GPIOB_OCTL &= ~0x78U;
  gpio_mode(GPIOA_BASE, 4U, GPIO_MODE_ANALOG);

  /* ADC clock = APB2 / 2 = 24 MHz. */
  RCU_CFG0 = (RCU_CFG0 & ~RCU_CFG0_ADCPSC_MASK) | (0UL << 14);
  RCU_CFG2 = (RCU_CFG2 & ~(RCU_CFG2_ADCPSC2 | RCU_CFG2_ADCSEL)) | RCU_CFG2_ADCSEL;
  ADC_OVSAMPCTL = 0UL;
  ADC_CTL1 = ADC_CTL1_ADCON;
  delay_us(4U);

  uint32_t tmo = 200000U;
  ADC_CTL1 |= ADC_CTL1_RSTCLB;
  while ((ADC_CTL1 & ADC_CTL1_RSTCLB) != 0U) {
    if (--tmo == 0U) return;
  }
  tmo = 200000U;
  ADC_CTL1 |= ADC_CTL1_CLB;
  while ((ADC_CTL1 & ADC_CTL1_CLB) != 0U) {
    if (--tmo == 0U) return;
  }
  adc_ok = 1U;

  ADC_CTL0 = ADC_CTL0_SM;
  ADC_CTL1 = (ADC_CTL1 & ~(ADC_CTL1_CTN | ADC_CTL1_DMA | ADC_CTL1_ETSRC_MASK)) |
             ADC_CTL1_ETERC | ADC_CTL1_ETSRC_SOFTWARE;
  ADC_RSQ0 = 0U;
  ADC_RSQ1 = 0U;
  ADC_RSQ2 = ADC_PIN_CHANNEL;

  /* Enable 4x 14-bit hardware oversampling (ADC_SAMPT_13_5 @ 24 MHz = 4.33 us). */
  ADC_CTL1 &= ~ADC_CTL1_ADCON;
  ADC_OVSAMPCTL = ADC_OVSAMP_4X_RAW;
  ADC_CTL1 |= ADC_CTL1_ADCON;
  delay_us(4U);

  /* Calibrate true empty-coil floors for every band's drive (64.5 us) and tail probes (15 us). */
  const uint32_t mask = irq_save();
  for (uint8_t b = 0U; b < V3_BAND_COUNT; b++) {
    boot_band_floor[b] = measure_corner_floor(band_table[b].period, band_table[b].used_pulses,
                                              V3_ADC1_AFTER_PA2_CYC);
    boot_prep_floor[b] = measure_corner_floor(band_table[b].period, band_table[b].prep_pulses,
                                              V3_ADC1_AFTER_PA2_CYC);
    boot_tail_floor_hi[b] = measure_corner_floor(band_table[b].probe_hi, V3_TAIL_PULSES,
                                                 V3_TAIL_ADC1_CYC);
    boot_tail_floor_hi2[b] = measure_corner_floor(band_table[b].probe_hi2, V3_TAIL_PULSES,
                                                  V3_TAIL_ADC1_CYC);
  }
  boot_floor_56us = boot_band_floor[0];
  boot_floor_20us = boot_tail_floor_hi[0];
  irq_restore(mask);

  cur_band = V3_BAND_NORMAL;
  grid_valid = 0U;
  tail_after_x3 = V3_TAIL_AFTER_X3_DEF;
}

int v3_sensing_read_frame(uint8_t x_center, uint8_t y_center, uint32_t start_at,
                          uint16_t xa[4], uint16_t ya[4]) {
  if (x_center < 2U || x_center > COIL_COUNT_X ||
      y_center < 2U || y_center > COIL_COUNT_Y) {
    return -1;
  }

  const mux_entry_t *txs[7];
  const mux_entry_t *rxs[7];
  uint16_t *dst[7];

  const mux_entry_t *tx_y = &x_mux[x_center - 1U];
  /* Slot 0 (Y0 prep): identical TX/step to Y1..Y3 so Y1..Y3 have matching residual
   * ring across all press frequencies (0 coil-seam jumps in hover & contact circles). */
  txs[0] = tx_y;
  rxs[0] = &y_mux[y_center - 1U];
  dst[0] = &ya[0];
  for (uint8_t slot = 1U; slot < 4U; slot++) {
    int32_t c = (int32_t)y_center - 2 + (int32_t)slot;
    if (c < 1) c = 1;
    if (c > (int32_t)COIL_COUNT_Y) return -1;
    txs[slot] = tx_y;
    rxs[slot] = &y_mux[c - 1];
    dst[slot] = &ya[slot];
  }

  const mux_entry_t *tx_x = &y_mux[y_center - 1U];
  xa[0] = 0U;
  for (uint8_t slot = 1U; slot < 4U; slot++) {
    int32_t c = (int32_t)x_center - 2 + (int32_t)slot;
    if (c < 1) c = 1;
    if (c > (int32_t)COIL_COUNT_X) return -1;
    txs[3U + slot] = tx_x;
    rxs[3U + slot] = &x_mux[c - 1];
    dst[3U + slot] = &xa[slot];
  }

  const v3_band_cfg_t *b = &band_table[cur_band];
  const uint32_t mask = irq_save();

  /* Apply grid alignment BEFORE read_one_custom() so Y0's TX mux + PA15 settle
   * stays an exact V3_DWELL_LEAD_CYC (4.00 us) every frame. */
  const uint32_t min_start = DWT_CYCCNT + V3_DWELL_LEAD_CYC + 320U;
  uint32_t t = start_at;
  if ((int32_t)(min_start - t) > 0) {
    t = min_start;
  }
  t = align_grid(t, (uint32_t)b->period);
  uint8_t first_late = 0U;
  uint8_t any_late = 0U;
  uint8_t any_tmo = 0U;

  for (unsigned k = 0U; k < 7U; k++) {
    uint8_t late = 0U, tmo = 0U;
    const uint8_t pulses = (k == 0U) ? b->prep_pulses : b->used_pulses;
    uint16_t v = read_one_custom(txs[k], rxs[k], &t, (uint8_t)(k == 0U),
                                 (uint32_t)b->period, pulses,
                                 V3_ADC1_AFTER_PA2_CYC, &late, &tmo);
    *dst[k] = v;
    if (k == 0U) {
      grid_ref = t;
      grid_valid = 1U;
      first_late = late;
      t += b->prep_step;
    } else {
      if (k == 6U) {
        last_x3_start = t;
      }
      any_late |= late;
      t += b->used_step;
    }
    any_tmo |= tmo;
  }

  irq_restore(mask);
  last_first_late = first_late;
  last_any_late = any_late;
  last_adc_timeout = any_tmo;
  return any_tmo ? -1 : 0;
}

void v3_sensing_set_tail_offset(uint32_t cyc_after_x3) {
  if (cyc_after_x3 < 12900U) cyc_after_x3 = 12900U;
  if (cyc_after_x3 > 16000U) cyc_after_x3 = 16000U;
  tail_after_x3 = cyc_after_x3 & ~3UL;  /* keep 24 MHz ADC phase locked (mod 4 == 0) */
}

uint16_t v3_sensing_tail_probe(uint8_t x_center, uint8_t y_center,
                               uint32_t period, uint32_t next_in_at) {
  if (x_center < 1U || x_center > COIL_COUNT_X ||
      y_center < 1U || y_center > COIL_COUNT_Y) {
    return 0U;
  }
  uint32_t start = last_x3_start + tail_after_x3;
  const uint32_t work_cyc = V3_TAIL_WORK_CYC + ((period > 182U) ? ((period - 182U) * 13U) : 0U);
  const uint32_t mask = irq_save();
  const uint32_t now = DWT_CYCCNT;
  if ((int32_t)(start - now) < (int32_t)(V3_DWELL_LEAD_CYC + 64U)) {
    start = now + V3_DWELL_LEAD_CYC + 64U;
  }
  if ((int32_t)(next_in_at - start) < (int32_t)(work_cyc + V3_TAIL_IN_RESERVE_CYC) ||
      (USBFS_DIEPINT1 & USBFS_DIEPINT_XFRC) != 0U) {
    irq_restore(mask);
    return 0U;
  }
  uint8_t late = 0U, tmo = 0U;
  const uint16_t v = read_one_custom(&x_mux[x_center - 1U], &y_mux[y_center - 1U],
                                     &start, 0U, period, V3_TAIL_PULSES,
                                     V3_TAIL_ADC1_CYC, &late, &tmo);
  irq_restore(mask);
  return (tmo == 0U) ? v : 0U;
}

uint8_t v3_sensing_search_axis(uint8_t axis, uint8_t band,
                               uint16_t *peak_out, uint16_t *floor_out) {
  if (band >= V3_BAND_COUNT) band = V3_BAND_NORMAL;
  const mux_entry_t *tbl = (axis == AXIS_X) ? x_mux : y_mux;
  const uint8_t count = (axis == AXIS_X) ? COIL_COUNT_X : COIL_COUNT_Y;
  const v3_band_cfg_t *b = &band_table[band];

  uint8_t best_coil = 0U;
  uint16_t best_amp = 0U;
  uint16_t min_amp = 0xFFFFU;

  for (uint8_t i = 0U; i < count; i++) {
    const uint32_t mask = irq_save();
    uint32_t t = DWT_CYCCNT + V3_DWELL_LEAD_CYC + 64U;
    uint8_t late = 0U, tmo = 0U;
    uint16_t v = read_one_custom(&tbl[i], &tbl[i], &t, 0U,
                                 (uint32_t)b->period, b->used_pulses,
                                 V3_ADC1_AFTER_PA2_CYC, &late, &tmo);
    irq_restore(mask);

    if (!tmo) {
      if (v > best_amp) {
        best_amp = v;
        best_coil = (uint8_t)(i + 1U);
      }
      if (v < min_amp) {
        min_amp = v;
      }
    }
    if (service_hook != 0) {
      service_hook();
    }
  }
  if (peak_out != 0) *peak_out = best_amp;
  if (floor_out != 0) *floor_out = (min_amp == 0xFFFFU) ? 0U : min_amp;
  return best_coil;
}

/* Fast 3-read band probe on (x_center, y_center) to detect side-button
 * press/release transitions without dropping lock. */
uint8_t v3_sensing_probe_bands(uint8_t x_center, uint8_t y_center, uint32_t margin) {
  if (x_center < 1U || x_center > COIL_COUNT_X ||
      y_center < 1U || y_center > COIL_COUNT_Y) {
    return 0xFFU;
  }
  uint8_t best_band = 0xFFU;
  uint32_t best_excess = margin;
  for (uint8_t b = 0U; b < V3_BAND_COUNT; b++) {
    const uint32_t mask = irq_save();
    uint32_t t = DWT_CYCCNT + V3_DWELL_LEAD_CYC + 64U;
    uint8_t late = 0U, tmo = 0U;
    const uint16_t v = read_one_custom(&x_mux[x_center - 1U], &y_mux[y_center - 1U],
                                       &t, 0U, (uint32_t)band_table[b].period,
                                       band_table[b].used_pulses,
                                       V3_ADC1_AFTER_PA2_CYC, &late, &tmo);
    irq_restore(mask);
    if (!tmo && v > boot_band_floor[b]) {
      const uint32_t ex = (uint32_t)(v - boot_band_floor[b]);
      if (ex > best_excess) {
        best_excess = ex;
        best_band = b;
      }
    }
    delay_us(30U);
  }
  return best_band;
}

uint16_t v3_sensing_floor_56us(void) { return boot_floor_56us; }
uint16_t v3_sensing_floor_20us(void) { return boot_floor_20us; }
uint16_t v3_sensing_band_floor_56us(uint8_t band) {
  return boot_band_floor[(band < V3_BAND_COUNT) ? band : 0U];
}
uint16_t v3_sensing_prep_floor_56us(uint8_t band) {
  return boot_prep_floor[(band < V3_BAND_COUNT) ? band : 0U];
}
uint16_t v3_sensing_tail_floor_hi(uint8_t band) {
  return boot_tail_floor_hi[(band < V3_BAND_COUNT) ? band : 0U];
}
uint16_t v3_sensing_tail_floor_hi2(uint8_t band) {
  return boot_tail_floor_hi2[(band < V3_BAND_COUNT) ? band : 0U];
}
uint8_t v3_sensing_probe_hi_period(uint8_t band) {
  return band_table[(band < V3_BAND_COUNT) ? band : 0U].probe_hi;
}
uint8_t v3_sensing_probe_hi2_period(uint8_t band) {
  return band_table[(band < V3_BAND_COUNT) ? band : 0U].probe_hi2;
}
uint8_t v3_sensing_last_first_late(void)  { return last_first_late; }
uint8_t v3_sensing_last_any_late(void)    { return last_any_late; }
uint8_t v3_sensing_last_adc_timeout(void) { return last_adc_timeout; }
