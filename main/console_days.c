/*
 * Bench console for past days (cygm_days.h), both builds:
 *
 *   days list              the list the history page steps through: the count, the newest and the oldest date
 *   days load <YYYYMMDD>   ask for that day, wait for it to settle (at most 20 s), then print its status: the
 *                          state, the source, the count, the first and the last reading (UTC epoch and mg/dL)
 *                          and how long it took from the request; the real build adds the core's figures for its
 *                          last card read (bytes, pieces, steps, rows refused, the time inside the card reads)
 *   days status            the status as the page reads it
 *   daysfake fail          (fake build) the next load of a day more than 14 days back ends FAILED
 *
 * Bench builds only: the product console's gate (console.c) answers help, info, status and W13's three alone.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cygm_days.h"
#include "days_rules.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_CYGM_MODEL_FAKE
void days_fake_fail_next(void);   /* model/days_fake.c */
#else
#include "core_days.h"
#endif

#define LOAD_WAIT_MS 20000
#define POLL_MS      20

static const char *state_name(uint8_t s)
{
    static const char *const k[] = {"idle", "loading", "ready", "empty", "failed"};
    return s <= CYGM_DAY_FAILED ? k[s] : "?";
}

static const char *source_name(uint8_t s)
{
    static const char *const k[] = {"none", "memory", "card"};
    return s <= CYGM_DAY_SRC_CARD ? k[s] : "?";
}

static void print_status(int64_t took_ms)
{
    cygm_day_status_t s;
    if (!cygm_day_status(&s)) {
        printf("DAYS status unavailable\n");
        return;
    }
    cygm_point_t first = {0}, last = {0};
    size_t n = 0;
    if (s.state == CYGM_DAY_READY) {
        cygm_point_t *pts = heap_caps_malloc(DAYS_MAX_POINTS * sizeof(*pts), MALLOC_CAP_SPIRAM);
        if (pts) {
            n = cygm_day_copy(pts, DAYS_MAX_POINTS);
            if (n) {
                first = pts[0];
                last = pts[n - 1];
            }
            heap_caps_free(pts);
        }
    }
    printf("DAYS seq=%lu day=%ld state=%s source=%s count=%u copied=%u start=%lld end=%lld hours=%lld first=%lld,%d "
           "last=%lld,%d took_ms=%lld\n",
           (unsigned long)s.seq, (long)s.day, state_name(s.state), source_name(s.source), (unsigned)s.count,
           (unsigned)n, (long long)s.start, (long long)s.end, (long long)((s.end - s.start) / 3600),
           (long long)first.t, first.mgdl, (long long)last.t, last.mgdl, (long long)took_ms);
#if !CONFIG_CYGM_MODEL_FAKE
    char line[256];
    core_days_describe(line, sizeof(line));
    printf("DAYS %s\n", line);
#endif
}

static void cmd_list(void)
{
    int32_t *list = heap_caps_malloc(DAYS_LIST_MAX * sizeof(*list), MALLOC_CAP_SPIRAM);
    if (!list) {
        printf("DAYS list: no memory\n");
        return;
    }
    const size_t n = cygm_day_list(list, DAYS_LIST_MAX);
    printf("DAYS list count=%u newest=%ld oldest=%ld\n", (unsigned)n, n ? (long)list[0] : 0L,
           n ? (long)list[n - 1] : 0L);
    heap_caps_free(list);
}

static void cmd_load(const char *arg)
{
    char *end = NULL;
    const long day = strtol(arg, &end, 10);
    if (end == arg || *end || !days_valid((int32_t)day)) {
        printf("usage: days load <YYYYMMDD>\n");
        return;
    }
    const int64_t t0 = esp_timer_get_time();
    if (!cygm_day_request((int32_t)day)) {
        printf("DAYS load %ld refused: not a date before tomorrow, or the clock is not set\n", day);
        return;
    }
    cygm_day_status_t s = {0};
    for (int waited = 0; waited < LOAD_WAIT_MS; waited += POLL_MS) {
        if (cygm_day_status(&s) && s.state != CYGM_DAY_LOADING) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
    printf("DAYS load %ld accepted\n", day);
    print_status((esp_timer_get_time() - t0) / 1000);
}

bool console_days_cmd(char *line)
{
    if (!strcmp(line, "help")) {
        printf("days: days list | days load <YYYYMMDD> | days status | daysfake fail (fake build)\n");
        return false;
    }
    if (!strcmp(line, "daysfake fail")) {
#if CONFIG_CYGM_MODEL_FAKE
        days_fake_fail_next();
        printf("DAYSFAKE the next load from the card ends FAILED\n");
#else
        printf("DAYSFAKE not built: CONFIG_CYGM_MODEL_FAKE is off\n");
#endif
        return true;
    }
    if (strcmp(line, "days") && strncmp(line, "days ", 5)) {
        return false;
    }
    const char *a = line[4] ? line + 5 : line + 4;
    if (!strcmp(a, "list")) {
        cmd_list();
    } else if (!strncmp(a, "load ", 5)) {
        cmd_load(a + 5);
    } else if (!strcmp(a, "status")) {
        print_status(0);
    } else {
        printf("usage: days list | days load <YYYYMMDD> | days status | daysfake fail (fake build)\n");
    }
    return true;
}
