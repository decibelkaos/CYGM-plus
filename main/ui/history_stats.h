/*
 * The statistics of the history page (scr_history.c) over one window of readings. Pure C, no LVGL: the host
 * suite tests/host/test_history_stats.c checks every figure.
 *
 * Input: the points cygm_history_copy() returned, oldest first (gap points, mgdl 0, are skipped), the
 * snapshot's four thresholds (0: that tier is switched off) and the window, which starts at `start` and is
 * window_s long. What the figures mean and how they are worded on the page: DECISIONS.md, 2026-11-08,
 * "History page statistics".
 *
 *  n             readings in the window
 *  low, high     the lowest and highest reading, mg/dL, not clamped to the plot's 40-400
 *  avg           the mean, rounded to the nearest mg/dL (display only: SD, CV and GMI use the exact mean)
 *  in_range_pct  share of readings in the user's range, lo <= v <= hi, rounded to the nearest percent. A tier
 *                that is off folds into the next tier out: an off Low makes the urgent low the range's lower
 *                edge, an off High the urgent high its upper one; with both tiers of a side off that side is
 *                open (hs_zone())
 *  sd_x10        sample standard deviation (n - 1), tenths of a mg/dL; 0 below two readings
 *  cv_x10        SD / exact mean x 100, tenths of a percent
 *  gmi_x10       3.31 + 0.02392 x exact mean, tenths of a percent (mean 150: 6.9)
 *  coverage_pct  5-minute slots of the window that hold a reading / window_s / 300, nearest percent, at most
 *                100. Slot k covers start + 300k up to start + 300(k + 1); a reading at or past the window's
 *                end counts in the last slot, one before its start in the first
 *  longest_gap_min  the longest step between two consecutive readings, nearest minute, when it is longer
 *                than 15 minutes (HS_GAP_S); 0 means none. The time from the window's start to the first
 *                reading is not a gap: a young history is not missing data
 *  zone_n, zone_pct  readings below the urgent low, between it and the range, in the range, between the
 *                range and the urgent high, above the urgent high (hs_zone()). zone_pct[HS_Z_IN_RANGE] is
 *                in_range_pct, so the bar and the tile never disagree; the other four share the rest by
 *                largest remainder (ties to the lower zone), so the five sum to exactly 100
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include "cygm_model.h"

#define HS_SLOT_S       300          /* coverage counts 5-minute slots */
#define HS_GAP_S        (15 * 60)    /* a longer step between readings is a gap (as cygm_history_copy marks one) */
#define HS_ENOUGH_N     2            /* fewer readings: every figure is "--" */
#define HS_LITTLE_PCT   70           /* less coverage: GMI and CV are marked as resting on little data */
#define HS_CV_HIGH_X10  360          /* a CV above 36 % is shown in the high colour */

enum { HS_Z_URGENT_LOW = 0, HS_Z_LOW, HS_Z_IN_RANGE, HS_Z_HIGH, HS_Z_URGENT_HIGH, HS_ZONES };

typedef struct {
    int n;
    int low, high, avg;
    int in_range_pct;
    int sd_x10;
    int cv_x10;
    int gmi_x10;
    int coverage_pct;
    int longest_gap_min;
    int zone_n[HS_ZONES];
    int zone_pct[HS_ZONES];
} hs_stats_t;

void hs_compute(const cygm_point_t *pts, size_t count, const cygm_thresholds_t *thr, time_t start, uint32_t window_s,
                hs_stats_t *out);

/* The zone of one reading: below the range (under the urgent low: HS_Z_URGENT_LOW, else HS_Z_LOW), in it, or
 * above it (over the urgent high: HS_Z_URGENT_HIGH, else HS_Z_HIGH). Both thresholds of the range belong to it;
 * the urgent ones belong to the band next to the range. Off tiers fold as in_range_pct says. */
int hs_zone(int mgdl, const cygm_thresholds_t *thr);

static inline bool hs_enough(const hs_stats_t *s) { return s->n >= HS_ENOUGH_N; }
static inline bool hs_little(const hs_stats_t *s) { return s->coverage_pct < HS_LITTLE_PCT; }
