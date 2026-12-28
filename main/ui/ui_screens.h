/*
 * Settings screens, opened by the menu and by the first-run wizard (spec D.3, D.5). Every function
 * runs with the LVGL lock held. flow NULL opens the screen from the menu with Back; a wizard flow
 * shows Next and Skip instead, and the screen calls flow->on_exit once when it is left.
 */
#pragma once

#include <stdbool.h>

/* on_exit results. */
enum {
    UI_FLOW_BACK = 0,   /* Back, or idle return */
    UI_FLOW_NEXT,       /* the step was completed */
    UI_FLOW_SKIP,       /* the step was skipped */
};

typedef struct { bool wizard; void (*on_exit)(int result, void *ctx); void *ctx; } ui_flow_t;

/* NETUI */
void scr_wifi_open(const ui_flow_t *flow);
void scr_source_open(const ui_flow_t *flow);
/* ALMUI */
void scr_alarms_open(const ui_flow_t *flow);
void scr_alarm_review_open(const ui_flow_t *flow);
void scr_alarm_practice_open(const ui_flow_t *flow);
/* SETUP */
void scr_settings_open(const ui_flow_t *flow);
void scr_display_open(const ui_flow_t *flow);
void scr_place_open(const ui_flow_t *flow);
void scr_formats_open(const ui_flow_t *flow);
void scr_system_open(const ui_flow_t *flow);
void scr_setup_open(const ui_flow_t *flow);
/* UPDATE (W8): the firmware update page, opened from System and from the home chip; never a wizard
 * step, so flow is ignored. */
void scr_update_open(const ui_flow_t *flow);
/* MEMORY CARD (W11): the Memory card page, opened from System; never a wizard step, so flow is ignored. */
void scr_sd_open(const ui_flow_t *flow);
/* HISTORY (W12): the full-screen history with statistics, opened by a tap on the home chart at range_h
 * hours (1, 3, 6, 12 or 24; anything else opens at the home chart's range). Never a wizard step. */
void scr_history_open(int range_h);
