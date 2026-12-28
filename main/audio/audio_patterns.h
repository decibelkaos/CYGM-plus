/*
 * Alarm and cue sound patterns, ported from the 2.8" firmware's defaults (hardware/buzzer.c,
 * nvs_get_default_alarm_settings, the urgent-low guard in main.c), and the runner that steps
 * through them by sample count. Pure C, built on the host by tests/audio.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "audio_gen.h"
#include "cygm_model.h"

#define AUDIO_HOLD_MS 0xFFFF   /* a step of this length lasts until the pattern is replaced */

typedef struct {
    uint16_t hz;   /* 0 = silent gap */
    uint16_t ms;
} audio_step_t;

typedef struct {
    const char         *name;
    const audio_step_t *steps;
    uint8_t             n_steps;
    uint16_t            period_ms;     /* the pattern restarts this long after it started; 0 = play once */
    uint8_t             volume;        /* tier volume 0-100 before the master volume */
    audio_wave_t        wave;
    bool                fixed_volume;  /* ignores the master volume and any escalation (urgent low) */
} audio_pattern_t;

typedef enum {
    AUDIO_CUE_BOOT = 1,
    AUDIO_CUE_SUCCESS,
    AUDIO_CUE_LOW_BATTERY,
    AUDIO_CUE_SHUTDOWN,
    AUDIO_CUE_COUNT,
} audio_cue_t;

/* NULL for CYGM_ALARM_NONE and anything out of range. Used by the fake-model watcher. */
const audio_pattern_t *audio_alarm_pattern(cygm_alarm_kind_t kind);
const audio_pattern_t *audio_cue_pattern(audio_cue_t cue);

#define AUDIO_RANDOM_MAX_STEPS 20
typedef struct {
    audio_step_t    steps[AUDIO_RANDOM_MAX_STEPS];
    audio_pattern_t pat;
} audio_random_t;

/* The alarm engine's tone (alarm_tone_t index, main/core/alarm_types.h) as ONE repetition of the
 * 2.8" play_alarm_tone() sequence: square, play once, volume supplied by the caller. The
 * random tone is drawn from seed into *scratch. An index outside the enum plays BEEP_3. */
const audio_pattern_t *audio_tone_pattern(uint8_t tone, uint32_t seed, audio_random_t *scratch);

/* Total length of the steps in ms, excluding the silent tail up to period_ms. */
uint32_t audio_pattern_sound_ms(const audio_pattern_t *p);

typedef struct {
    const audio_pattern_t *p;
    uint16_t idx;       /* step index; n_steps means the silent tail before the next repeat */
    uint32_t left;      /* frames left in the current step, UINT32_MAX = no further event */
    uint32_t elapsed;   /* frames since the current repeat started */
    bool     done;      /* a play-once pattern has finished */
} audio_runner_t;

void     audio_runner_start(audio_runner_t *r, const audio_pattern_t *p);   /* p NULL = idle */
uint16_t audio_runner_hz(const audio_runner_t *r);                          /* 0 in gaps and when idle */
uint32_t audio_runner_to_event(const audio_runner_t *r);                    /* frames to the next step change */
/* Advance n frames, n <= audio_runner_to_event(). Returns true when the pitch changed or a
 * play-once pattern finished, which is when the generator needs retuning. */
bool     audio_runner_advance(audio_runner_t *r, uint32_t n);
