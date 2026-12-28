/*
 * The alarm takeover on lv_layer_top, driven by the snapshot (ALARMOUT track): a full-screen card
 * above every screen and settings page, created on the first alarm and then shown and hidden.
 * Top half: SNOOZE, one tap. Bottom half: a 1.5 s hold that acknowledges (a 15 min pause on the
 * urgent low). Either returns to the home screen, except for a test alarm, which leaves the page
 * it covered. An 8 px border in the tier colour flashes no faster than every 500 ms.
 * ui_start() calls ui_alarm_start() once, with the LVGL lock held.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cygm_model.h"

/* Lock held. Also arms the BOOT key. */
void ui_alarm_start(void);

/* Snooze seconds for the standing alarm: alarm.snooze_min (30 when the cache has none), the urgent
 * low capped at 30 min. Any task; reads only the settings cache. */
uint32_t ui_alarm_snooze_s(const cygm_snapshot_t *s);

/* Console hooks (console_alarm.c). All but ui_alarm_ready() need the LVGL lock. */
bool ui_alarm_ready(void);
/* Present an alarm the model is not raising, for screenshots of every kind; the snapshot's other
 * fields stay live. A SNOOZE, a completed hold or ui_alarm_force_off() ends it. */
void ui_alarm_force(cygm_alarm_kind_t kind, cygm_alarm_kind_t test_of, int mgdl, cygm_trend_t trend, int age_s,
                    uint32_t faults);
void ui_alarm_force_off(void);
void ui_alarm_print(void);
/* UIHIT lines for SNOOZE and the hold target, probed from lv_layer_top() as a press searches. */
void ui_alarm_print_hits(void);
/* What a finger does: "snooze" sends the tap, "hold" completes the hold. False while hidden. */
bool ui_alarm_tap(const char *what);
