/*
 * The weather card of the dual-card home arrangement (CYGM_HOME_WEATHER). It follows the 240x320
 * firmware's left card without that card's clock, which the status row carries here: a large
 * condition icon, the temperature in the user's unit, the condition, today's high and low, and
 * the place name. Tapping the icon asks for the weather to be spoken. One instance. Lock held for
 * every call.
 */
#pragma once

#include <stdbool.h>
#include "cygm_model.h"
#include "cygm_weather.h"
#include "lvgl.h"

/* Builds the card on `scr` in the rectangle given, hidden. */
void ui_wxcard_create(lv_obj_t *scr, int x, int y, int w, int h);
/* The screen holding the card was deleted. */
void ui_wxcard_forget(void);
void ui_wxcard_set_hidden(bool hidden);
/* Sets only what changed; does nothing while hidden. `s` supplies the clock for the night icon,
 * `speaker` shows the speaker glyph. */
void ui_wxcard_update(const cygm_weather_t *w, const cygm_snapshot_t *s, bool speaker);
/* Called on every poll tick: the tap feedback ends on the second tick after the tap. */
void ui_wxcard_tick(void);
/* Starts the tap feedback without asking for speech (render bench). */
void ui_wxcard_flash(void);
/* The speak target, for the console and the touch check. */
lv_obj_t *ui_wxcard_hit(void);
/* One "UI-WXCARD ..." line describing what the card shows. The place name is printed as lengths only. */
void ui_wxcard_print(void);
/* The place label as drawn (fitted to the card), "" when there is none. For the host simulator: the console
 * must not print it. */
const char *ui_wxcard_location_text(void);
