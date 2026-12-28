/*
 * Boot splash (W7). app_main shows it right after testcard_init(); while it is up, ui_show_home()
 * hands the built home screen to ui_splash_finish() instead of loading it.
 */
#pragma once

#include <stdbool.h>
#include "lvgl.h"

#define UI_SPLASH_MIN_MS 9000   /* minimum time on screen, from ui_splash_show(): the finished frame holds about 2 s longer than the motion needs (the owner, 2026-11-08) */

/* Boot splash. All three are called with the LVGL lock held. */
void ui_splash_show(void);              /* create and load the splash; starts the dwell clock and raises the backlight */
bool ui_splash_active(void);            /* true from show until the hand-off has loaded the home screen */
void ui_splash_finish(lv_obj_t *home);  /* load `home` once the minimum dwell has passed (now, or from an lv_timer), then delete the splash */
