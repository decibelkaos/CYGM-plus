/*
 * Display (spec D.3): brightness, then chips for the screen direction (Standard, the factory way up, or
 * Turned over: display.flip 1 / 0), the glucose unit, the home arrangement and the chart range. The first
 * screen shows the unit's chips whole: it is the one setting whose wrong value misleads; the arrangement
 * (also a swipe on home) and the chart range (a tap on the chart) are one drag down. In the first-run
 * wizard this is step 9, brightness, the home arrangement as a row and the screen direction, so a new unit
 * is asked which arrangement it starts in rather than given one.
 *
 * Off the wizard the night rows end the page (W16): Night mode (display.night), Night brightness (a
 * slider previewed as the day one is) and the Night colour chips, then a line saying what night mode
 * does. They come after the chart range, not after Brightness, so the unit's chips stay whole on the
 * first screen; night mode is mostly switched from the bulb on the home screen.
 */
#include "scr_settings.h"

#include <stdio.h>

#include "backlight_policy.h"
#include "ui_theme.h"

static scr_flow_t s_flow;

/* The panel follows the finger while a slider (day or night) is dragged; the kit commits once on release,
 * and the policy holds the level until the setting lands, then shows its own level again. */
static void brightness_preview(int32_t v, bool dragging, void *ctx)
{
    (void)ctx;
    if (dragging) {
        backlight_policy_preview((int)v);
    } else {
        backlight_policy_preview_end();
    }
}

static void on_back(void *c) { (void)c; scr_flow_exit(&s_flow, UI_FLOW_BACK); }
static void on_next(void *c) { (void)c; scr_flow_exit(&s_flow, UI_FLOW_NEXT); }

void scr_display_open(const ui_flow_t *flow)
{
    scr_flow_keep(&s_flow, flow);
    const bool wizard = scr_flow_wizard(&s_flow);
    /* Only the Wi-Fi and place steps of the first run can be skipped. */
    const kit_page_opts_t o = scr_flow_opts(&s_flow, on_back, on_next, NULL);
    lv_obj_t *b = kit_page_open(wizard ? "Your screen" : "Display", &o);
    if (!b) {
        scr_flow_exit(&s_flow, UI_FLOW_BACK);
        return;
    }
    scr_hide_skip(b);
    const kit_row_opts_t bright = {.edit = KIT_EDIT_SLIDER, .unit = "%", .preview = brightness_preview};
    kit_row_setting_ex(b, "Brightness", CYGM_SETTING_DISPLAY_BRIGHTNESS, &bright);
    if (wizard) {
        kit_row_setting(b, "Home arrangement", CYGM_SETTING_DISPLAY_HOME_LAYOUT);
        scr_chips_row_wizard(b, SCR_CHIPS_DIRECTION);
        scr_text(b, "Chart: the reading over a large trend chart. Weather card: the reading beside the weather, "
                    "with a smaller chart. Swipe left or right on the home screen to switch at any time.",
                 COLOR_TEXT_GRAY);
    } else {
        scr_chips_row(b, SCR_CHIPS_DIRECTION);
        scr_chips_row(b, SCR_FMT_UNITS);
        scr_chips_row(b, SCR_CHIPS_LAYOUT);
        scr_chips_row(b, SCR_CHIPS_RANGE);
        kit_row_setting(b, "Night mode", CYGM_SETTING_DISPLAY_NIGHT);
        kit_row_setting_ex(b, "Night brightness", CYGM_SETTING_DISPLAY_NIGHT_BRIGHTNESS, &bright);
        scr_chips_row(b, SCR_CHIPS_NIGHT_COLOR);
        scr_text(b, "At night the home screen shows the reading alone, dimmed, and the screen drops to the night "
                    "brightness. The bulb at the top of the home screen switches it.",
                 COLOR_TEXT_GRAY);
    }
    printf("SETUP display open%s\n", wizard ? " (wizard)" : "");
}
