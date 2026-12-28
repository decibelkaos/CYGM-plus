/*
 * The history page (W12, past days W15): the full-screen chart with statistics a tap on the home chart opens.
 * The entry, scr_history_open(), is in ui_screens.h; these are the console's hooks ("ui history ..."). Lock
 * held.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ui_screens.h"

/* Closes the page when it is the screen in front. False when it is not open there. */
bool scr_history_close(void);
/* The page's range in hours, 0 while it is not open. */
int scr_history_hours(void);
/* One "HIST status ..." line: the range, the statistics as drawn, the inspected reading and the day mode. */
void scr_history_print(void);
/* Day mode on the open page at a day (YYYYMMDD; 0 for today). False when the page is not open, or the clock
 * is not set. */
bool scr_history_day(int32_t yyyymmdd);
/* Back to the range the page had before day mode. False when the page is not open or not in day mode. */
bool scr_history_live(void);
/* The day the page shows, YYYYMMDD; 0 in live mode or while it is not open. */
int32_t scr_history_day_shown(void);
