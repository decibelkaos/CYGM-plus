/*
 * The always-visible trend chart on the home screen: a glass card with a plot that draws the
 * history itself, full height in the chart arrangement and half height under the two cards of the
 * dual-card one. One instance. Lock held for every call.
 */
#pragma once

#include <stdbool.h>
#include "cygm_model.h"
#include "lvgl.h"

/* Builds the card and its labels on `scr` in the rectangle given. Tapping the card opens the history
 * page (scr_history.h) at the chart's range; the range is the setting display.chart_range (3/6/12/24 h),
 * set on that page or in Settings, Formats, so it survives a restart. */
void ui_chart_create(lv_obj_t *scr, int x, int y, int w, int h);
/* The screen holding the chart was deleted. */
void ui_chart_forget(void);
/* Moves and resizes the card, its plot and its labels. A card under 64 px tall drops the row of
 * time labels and puts the range label in its own column, so the plot keeps the height. The next
 * update recomputes. */
void ui_chart_place(int x, int y, int w, int h);
/* Night mode: the card, the plot and the labels hidden, and ui_chart_update() does nothing until shown
 * again (it then recomputes). */
void ui_chart_set_hidden(bool hidden);
/* Copies history and redraws only when the newest reading, the window, the 5-minute clock
 * bucket, the thresholds or the unit changed (or force). Returns true when it redrew. */
bool ui_chart_update(const cygm_snapshot_t *s, bool force);
int ui_chart_hours(void);
/* Shows range `index` (0-3) now and stores it in display.chart_range. */
void ui_chart_set_range(int index);
lv_obj_t *ui_chart_card(void);
/* Points plotted at the last update (non-gap slots) and slots in the window. */
void ui_chart_counts(int *points, int *slots);
