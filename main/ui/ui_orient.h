/*
 * Screen orientation: the Display page's "Screen direction" (display.flip) turns the picture and the
 * touch map half a turn. Standard (1, rotation 270) is the factory way up; Turned over (0, rotation 90) is
 * for a case that holds the unit the other way. ui_start() calls ui_orient_start() once, with the LVGL
 * lock held.
 */
#pragma once

void ui_orient_start(void);
