#include "battery_log.h"

#include <stdlib.h>
#include <string.h>

bool bat_log_valid(const bat_log_t *log, int size)
{
    return size == (int)sizeof(*log) && log->version == BAT_LOG_VERSION && log->n <= BAT_LOG_N;
}

void bat_log_clear(bat_log_t *log)
{
    memset(log, 0, sizeof(*log));
    log->version = BAT_LOG_VERSION;
}

void bat_log_session_init(bat_log_session_t *s)
{
    memset(s, 0, sizeof(*s));
}

bool bat_log_due(const bat_log_session_t *s, uint32_t t_s, bool usb, bool settling, int vbat_mv)
{
    if (usb || settling || s->saved >= BAT_LOG_PER_BOOT || t_s < BAT_LOG_FIRST_S) return false;
    if (s->saved == 0) return true;
    const bool low = s->low || vbat_mv <= BAT_LOG_LOW_MV;
    const uint32_t every = low ? BAT_LOG_LOW_EVERY_S : BAT_LOG_EVERY_S;
    const int step = low ? BAT_LOG_LOW_STEP_MV : BAT_LOG_STEP_MV;
    return t_s - s->last_t_s >= every || abs(vbat_mv - s->last_vbat_mv) >= step;
}

void bat_log_append(bat_log_t *log, bat_log_session_t *s, bat_log_rec_t rec)
{
    const bool first = s->saved == 0;
    if (first) s->boot = ++log->boot;
    rec.boot = s->boot;
    if (log->n >= BAT_LOG_N) {
        /* Full. Older boots' records go first, oldest first. Once only this boot's are left, keep its
         * first (pinned) and its newest, and drop the one whose neighbours are closest in time, so
         * the rest stay evenly spread over the run; a tie drops the older. */
        int drop = 0;
        if (!first && log->rec[0].boot == s->boot) {
            uint32_t best = UINT32_MAX;
            for (int i = 1; i < BAT_LOG_N - 1; i++) {
                const uint32_t span = log->rec[i + 1].t_s - log->rec[i - 1].t_s;
                if (span < best) {
                    best = span;
                    drop = i;
                }
            }
        }
        memmove(&log->rec[drop], &log->rec[drop + 1], sizeof(rec) * (size_t)(BAT_LOG_N - 1 - drop));
        log->n = BAT_LOG_N - 1;
    }
    log->rec[log->n++] = rec;
    s->saved++;
    s->last_t_s = rec.t_s;
    s->last_vbat_mv = rec.vbat_mv;
    if (rec.vbat_mv <= BAT_LOG_LOW_MV) s->low = true;
}

int bat_log_size(const bat_log_t *log)
{
    return log->n < BAT_LOG_N ? (int)log->n : BAT_LOG_N;
}

bat_log_rec_t bat_log_get(const bat_log_t *log, int i)
{
    return log->rec[i];
}

int bat_log_run(const bat_log_t *log, int i, bat_log_run_t *run)
{
    const int n = bat_log_size(log);
    const bat_log_rec_t first = bat_log_get(log, i);
    bat_log_rec_t last = first;
    int j = i + 1;
    while (j < n) {
        const bat_log_rec_t r = bat_log_get(log, j);
        if (r.boot != first.boot) break;
        last = r;
        j++;
    }
    run->boot = first.boot;
    run->points = j - i;
    run->first_t_s = first.t_s;
    run->last_t_s = last.t_s;
    run->first_vbat_mv = first.vbat_mv;
    run->last_vbat_mv = last.vbat_mv;
    run->first_pct = first.pct;
    run->last_pct = last.pct;
    return j;
}
