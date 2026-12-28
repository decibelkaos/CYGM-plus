/* Weather condition icon widget. Lock held for every call. */
#pragma once

#include <stdbool.h>
#include "cygm_model.h"
#include "cygm_weather.h"
#include "lvgl.h"
#include "wx_codes.h"

/* `ground` is the colour the icon sits on: the night crescent is cut out with it. */
lv_obj_t *ui_wxicon_create(lv_obj_t *parent, int size, lv_color_t ground);
/* condition is a WX_* value from wx_codes.h; < 0 draws nothing. Invalidates only on change. */
void ui_wxicon_set(lv_obj_t *obj, int condition, bool night);

/* Night icon: the forecast's sunrise and sunset when it has both, otherwise 19:00-06:00 local. */
bool ui_wx_night(const cygm_weather_t *w, const cygm_snapshot_t *s);
