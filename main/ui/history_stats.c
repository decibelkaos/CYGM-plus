/* The history page's statistics (history_stats.h). Pure C: the host suite compiles this file. */
#include "history_stats.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

static int range_lo(const cygm_thresholds_t *t)
{
    return t->low > 0 ? t->low : t->urgent_low > 0 ? t->urgent_low : 0;
}

static int range_hi(const cygm_thresholds_t *t)
{
    return t->high > 0 ? t->high : t->urgent_high > 0 ? t->urgent_high : 0;
}

int hs_zone(int v, const cygm_thresholds_t *t)
{
    const int lo = range_lo(t), hi = range_hi(t);
    if (lo > 0 && v < lo) {
        return t->urgent_low > 0 && v < t->urgent_low ? HS_Z_URGENT_LOW : HS_Z_LOW;
    }
    if (hi > 0 && v > hi) {
        return t->urgent_high > 0 && v > t->urgent_high ? HS_Z_URGENT_HIGH : HS_Z_HIGH;
    }
    return HS_Z_IN_RANGE;
}

static int pct(int part, int whole)
{
    return whole > 0 ? (100 * part + whole / 2) / whole : 0;
}

/* The in-range share is fixed; the other four take the rest by largest remainder. The rest is never less
 * than the sum of their floors nor more than that sum plus the number of them with a remainder, because the
 * in-range share is its exact value rounded to the nearest. */
static void zone_shares(hs_stats_t *s)
{
    int floor_sum = 0;
    int rem[HS_ZONES];
    for (int z = 0; z < HS_ZONES; z++) {
        rem[z] = -1;
        if (z == HS_Z_IN_RANGE) {
            s->zone_pct[z] = s->in_range_pct;
            continue;
        }
        s->zone_pct[z] = 100 * s->zone_n[z] / s->n;
        rem[z] = 100 * s->zone_n[z] % s->n;
        floor_sum += s->zone_pct[z];
    }
    for (int left = 100 - s->in_range_pct - floor_sum; left > 0; left--) {
        int best = -1;
        for (int z = 0; z < HS_ZONES; z++) {
            if (rem[z] > 0 && (best < 0 || rem[z] > rem[best])) {
                best = z;
            }
        }
        if (best < 0) {
            break;
        }
        s->zone_pct[best]++;
        rem[best] = -1;
    }
}

void hs_compute(const cygm_point_t *pts, size_t count, const cygm_thresholds_t *thr, time_t start, uint32_t window_s,
                hs_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    const int slots = window_s >= HS_SLOT_S ? (int)(window_s / HS_SLOT_S) : 1;
    int64_t sum = 0, sumsq = 0;
    int64_t longest = 0;
    time_t prev_t = 0;
    int last_slot = -1, filled = 0;
    for (size_t i = 0; i < count; i++) {
        const int v = pts[i].mgdl;
        if (v <= 0) {
            continue;
        }
        const time_t t = pts[i].t;
        if (out->n == 0 || v < out->low) {
            out->low = v;
        }
        if (out->n == 0 || v > out->high) {
            out->high = v;
        }
        if (out->n > 0 && (int64_t)t - (int64_t)prev_t > longest) {
            longest = (int64_t)t - (int64_t)prev_t;
        }
        prev_t = t;
        out->n++;
        sum += v;
        sumsq += (int64_t)v * v;
        out->zone_n[hs_zone(v, thr)]++;

        int64_t k = ((int64_t)t - (int64_t)start) / HS_SLOT_S;
        k = k < 0 ? 0 : k >= slots ? slots - 1 : k;
        if ((int)k != last_slot) {
            filled++;
            last_slot = (int)k;
        }
    }
    if (out->n == 0) {
        return;
    }
    const int n = out->n;
    out->avg = (int)((sum + n / 2) / n);
    out->in_range_pct = pct(out->zone_n[HS_Z_IN_RANGE], n);
    out->gmi_x10 = (int)((331000LL * n + 2392LL * sum + 5000LL * n) / (10000LL * n));
    if (n >= 2) {
        const double var = (double)(n * sumsq - sum * sum) / ((double)n * (n - 1));
        const double sd = sqrt(var > 0 ? var : 0);
        out->sd_x10 = (int)lround(sd * 10.0);
        out->cv_x10 = (int)lround(1000.0 * sd * n / (double)sum);
    }
    out->coverage_pct = pct(filled, slots);
    if (out->coverage_pct > 100) {
        out->coverage_pct = 100;
    }
    out->longest_gap_min = longest > HS_GAP_S ? (int)((longest + 30) / 60) : 0;
    zone_shares(out);
}
