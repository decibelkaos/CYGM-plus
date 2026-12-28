/* See ui_orient.h. The panel and the touch start at rotation 270, display.flip's default, so a unit that
 * keeps the default (and a freshly erased one) is the right way up from the first frame. The setting loads
 * after the screen starts and can change at any time, so a timer follows it: a unit that stores flip = 0
 * shows its first screens at 270 for a moment, then turns to 90 (an "ORIENT" line). */
#include <stdio.h>

#include "cygm_settings.h"
#include "esp_err.h"
#include "lvgl.h"
#include "panel.h"
#include "touch.h"
#include "ui_orient.h"

#define ORIENT_POLL_MS 500

static int s_applied = 1;   /* 1: rotation 270 (panel.c and touch.c start there), 0: rotation 90 */

static void orient_cb(lv_timer_t *t)
{
    (void)t;
    int32_t flip;
    if (!cygm_setting_get_i(CYGM_SETTING_DISPLAY_FLIP, &flip)) return;
    const int want = flip != 0;
    if (want == s_applied) return;
    const int degrees = want ? 270 : 90;
    if (panel_set_rotation(degrees) != ESP_OK) return;
    touch_map_for_rotation(degrees);
    lv_obj_invalidate(lv_scr_act());   // a full redraw sends the next frame rotated
    s_applied = want;
    printf("ORIENT flip=%d rotation=%d\n", want, degrees);
}

void ui_orient_start(void) { lv_timer_create(orient_cb, ORIENT_POLL_MS, NULL); }
