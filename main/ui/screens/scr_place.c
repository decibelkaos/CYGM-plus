/*
 * Time and place (spec D.3): the place and the time zone first, then chips for the clock, date and
 * temperature formats, the weather interval and the spoken weather's volume, and last whether the clock
 * has been set. The glucose unit is on Display. In the first-run wizard, step 4 is the place search itself
 * (scr_place_search.c).
 */
#include "scr_settings.h"

#include <stdio.h>

#include "cygm_model.h"
#include "ui_theme.h"

static scr_flow_t s_flow;

static void v_time(char *buf, size_t n, void *ctx)
{
    (void)ctx;
    cygm_snapshot_t s;
    if (cygm_get_snapshot(&s)) {
        snprintf(buf, n, "%s", s.time_valid ? "Set from the internet" : "Not set yet: it needs Wi-Fi");
    }
}

static void v_location(char *buf, size_t n, void *ctx)
{
    (void)ctx;
    char name[64] = "";
    cygm_setting_get_s(CYGM_SETTING_PLACE_NAME, name, sizeof(name));
    snprintf(buf, n, "%s", name[0] ? name : "Not set");
}

static void v_zone(char *buf, size_t n, void *ctx)
{
    (void)ctx;
    scr_fmt_zone(buf, n);
}

static void o_location(void *ctx) { (void)ctx; scr_location_open(NULL); }
static void o_zone(void *ctx) { (void)ctx; scr_zone_open(NULL); }
static void on_back(void *ctx) { (void)ctx; scr_flow_exit(&s_flow, UI_FLOW_BACK); }

void scr_place_open(const ui_flow_t *flow)
{
    if (flow && flow->wizard) {
        scr_location_open(flow);
        return;
    }
    scr_flow_keep(&s_flow, flow);
    const kit_page_opts_t o = scr_flow_opts(&s_flow, on_back, NULL, NULL);
    lv_obj_t *b = kit_page_open("Time and place", &o);
    if (!b) {
        scr_flow_exit(&s_flow, UI_FLOW_BACK);
        return;
    }
    kit_row_nav(b, "Place", v_location, o_location, NULL);
    kit_row_nav(b, "Time zone", v_zone, o_zone, NULL);
    scr_chips_row(b, SCR_FMT_CLOCK);
    scr_chips_row(b, SCR_FMT_DATE);
    scr_chips_row(b, SCR_FMT_TEMP);
    scr_chips_row(b, SCR_CHIPS_WEATHER);
    /* The level only: nothing plays from here (the weather icon on home speaks the weather). */
    scr_chips_row(b, SCR_CHIPS_VOICE);
    scr_text(b, "Tap the weather icon on the home screen to hear it.", COLOR_TEXT_GRAY);
    kit_row_info(b, "Time", v_time);
    printf("SETUP time and place open\n");
}
