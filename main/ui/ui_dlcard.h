/*
 * The update card of the home screen: while a firmware update downloads, writes the voice bank or
 * restarts, it takes the trend chart's place (ui_home.c hides the chart). It names the version, the
 * step and its percent over a bar, and at the chart arrangement's full height a line asking to keep
 * the unit plugged in. A tap opens the Update page. One instance. Lock held for every call.
 */
#pragma once

#include <stdbool.h>
#include "cygm_update.h"
#include "lvgl.h"

/* Builds the card on `scr` in the rectangle given, hidden. */
void ui_dlcard_create(lv_obj_t *scr, int x, int y, int w, int h);
/* The screen holding the card was deleted. */
void ui_dlcard_forget(void);
/* Moves the card to the chart's rectangle; under 60 px tall it drops the plugged-in line. */
void ui_dlcard_place(int x, int y, int w, int h);
/* True for the states the card shows: downloading, writing the voice bank, restarting. */
bool ui_dlcard_wanted(const cygm_update_status_t *s);
void ui_dlcard_set_hidden(bool hidden);
/* Sets only what changed. */
void ui_dlcard_update(const cygm_update_status_t *s);
/* One "UI-DLCARD ..." line describing what the card shows. */
void ui_dlcard_print(void);
