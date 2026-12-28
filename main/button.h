/*
 * The BOOT key (GPIO0) as a user button once booted. Holding it through a reset enters the ROM
 * download mode, so nothing here asks for a hold at power-on.
 *
 * An edge interrupt restarts a 30 ms esp_timer; when it fires the level has been stable for 30 ms
 * and a press or release is taken. No task of its own: the action runs in the esp_timer task.
 * A short press (under 1 s) snoozes an active alarm (alarm_active) for its configured length
 * (ui_alarm_snooze_s()); otherwise it only notes user activity. Hold actions are W2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

void button_start(void);
/* What a press of `ms` milliseconds does; the console's `button press <ms>` runs it without the key. */
void button_press(uint32_t ms, bool simulated);
/* One "BUTTON ..." status line. */
void button_print(void);
