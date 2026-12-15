/*
 * H420X v3 board support: 96 MHz core, 48 MHz APB1/APB2 (in-spec), 48 MHz USB.
 *
 * Clock plan (12 MHz HXTAL):
 *   HXTAL 12 MHz -> PREDV /1 -> PLL x8 -> SYSCLK 96 MHz
 *   AHB /1 = 96 MHz, APB1 /2 = 48 MHz, APB2 /2 = 48 MHz (max 54 MHz)
 *   USBFS = CK_PLL / 2 = 48 MHz
 *   TIMER1 clock = 2 * APB1 = 96 MHz
 *   Flash = 0 wait states (GD32F350 64 KB zero-WS across full speed range)
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "board.h"
#include "gd32f350_regs.h"

#define RCU_CFG0_PLLMF_MUL8    (6UL << 18)   /* multiplier = 6 + 2 = 8 */
#define RCU_CFG0_USBFSPS_DIV2  (3UL << 22)   /* CK_PLL / 2 = 48 MHz */
#define RCU_CFG0_APB1_DIV2     (4UL << 8)
#define RCU_CFG0_APB2_DIV2     (4UL << 11)

uint32_t SystemCoreClock = 12000000UL;

static inline void v3_gpio_speed(uint32_t base, unsigned pin, unsigned speed) {
  unsigned shift = pin * 2U;
  GPIO_OSPD0(base) = (GPIO_OSPD0(base) & ~(3UL << shift)) | ((speed & 3UL) << shift);
  GPIO_OSPD1(base) &= ~(1UL << pin);
}

static void clock_init_96m(void) {
  /* Disable unused internal high-frequency RC oscillators (stock parity). */
  RCU_CTL1 &= ~1UL;             /* IRC28M off */
  RCU_ADDCTL &= ~(1UL << 16);   /* IRC48M off */

  /* Start 12 MHz HXTAL. */
  RCU_CTL0 |= RCU_CTL0_HXTALEN;
  while ((RCU_CTL0 & RCU_CTL0_HXTALSTB) == 0U) {
  }

  /* Switch SYSCLK to IRC8M before modifying PLL. */
  RCU_CTL0 |= RCU_CTL0_IRC8MEN;
  while ((RCU_CTL0 & RCU_CTL0_IRC8MSTB) == 0U) {
  }
  RCU_CFG0 &= ~RCU_CFG0_SCS_MASK;
  while ((RCU_CFG0 & RCU_CFG0_SCSS_MASK) != 0U) {
  }

  /* Disable PLL and wait until stopped. */
  RCU_CTL0 &= ~RCU_CTL0_PLLEN;
  while ((RCU_CTL0 & RCU_CTL0_PLLSTB) != 0U) {
  }

  /* HXTAL / 1, PLL x8 = 96 MHz, USB = PLL / 2 = 48 MHz, APB1/APB2 = /2 = 48 MHz. */
  RCU_CFG1 &= ~(RCU_CFG1_PREDV_MASK | RCU_CFG1_PLLPRESEL | RCU_CFG1_PLLMF5);
  RCU_CFG2 &= ~RCU_CFG2_USBFSPS2;

  uint32_t cfg = RCU_CFG0;
  cfg &= ~(RCU_CFG0_PLLMF_MASK | RCU_CFG0_PLLMF4 | RCU_CFG0_PLLSEL |
           RCU_CFG0_PLLPREDV | RCU_CFG0_USBFSPS_MASK |
           RCU_CFG0_APB1PS_MASK | RCU_CFG0_APB2PS_MASK |
           RCU_CFG0_AHBPS_MASK | (1UL << 31)); /* also clear PLLDV */
  cfg |= RCU_CFG0_PLLMF_MUL8 | RCU_CFG0_PLLSEL | RCU_CFG0_USBFSPS_DIV2 |
         RCU_CFG0_APB1_DIV2 | RCU_CFG0_APB2_DIV2;
  RCU_CFG0 = cfg;

  RCU_CTL0 |= RCU_CTL0_PLLEN;
  while ((RCU_CTL0 & RCU_CTL0_PLLSTB) == 0U) {
  }

  RCU_CFG0 = (RCU_CFG0 & ~RCU_CFG0_SCS_MASK) | RCU_CFG0_SCS_PLL;
  while ((RCU_CFG0 & RCU_CFG0_SCSS_MASK) != RCU_CFG0_SCSS_PLL) {
  }

  /* Turn off IRC8M now that SYSCLK is running on HXTAL/PLL (one less active RC osc). */
  RCU_CTL0 &= ~RCU_CTL0_IRC8MEN;

  SystemCoreClock = CPU_HZ;
}

void uart_init(void) {}
void uart_write(const void *data, size_t len) { (void)data; (void)len; }
void uart_puts(const char *s) { (void)s; }
void uart_u32(uint32_t value) { (void)value; }
void uart_hex32(uint32_t value) { (void)value; }
void uart_poll(void) {}

void board_init(void) {
  clock_init_96m();
}
