/*
 * The glucose task's decisions about one fetch result, as pure functions: which readings are
 * stored, the delta, the reading's age, the contract's data state and the poll back-off.
 * Ported from the shipped firmware's glucose_update_task (main.c) and cygm_glucose_age_min.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "cygm_model.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RR_MIN_MGDL          20     /* physiological range; outside it is a service artefact */
#define RR_MAX_MGDL          600
#define RR_FUTURE_SKEW_S     300    /* a reading dated further ahead than this is refused */
#define RR_DELTA_MAX_GAP_S   (15 * 60)
#define RR_STALE_AFTER_S     600    /* the contract's stale limit, and the alarm age gate */
#define RR_INVALIDATE_S      (30 * 60)   /* the number is withdrawn from display after this */
#define RR_POLL_S            90

typedef enum {
    RR_ACCEPT = 0,
    RR_DUPLICATE,       /* same timestamp as the stored reading */
    RR_OUT_OF_ORDER,    /* older than the stored reading */
    RR_IMPLAUSIBLE,     /* outside 20..600 mg/dL */
    RR_FUTURE,          /* dated more than 5 min ahead of a synced clock */
} rr_verdict_t;

/* Whether a valid provider reading should replace the stored one. */
rr_verdict_t rr_check(int mgdl, time_t t, bool clock_synced, time_t now, bool have_last, time_t last_t);

/* Change versus the previous stored reading; INT16_MIN when there is none, or it is more than
 * 15 minutes older. */
int rr_delta(int mgdl, time_t t, bool have_prev, int prev_mgdl, time_t prev_t);

/* Age of a reading when it is stored: the wall-clock age when the clock is synced (never
 * negative), else 0. */
int32_t rr_age_at_receipt(time_t reading_t, bool clock_synced, time_t now);

/* Age now: the age at receipt plus the monotonic time since, so a clock step after the reading
 * arrived cannot make it look fresher or older. */
int32_t rr_age_s(int32_t age_at_receipt_s, int64_t stamp_mono_ms, int64_t now_mono_ms);

typedef struct {
    bool    configured;      /* a provider is chosen and has credentials stored */
    bool    auth_failed;     /* the provider rejected the stored credentials */
    bool    fetch_failed;    /* the last fetch attempt failed */
    bool    ever_received;   /* a reading has been stored since boot */
    int32_t age_s;
} rr_state_in_t;

cygm_data_state_t rr_state(const rr_state_in_t *in);

/* The poll interval after `failures` consecutive failed cycles: 90 s, then 180 s from 3,
 * 300 s from 6, 600 s from 10; at least 300 s while the sensor reports signal loss. */
int rr_backoff_s(int failures, bool signal_loss);

#ifdef __cplusplus
}
#endif
