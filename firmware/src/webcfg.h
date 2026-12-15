/*
 * Web-configurable settings (build.ps1 -WebConfig).
 *
 * A browser page talks to the tablet over WebHID through one feature report
 * (ID 9) in the existing vendor collection, so the vendor input report, the
 * interface layout and OpenTabletDriver's matching are unchanged. Settings
 * apply live; "save" writes them to one flash page that the application
 * flasher never erases, so they survive reflashing.
 *
 * Nothing here changes how the position is measured. Pressure output, the
 * tip thresholds, pressure smoothing and an opt-in output filter (off by
 * default) are applied after the frame's own fit.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef H420X_WEBCFG_H
#define H420X_WEBCFG_H

#include <stdint.h>

#ifndef WEBCFG
#define WEBCFG 0
#endif

#define WEBCFG_REPORT_ID   9U
#define WEBCFG_REPORT_LEN  48U   /* payload bytes after the report ID */

/* Setting indices: name, default, min, max. Append only; never reorder
 * (saved records and the web page use the index). */
#define WEBCFG_LIST(X)                                                         \
  X(PRESSURE_ON,   1,    0,    1)   /* 0 = tip and pressure never reported */ \
  X(TIP_ON,      586,  560,  680)   /* touch scalar to assert the tip      */ \
  X(TIP_OFF,     580,  550,  680)   /* touch scalar to release the tip     */ \
  X(PRESS_SHIFT,   3,    0,    6)   /* pressure moves 1/2^n per frame      */ \
  X(PRESS_DEAD,   24,    0,  400)   /* pressure deadband (counts)          */ \
  X(CURVE1,     1024,    0, 8191)   /* pressure curve: output at 1/8 .. 7/8 */ \
  X(CURVE2,     2048,    0, 8191)                                            \
  X(CURVE3,     3072,    0, 8191)                                            \
  X(CURVE4,     4096,    0, 8191)                                            \
  X(CURVE5,     5120,    0, 8191)                                            \
  X(CURVE6,     6144,    0, 8191)                                            \
  X(CURVE7,     7168,    0, 8191)                                            \
  X(FILTER,        0,    0,    3)   /* 0 off, 1 radial follow, 2 one-euro, 3 smoothing */ \
  X(RF_OUTER10,  100,    1, 1000)   /* radial follow outer radius, 0.1 units */ \
  X(EURO_MIN,     40,    1, 2000)   /* one-euro min cutoff, Hz             */ \
  X(EURO_BETA,   100,    0, 5000)   /* one-euro: +Hz per 1 mm/s, x100      */ \
  X(EURO_DCUT,    20,    1,  500)   /* one-euro speed cutoff, Hz           */ \
  X(RF_INNER10,    0,    0, 1000)   /* radial follow inner radius, 0.1 units */ \
  X(RF_COEF,     950,    1,  999)   /* radial follow smoothing coefficient, x1000 */ \
  X(EMA_TAU10,    20,    1,  500)   /* smoothing time constant, 0.1 ms */

enum {
#define WEBCFG_ENUM(n, d, lo, hi) WCFG_##n,
  WEBCFG_LIST(WEBCFG_ENUM)
#undef WEBCFG_ENUM
  WCFG_COUNT
};

#if WEBCFG
extern uint16_t webcfg[WCFG_COUNT];

void webcfg_init(void);
/* Main loop, outside the timed read schedule: performs a queued flash save. */
void webcfg_service(void);
/* USB control requests (EP0). */
uint16_t webcfg_get_report(uint8_t *buf, uint16_t len);
void webcfg_set_report(const uint8_t *buf, uint16_t len);
/* Start of a new lock: forget the output filter state. */
void webcfg_filter_reset(void);
/* Applied to each published report: filter (opt-in), pressure curve, pressure off. */
void webcfg_output(int32_t *x, int32_t *y, uint16_t *pressure, uint8_t *status);
#endif

#endif /* H420X_WEBCFG_H */
