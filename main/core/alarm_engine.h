/*
 * Alarm engine: the threshold tiers, the urgent-low guard, snooze and acknowledge, the
 * three-minute tone cap with its two-reading re-arm (High Alarm, High Warning and Low Warning
 * only), the unattended stand-down, the data-gap watchdog and the predictive alerts, ported from
 * the shipped firmware's main.c, plus the test alert.
 *
 * The urgent low never auto-cancels (decisions G1-G3, 2026-11-05): no cap, no unattended
 * stand-down, no stale withdrawal (it continues as "data lost while low"), and a hand pause is
 * always a timer (dismiss 15 min, snooze at most 30 min).
 *
 * Pure logic. Time, the reading age and the user's idle time come in through ae_clock_t; sound
 * and light go out through alarm_output.h. No FreeRTOS, no LVGL, no clock reads. The caller
 * serialises every call (one engine, one lock).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "alarm_types.h"
#include "cygm_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Threshold tiers, numbered as the shipped firmware logged them ("state 0->4"). */
typedef enum {
    AE_TIER_NONE = 0,
    AE_TIER_HIGH_ALARM,
    AE_TIER_HIGH_WARNING,
    AE_TIER_LOW_WARNING,
    AE_TIER_LOW_ALARM,      /* urgent low: the non-disableable tier */
} ae_tier_t;

/* What the takeover is about. Advisories never touch the tier state. */
typedef enum {
    AE_ALERT_GLUCOSE = 0,
    AE_ALERT_DATA_GAP,
    AE_ALERT_PREDICT_LOW,
    AE_ALERT_RATE,
} ae_alert_kind_t;

#define AE_ALARM_AUDIO_MAX_MS          (3 * 60 * 1000)
#define AE_ALARM_AUDIO_REARM_READINGS  2
#define AE_ALARM_UNATTENDED_MS         (30 * 60 * 1000)
#define AE_ALERT_ADVISORY_MS           (60 * 1000)
#define AE_REPEAT_MS                   3000
#define AE_ALARM_MAX_AGE_MIN           10     /* a reading older than this never raises an alarm */
#define AE_STALE_CLEAR_MIN             15     /* a standing non-urgent alarm on data this old is withdrawn */
#define AE_SNOOZE_MAX_S                7200   /* the longest snooze the settings ever allowed */
#define AE_URGENT_PAUSE_MS             (15 * 60 * 1000)   /* dismiss on the urgent tier pauses it this long */
#define AE_URGENT_SNOOZE_MAX_MS        (30 * 60 * 1000)   /* the longest snooze the urgent tier takes */
#define AE_GAP_REPEAT_MS               (10 * 60 * 1000)   /* an unanswered data-gap alert comes back this often */
#define AE_GAP_ACK_MS                  (60 * 60 * 1000)   /* a dismissed data-gap alert stays quiet this long */
#define AE_GAP_NIGHT_DEFAULT_MIN       30     /* gap_night_audible_min when the stored value is out of range */
#define AE_BOOT_GAP_HOLD_MS            60000  /* longest wait for the first fetch before the data-gap alert */
#define AE_PREDICT_DEFAULT_VOLUME      60     /* predict_volume by default and when out of range (Low's default) */
#define AE_TEST_MS                     (30 * 1000)        /* a test alert runs this long */

typedef struct {
    int64_t  mono_ms;     /* monotonic milliseconds */
    int      local_min;   /* minutes since local midnight, -1 while the clock is not synced */
    int      age_min;     /* age of the stored reading (wall age floored by uptime), -1 if none */
    uint32_t idle_ms;     /* time since the user last touched the device */
} ae_clock_t;

typedef struct {
    cgm_alarms_t     alarms;
    cygm_alarm_ext_t ext;

    /* What the core knows about the data. */
    bool data_valid;      /* a usable reading is held (cleared on auth loss and after 30 min) */
    bool data_fresh;      /* the last fetch delivered it */
    int  mgdl;

    /* Threshold alarm. */
    ae_tier_t state;
    bool      acknowledged;
    int64_t   snooze_until_ms;   /* 0 = no snooze */
    ae_tier_t snooze_state;      /* the tier the snooze was taken on */
    bool      data_lost_low;     /* the urgent low stands and its data is over 15 min old */

    /* Tone. */
    bool    audio_on;
    bool    audio_urgent;
    bool    audio_repeat;
    uint8_t audio_tone;
    uint8_t audio_base_volume;
    int64_t audio_start_ms;
    int64_t audio_last_play_ms;
    bool    capped;              /* the tone was stopped by the cap; the takeover stays */
    int     cap_readings;

    /* Takeover. */
    bool            visual_on;
    ae_alert_kind_t kind;
    ae_tier_t       shown_state;
    int64_t         shown_ms;

    /* Advisory suppression windows (monotonic ms, 0 = armed). */
    int64_t gap_suppress_until_ms;
    int64_t gap_boot_hold_until_ms;   /* after a boot, no data-gap alert before the first fetch ends (0 = none) */
    int64_t predict_suppress_until_ms;
    int64_t rate_suppress_until_ms;
    bool    gap_alert_active;

    /* Test alert. Its own fields: a test never touches the tier, snooze, cap or windows above. */
    bool              test_on;
    cygm_alarm_kind_t test_of;
    uint8_t           test_tone;
    uint8_t           test_volume;
    bool              test_repeat;
    int64_t           test_start_ms;
    int64_t           test_last_play_ms;
} alarm_engine_t;

typedef struct {
    cygm_alarm_kind_t kind;   /* tier latched or advisory up, NONE when quiet */
    bool active;              /* takeover up or tone sounding */
    bool sounding;            /* tone sounding (subset of active) */
    bool snoozed;
    int  snooze_left_s;
    ae_tier_t tier;
    cygm_alarm_kind_t test_of;   /* with kind CYGM_ALARM_TEST: the kind the test imitates; else NONE */
} ae_status_t;

void ae_init(alarm_engine_t *e, const cgm_alarms_t *alarms, const cygm_alarm_ext_t *ext);

/* Safe while an alarm stands: thresholds apply from the next reading; tone and volume from the
 * next repeat; switching a standing non-urgent tier off (or its sound off) stops it now. Nothing
 * here weakens the urgent low. Idempotent, so it may be called with unchanged settings. */
void ae_set_settings(alarm_engine_t *e, const cgm_alarms_t *alarms, const cygm_alarm_ext_t *ext);

/* The effective urgent-low threshold: the larger of the Low Alarm threshold and the safety floor
 * while that tier is enabled, the floor alone when it is not. The settings write both to the
 * same value with the tier enabled (decision G4), so it is that one number. */
int ae_urgent_low_threshold(const alarm_engine_t *e);

/* A new reading was stored. recent holds the newest history points, oldest first (the slope for
 * the predictive alerts uses the last four). Alarms are checked only when c->age_min <= 10. */
void ae_on_reading(alarm_engine_t *e, const ae_clock_t *c, int mgdl,
                   const cygm_point_t *recent, int n_recent);

/* The core's view of the data changed without a new reading (stale fetch, auth loss, the
 * thirty-minute invalidation). */
void ae_set_data_state(alarm_engine_t *e, bool data_valid, bool data_fresh);

/* Once at boot, after the settings and the history are loaded and before any fetch, when a source
 * is configured: mgdl is the newest stored reading (0 when the history is empty) and c->age_min
 * its age (-1 when the clock cannot tell it). The data is held as withdrawn (never shown or checked
 * as live). A stored reading 15 min old or younger at or below the urgent-low threshold raises the
 * urgent low at once as data lost while low, which only a checked reading ends; anything else
 * raises nothing here, and the data-gap ladder then runs from the core's age, but holds its alert
 * until the first fetch ends (ae_fetch_done or a reading) or AE_BOOT_GAP_HOLD_MS pass. */
void ae_boot_seed(alarm_engine_t *e, const ae_clock_t *c, int mgdl);

/* A fetch cycle ended, with or without a new reading: the data-gap alert held at boot may now raise. */
void ae_fetch_done(alarm_engine_t *e);

/* The glucose source changed: a deliberate sign-out, or a sign-in to another account. The previous
 * account's standing alarm, data lost while low, pause and advisory windows end; settings and a
 * running test alert are kept. */
void ae_source_changed(alarm_engine_t *e);

/* Once a second: tone repeats and cap, unattended and advisory stand-downs, the stale
 * auto-clear (non-urgent tiers) and the data-lost-while-low latch (urgent low), the end of an
 * urgent-low pause, the data-gap watchdog and the test alert's 30 s. */
void ae_tick(alarm_engine_t *e, const ae_clock_t *c);

/* The user dismissed the alert. The urgent tier (including data lost while low) is paused for
 * AE_URGENT_PAUSE_MS and sounds again if it still stands; another threshold alarm stays latched
 * (acknowledged) until its tier changes or the glucose recovers; a data-gap alert stays quiet for
 * AE_GAP_ACK_MS; a test alert stops. */
void ae_dismiss(alarm_engine_t *e, const ae_clock_t *c);

/* The user snoozed: seconds > 0 silences the current tier and those below it for that long
 * (capped at AE_SNOOZE_MAX_S, at AE_URGENT_SNOOZE_MAX_MS on the urgent tier and at AE_GAP_ACK_MS
 * on the data-gap alert); 0 cancels a snooze and sounds a standing alarm again. A test alert stops
 * instead. */
void ae_snooze(alarm_engine_t *e, const ae_clock_t *c, uint32_t seconds);

/* A test alert that imitates `kind` for AE_TEST_MS through the real outputs (CMD_TEST): the tone
 * and volume that kind would use, and the takeover. false when it is refused: a real alarm stands
 * or shows, or the kind has no sound to imitate. A real alarm that triggers during a test stops
 * the test first. */
bool ae_test_start(alarm_engine_t *e, cygm_alarm_kind_t kind, const ae_clock_t *c);

void ae_status(const alarm_engine_t *e, int64_t mono_ms, ae_status_t *out);

/* Least-squares slope over the newest points in tenths of mg/dL per minute. False when the
 * points cannot support one (fewer than 3, a hole over 12 min, a span under 8 min). */
bool ae_slope_tenths(const cygm_point_t *pts, int n, int *slope_tenths, int *newest_mgdl);

#ifdef __cplusplus
}
#endif
