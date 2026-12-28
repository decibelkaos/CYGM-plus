/*
 * Track U public API: the glucose home screen and its console hooks. ui_start() (cygm_model.h)
 * builds it at boot. Functions marked "lock held" must run with the LVGL lock; the console entry
 * points take it themselves with ui_lock().
 */
#pragma once

#include <stdbool.h>

/* 1 ms try-lock, retried until budget_ms has passed. Never a longer single wait: finite timeouts
 * above 1 ms trip a FreeRTOS SMP assert on this family, and 0 waits for ever. */
bool ui_lock(int budget_ms);
void ui_unlock(void);

/* Lock held. Builds the home screen if it does not exist (a test card deletes it) and loads it. */
void ui_show_home(void);
/* Lock held. True while the home screen is the active screen. */
bool ui_home_active(void);
/* Lock held. Re-reads the snapshot and the weather on the next tick even if nothing changed. */
void ui_home_refresh(void);

/* Console "ui ..." command. Takes the lock itself. */
void ui_console(const char *args);
