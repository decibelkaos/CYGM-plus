/*
 * Trend arrow widget: a square object that draws the arrow itself (no canvas buffer), so the
 * pixels are only rendered when its area is redrawn. Lock held for every call.
 */
#pragma once

#include <stdint.h>
#include "cygm_model.h"
#include "lvgl.h"

lv_obj_t *ui_trend_create(lv_obj_t *parent, int size);
/* Invalidates only when the trend actually changes. */
void ui_trend_set(lv_obj_t *obj, cygm_trend_t trend);
cygm_trend_t ui_trend_get(lv_obj_t *obj);
/* Night mode: draw in one flat colour (no glow, no light outline) instead of the trend's own colours;
 * 0 restores the day drawing. Invalidates only on a change. */
void ui_trend_set_ink(lv_obj_t *obj, uint32_t rgb);
uint32_t ui_trend_ink(lv_obj_t *obj);
const char *ui_trend_name(cygm_trend_t trend);
/* Height in px of what draw_arrow() paints for a single up or down arrow in a widget of this size
 * (glow and faintest tail dot included), and the smallest widget size whose arrow is that tall. */
int ui_trend_ink_height(int size);
int ui_trend_size_for_height(int ink_h);
