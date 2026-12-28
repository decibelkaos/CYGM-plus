/*
 * The bulb in the home screen's status row (W16 NIGHT): lit by day (a tap opens the brightness card),
 * an outline at night (a tap ends night mode). Draws itself, no canvas. Lock held for every call.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

lv_obj_t *ui_bulb_create(lv_obj_t *parent, int size);
/* Invalidates only when lit or the colour changes. */
void ui_bulb_set(lv_obj_t *obj, bool lit, uint32_t rgb);
/* What was set last, for the console and the simulator. */
bool ui_bulb_lit(lv_obj_t *obj);
uint32_t ui_bulb_rgb(lv_obj_t *obj);
