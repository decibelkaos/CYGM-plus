/*
 * Simulated past days (cygm_days.h) for the synthetic model, so the history page's day mode can be built and
 * photographed on CONFIG_CYGM_MODEL_FAKE=y. Built only in that configuration; the real service is
 * main/core/core_days.c.
 *
 * Every date of the last 40 days (today and 39 before it) has a plausible day of 5-minute readings worked out
 * from the date alone, so a day always looks the same: a resting level, three meals, a night dip on some days
 * and a small wobble. Today's stop at the clock when it was asked for. Six days back has no readings at all and
 * is left out of the list; three days back has a hole from 02:00 to 05:00. A day more than 14 days back is
 * LOADING for 600 ms, as if read from the card, then READY "from the card". The console (console_days.c) makes
 * the next of those loads FAILED with `daysfake fail`. The local day follows the snapshot's clock and offset,
 * as the page's own "today" does. Like update_fake.c it settles lazily, whenever the seq or the status is read,
 * so it needs no task, and it keeps no readings: cygm_day_copy() works them out again into the caller's buffer.
 */
#include "sdkconfig.h"

#if CONFIG_CYGM_MODEL_FAKE

#include <stdio.h>
#include <string.h>

#include "cygm_days.h"
#include "cygm_model.h"
#include "days_rules.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#define FAKE_DAYS   40      /* today and 39 days before it */
#define CARD_AFTER  14      /* a day further back than this comes "from the card" */
#define LOAD_MS     600
#define EMPTY_BACK  6       /* no readings */
#define GAP_BACK    3       /* no readings from 02:00 to 05:00 */
#define STEP_S      300

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
/* Under s_mux. */
static cygm_day_status_t s_st = {.seq = 1};
static int64_t s_t0;        /* when the LOADING began, esp_timer microseconds */
static bool s_fail_next, s_failing;
static time_t s_until;      /* today's readings stop here: the clock when it was asked for */
static int32_t s_today;
static int s_off;           /* the snapshot's offset when the day was asked for */

static int fixed_off(time_t t)
{
    (void)t;
    return s_off;
}

/* The clock as the snapshot has it; false without one. */
static bool clock_now(time_t *now, int32_t *today)
{
    cygm_snapshot_t s;
    if (!cygm_get_snapshot(&s) || !s.time_valid) {
        return false;
    }
    s_off = s.utc_offset_s;
    *now = s.now;
    *today = days_of(s.now, fixed_off);
    return true;
}

static int back_of(int32_t day, int32_t today) { return (int)(days_number(today) - days_number(day)); }

/* The value in 5-minute slot k of the day, from the date alone. */
static int value_at(int32_t day, int k)
{
    uint32_t s = (uint32_t)day * 2654435761u;
    s ^= s >> 15;
    const int meal[3] = {96 + (int)(s >> 5) % 12, 150 + (int)(s >> 9) % 12, 222 + (int)(s >> 13) % 18};
    const int amp[3] = {50 + (int)(s >> 3) % 60, 40 + (int)(s >> 7) % 50, 60 + (int)(s >> 11) % 70};
    int v = 105 + (int)(s % 31);
    for (int i = 0; i < 3; i++) {
        const int d = k - meal[i];
        if (d >= 0 && d < 9) {
            v += amp[i] * d / 9;              /* 45 minutes up */
        } else if (d >= 9 && d < 45) {
            v += amp[i] * (45 - d) / 36;      /* three hours down */
        }
    }
    if (s & 1) {   /* a night dip */
        const int d = k - (30 + (int)(s >> 17) % 24);
        if (d >= 0 && d < 24) {
            v -= (d < 12 ? d : 24 - d) * 5;
        }
    }
    v += (int)((uint32_t)(k * 7) + (s >> 20)) % 11 - 5;
    return v < 40 ? 40 : v > 400 ? 400 : v;
}

/* The day's readings into out (or only counted when out is NULL), oldest first. */
static size_t synth(int32_t day, time_t start, time_t end, time_t until, cygm_point_t *out, size_t max)
{
    const int back = back_of(day, s_today);
    if (back < 0 || back >= FAKE_DAYS || back == EMPTY_BACK) {
        return 0;
    }
    size_t n = 0;
    for (int k = 0; start + (time_t)k * STEP_S < end && n < max; k++) {
        const time_t t = start + (time_t)k * STEP_S;
        if (back == 0 && t > until) {
            break;
        }
        if (back == GAP_BACK && k >= 24 && k < 60) {
            continue;
        }
        if (out) {
            out[n].t = t;
            out[n].mgdl = (int16_t)value_at(day, k);
        }
        n++;
    }
    return n;
}

/* Caller holds s_mux: a card load ends once its 600 ms are up. */
static void settle(void)
{
    if (s_st.state != CYGM_DAY_LOADING || (esp_timer_get_time() - s_t0) / 1000 < LOAD_MS) {
        return;
    }
    const size_t n = s_failing ? 0 : synth(s_st.day, s_st.start, s_st.end, s_until, NULL, (size_t)-1);
    s_st.state = s_failing ? CYGM_DAY_FAILED : n ? CYGM_DAY_READY : CYGM_DAY_EMPTY;
    s_st.source = n ? CYGM_DAY_SRC_CARD : CYGM_DAY_SRC_NONE;
    s_st.count = (uint16_t)n;
    s_st.seq++;
}

bool cygm_day_request(int32_t yyyymmdd)
{
    time_t now;
    int32_t today;
    if (!clock_now(&now, &today) || !days_valid(yyyymmdd) || yyyymmdd > today) {
        return false;
    }
    time_t start, end;
    days_bounds(yyyymmdd, fixed_off, &start, &end);
    taskENTER_CRITICAL(&s_mux);
    s_today = today;
    s_until = now;
    s_st.day = yyyymmdd;
    s_st.start = start;
    s_st.end = end;
    s_st.count = 0;
    s_st.source = CYGM_DAY_SRC_NONE;
    if (back_of(yyyymmdd, today) > CARD_AFTER) {
        s_st.state = CYGM_DAY_LOADING;
        s_t0 = esp_timer_get_time();
        s_failing = s_fail_next;
        s_fail_next = false;
    } else {
        const size_t n = synth(yyyymmdd, start, end, now, NULL, (size_t)-1);
        s_st.state = n ? CYGM_DAY_READY : CYGM_DAY_EMPTY;
        s_st.source = n ? CYGM_DAY_SRC_MEMORY : CYGM_DAY_SRC_NONE;
        s_st.count = (uint16_t)n;
    }
    s_st.seq++;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

bool cygm_day_status(cygm_day_status_t *out)
{
    if (out == NULL) {
        return false;
    }
    taskENTER_CRITICAL(&s_mux);
    settle();
    *out = s_st;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

uint32_t cygm_day_seq(void)
{
    taskENTER_CRITICAL(&s_mux);
    settle();
    const uint32_t seq = s_st.seq;
    taskEXIT_CRITICAL(&s_mux);
    return seq;
}

size_t cygm_day_copy(cygm_point_t *out, size_t max)
{
    if (out == NULL || max == 0) {
        return 0;
    }
    taskENTER_CRITICAL(&s_mux);
    settle();
    const cygm_day_status_t st = s_st;
    const time_t until = s_until;
    taskEXIT_CRITICAL(&s_mux);
    return st.state == CYGM_DAY_READY ? synth(st.day, st.start, st.end, until, out, max) : 0;
}

size_t cygm_day_list(int32_t *out, size_t max)
{
    time_t now;
    int32_t today;
    if (out == NULL || !clock_now(&now, &today)) {
        return 0;
    }
    s_today = today;
    size_t n = 0;
    for (int back = 0; back < FAKE_DAYS && n < max; back++) {
        const int32_t d = days_add(today, -back);
        time_t start, end;
        days_bounds(d, fixed_off, &start, &end);
        if (d && synth(d, start, end, now, NULL, 1) > 0) {
            out[n++] = d;
        }
    }
    return n;
}

/* Not part of the contract: console_days.c's `daysfake fail`. */
void days_fake_fail_next(void)
{
    taskENTER_CRITICAL(&s_mux);
    s_fail_next = true;
    taskEXIT_CRITICAL(&s_mux);
}

#endif /* CONFIG_CYGM_MODEL_FAKE */
