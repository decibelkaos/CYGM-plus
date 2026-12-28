/*
 * The snapshot watcher's decision, as a pure function so tests/audio can drive it without
 * FreeRTOS. The caller polls cygm_get_snapshot() every AUDIO_POLL_MS and passes NULL when the read
 * failed. Caps, snooze and re-arm belong to the data core; this only obeys alarm_active.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cygm_model.h"

#define AUDIO_POLL_MS            250
/* A failed read keeps the previous decision this long; after it the watcher is "blind". */
#define AUDIO_BLIND_AFTER_MS     2000
/* Old escalation defaults: +15 % every 3 minutes of continuous sounding, up to 100 %. */
#define AUDIO_ESCALATE_STEP_MS   (3 * 60 * 1000)
#define AUDIO_ESCALATE_STEP_PCT  15
#define AUDIO_ESCALATE_MAX_PCT   100

typedef struct {
    cygm_alarm_kind_t kind;     /* pattern to sound, CYGM_ALARM_NONE = quiet */
    uint8_t           volume;   /* effective volume for that pattern, master and escalation applied */
    bool              blind;    /* no readable snapshot for more than AUDIO_BLIND_AFTER_MS */
} audio_decision_t;

typedef struct {
    audio_decision_t out;
    int64_t          last_good_ms;
    int64_t          since_ms;   /* when out.kind started, for escalation */
} audio_decider_t;

/* now_ms counts as the last good read, so a core that never answers is blind after 2 s. */
void audio_decider_init(audio_decider_t *d, int64_t now_ms);

/* Rules, in order:
 *  - a readable snapshot sounds alarm_kind when alarm_active && !alarm_snoozed, else quiet; an
 *    active alarm with no valid kind sounds the urgent-low pattern;
 *  - a failed read holds the previous decision for up to AUDIO_BLIND_AFTER_MS;
 *  - after that (fail loud): a sounding decision keeps sounding until a readable snapshot says
 *    otherwise, and a quiet one turns into the data-gap pattern, played once.
 *  A failed read therefore never turns a sounding decision quiet. */
audio_decision_t audio_decide(audio_decider_t *d, const cygm_snapshot_t *snap, int64_t now_ms,
                              uint8_t master_pct);

/* Tier volume of kind after sounding_ms of continuous sounding, scaled by the master volume.
 * Urgent low is always its fixed 100. */
uint8_t audio_alarm_volume(cygm_alarm_kind_t kind, int64_t sounding_ms, uint8_t master_pct);
