/*
 * The battery sampler: ADC1 channel 4 (GPIO5) every 5 s from the core tick, 16 samples per reading,
 * through battery_logic.c. No task of its own. The snapshot reads core_battery_view(); the bench
 * console calls core_battery_command(). Compiled in both builds; in the fake build nothing calls
 * core_battery_step(), so the console reports that the sampler is not running.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "battery_logic.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CORE_BATTERY_PERIOD_MS  5000   /* a reading every 5 s (2026-11-06) */
#define CORE_BATTERY_HIST_N     120    /* readings kept for `battery hist` (10 minutes), in RTC slow memory
                                          so they survive a reset (not a power cut, which this board does
                                          each time USB is pulled or plugged back) */
#define CORE_BATTERY_SETTLE_MS  10000  /* readings in the first 10 s after boot are recorded, not used:
                                          the boot and a brownout recovery (2026-11-07) */

/* From core_tick (about once a second), with no lock held: takes a reading, with the USB host flag,
 * when one is due; true when the status row's view (present, percent, charging) changed. Brings the
 * ADC up and opens the history ring on its first call. */
bool core_battery_step(int64_t now_ms);

/* The load changed by a lot (the backlight moved 10 points or more): the cell's voltage steps with
 * it, so the outside-power trend starts again from the next reading. Any task; returns at once. */
void core_battery_load_changed(void);

/* The status row's view; the USB symbol (present false, pct -1) until the sampler has confirmed a
 * cell. Safe from any task, under a spinlock. */
void core_battery_view(bat_view_t *out);

/* For the memory card's rows (core_sd.c): the cell's smoothed voltage in mV (the last reading's while
 * nothing is smoothed yet, 0 before the first reading), the shown percent (-1 unknown) and the bolt. Safe
 * from any task, under the spinlock. */
void core_battery_cell(int *mv, int *pct, bool *charging);

/* "bat=present,85%,chg,usb,4099mV kind=cell" for the console's status line (the percent only with a
 * battery shown); CORE_BATTERY_STATUS_LEN bytes hold the longest. */
#define CORE_BATTERY_STATUS_LEN 64
void core_battery_status(char *out, size_t n);

/* The bench console's `battery` command: no argument prints the latest reading, "hist" the ring,
 * oldest first, with the boot each reading came from and this boot's reset reason, then the
 * battery-only log saved in NVS (battery_log.h), "forget" takes the battery off until three cell
 * readings (battery_logic.h, RAM only; the log stays), "probe" reads GPIO5 five ways back to back and
 * prints one line per way (read only; the sampler waits for it), "clearlog" erases the battery-only
 * log. */
void core_battery_command(const char *args);

#ifdef __cplusplus
}
#endif
