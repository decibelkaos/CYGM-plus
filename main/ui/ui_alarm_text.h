/*
 * What the alarm takeover says, as pure functions of the snapshot fields (no LVGL, no clock), so
 * the host suite checks every sentence. Reporting only: values and conditions, never what to do
 * about them. The caller formats values in the user's unit with ui_fmt_glucose() and passes them
 * with the unit, e.g. "52 mg/dL".
 *
 * Words: "Snooze" is only ever the tap in the top half; "Pause" is only ever the urgent-low hold.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_model.h"

#define UI_ALARM_SNOOZE_DEFAULT_MIN 30   /* alarm.snooze_min when the settings cache has none */
#define UI_ALARM_URGENT_SNOOZE_MAX  30   /* the engine caps an urgent-low snooze here (G2) */
#define UI_ALARM_PAUSE_MIN          15   /* the urgent-low hold is a pause this long (G2) */
#define UI_ALARM_GAP_QUIET_H        1    /* the no-data hold quiets it this long (G5) */
#define UI_ALARM_PREDICT_DEFAULT_MIN 20  /* alarm.predict.horizon when the cache has none */

typedef enum { UI_ALARM_TIER_URGENT, UI_ALARM_TIER_LOW, UI_ALARM_TIER_HIGH, UI_ALARM_TIER_INFO } ui_alarm_tier_t;
typedef enum { UI_ALARM_SHAPE_NONE, UI_ALARM_SHAPE_DOWN, UI_ALARM_SHAPE_UP, UI_ALARM_SHAPE_SQUARE } ui_alarm_shape_t;

typedef struct {
    cygm_alarm_kind_t kind;
    cygm_alarm_kind_t test_of;
    const char       *value;         /* "52 mg/dL" */
    const char       *urgent_low;    /* the urgent-low threshold, "55 mg/dL"; NULL if unknown */
    bool              have_reading;
    bool              ever_reading;  /* a reading exists, live or withdrawn (stale, or stored before a boot) */
    cygm_trend_t      trend;
    int               age_s;
    uint32_t          faults;
    cygm_data_state_t state;
    bool              wifi_connected;
    int               predict_min;
} ui_alarm_text_in_t;

/* The kind the screen presents: a test shows the kind it imitates, as that kind's real screen
 * with a TEST marker. */
cygm_alarm_kind_t ui_alarm_presented(cygm_alarm_kind_t kind, cygm_alarm_kind_t test_of);
/* The urgent-low tier: urgent low and data lost while low. */
bool ui_alarm_is_urgent_low(cygm_alarm_kind_t kind);
/* Snooze minutes for this (presented) kind from the configured length (5..120), capped for the
 * urgent low. */
int ui_alarm_snooze_min(cygm_alarm_kind_t kind, int configured_min);
/* The hold's label for this (presented) kind: "Hold to pause 15 min", "Hold to quiet 1 h" or
 * "Hold to dismiss". */
const char *ui_alarm_hold_label(cygm_alarm_kind_t kind);
/* After SNOOZE or the hold: a real alarm returns to the home screen; a test leaves the page it
 * covered (the Test alarm page keeps its result line). Takes the raw kind. */
bool ui_alarm_returns_home(cygm_alarm_kind_t kind);
ui_alarm_tier_t ui_alarm_tier(cygm_alarm_kind_t kind, cygm_alarm_kind_t test_of, int mgdl, const cygm_thresholds_t *t);
ui_alarm_shape_t ui_alarm_shape(cygm_alarm_kind_t kind, cygm_alarm_kind_t test_of, int mgdl, const cygm_thresholds_t *t);
/* The word beside the number: URGENT LOW, LOW, HIGH, URGENT HIGH, LOW SOON, NO DATA, RISING,
 * FALLING or ALARM; a test shows the imitated kind's word. */
const char *ui_alarm_state_word(cygm_alarm_kind_t kind, cygm_alarm_kind_t test_of);
/* "urgent low", for logs and the test sentence. */
const char *ui_alarm_kind_name(cygm_alarm_kind_t kind);
/* Why no data arrives, from the fault bits in spec D.13 order (local causes first), else from the
 * data state; "" when nothing is known. */
const char *ui_alarm_cause(uint32_t faults, cygm_data_state_t state, bool wifi_connected);
/* The one plain sentence. Returns its length. */
size_t ui_alarm_sentence(const ui_alarm_text_in_t *in, char *out, size_t n);
