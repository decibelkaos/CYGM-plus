#pragma once

/* The board's part of cygm_power_off() (core/core_ops.c), called on the esp_timer task just before
 * deep sleep: backlight to 0 with the raw write, every sound source stopped, the panel switched off
 * and put to sleep. The backlight policy's timer runs on the same task, so it cannot light the panel
 * again before the sleep. Holds the LVGL lock (waits at most 500 ms for it, and goes on without it,
 * since panel_send_cmd() is serialized with the transport anyway) from the first panel command to
 * the end of the controller's 120 ms sleep-in wait, then returns. No LVGL in this header: the data
 * core includes it. */
void power_off_board_quiet(void);
