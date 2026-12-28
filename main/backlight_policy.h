/*
 * Who sets the backlight (ALARMOUT track, the night level W16): alarm boost over a slider's preview over
 * the night level over the day level. Every call returns at once.
 *
 * A 100 ms esp_timer, independent of the LVGL task, evaluates the inputs and writes the PWM only
 * when the result changes. The choice itself is bl_target() (bl_rules.h, host-tested):
 *   1. alarm boost, 100 %: the engine's alarm_output_visual(true) or the takeover on screen;
 *   2. a brightness slider's preview while it is dragged (the Display page's day and night sliders,
 *      the brightness card), held after the release until the setting lands (any settings change,
 *      or 1.5 s), so the panel never flicks back to the old level;
 *   3. nothing before the first explicit level: the panel stays dark, as main.c's boot order wants;
 *   4. the night level: display.night_brightness (5..100) while display.night is on and the home screen
 *      is shown (backlight_policy_home_shown(true) was the last call, or no call yet);
 *   5. the day level: display.brightness from the settings cache; an explicit backlight_set() (main's
 *      boot level, the `bl` command) sets it too. At night a page over home gets it ("day level (page
 *      open at night)"), so the settings stay readable.
 * The three display rows are re-read when the settings change. There is no idle dim.
 */
#pragma once

#include <stdbool.h>

/* A brightness slider (day or night): show pct (5..100) while the finger drags it. */
void backlight_policy_preview(int pct);
/* The drag ended: back to the policy's level. */
void backlight_policy_preview_end(void);

/* Called by backlight_init(). */
void backlight_policy_start(void);
/* W16 NIGHT: the home screen is the active screen (true) or a page covers it (false). The night level
 * (display.night, display.night_brightness) applies only while home is shown; a settings page at night
 * gets the day level. ui_home.c calls this from its poll. */
void backlight_policy_home_shown(bool shown);
/* The takeover (ui_alarm.c) is on screen or gone. */
void backlight_policy_takeover(bool shown);
/* backlight_set(): an explicit day level, evaluated now. Returns the percent on the panel. */
int backlight_policy_explicit(int pct);
/* Why the panel is at its level: "alarm boost", "preview", "preview released, waiting for the setting",
 * "night level", "day level (page open at night)" or "day level". */
const char *backlight_policy_reason(void);
/* One "BL policy ..." line for the console. */
void backlight_policy_print(void);
