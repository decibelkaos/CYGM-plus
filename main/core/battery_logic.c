#include "battery_logic.h"

#include <stdlib.h>
#include <string.h>

/* TUNE: the owner's 3000 mAh cell under this board's load, from the discharge run of 2026-11-08
 * (`battery hist`, 48 saved points, 604 min from 4061 mV to 3314 mV, then the charger cut the board
 * off): each point is the smoothed V_bat at which that share of the runtime was left, so the percent
 * falls evenly over a run. The top is flattened to 4050 so a full cell that sags when USB is pulled
 * still reads 100 %. The 2.0.13 guess (3700 = 45) sat 10 points low through the middle. */
static const struct { int16_t mv; int8_t pct; } k_table[] = {
    {3300, 0},  {3410, 10}, {3480, 20}, {3530, 30}, {3585, 40}, {3660, 50},
    {3740, 60}, {3800, 70}, {3885, 80}, {3965, 90}, {4050, 100},
};
#define TABLE_N    ((int)(sizeof(k_table) / sizeof(k_table[0])))
#define TABLE_TOP  4050   /* an accepted over-range reading enters the smoothing at 100 % */

static void sort_ints(int *a, int n)
{
    for (int i = 1; i < n; i++) {
        int v = a[i], j = i - 1;
        while (j >= 0 && a[j] > v) {
            a[j + 1] = a[j];
            j--;
        }
        a[j + 1] = v;
    }
}

bat_reading_t bat_reduce(const int *raw, const int *pin_mv, int n, bool calibrated)
{
    bat_reading_t r;
    memset(&r, 0, sizeof(r));
    r.calibrated = calibrated;
    if (n <= 0) return r;
    if (n > BAT_SAMPLES) n = BAT_SAMPLES;
    int a[BAT_SAMPLES], m[BAT_SAMPLES];
    memcpy(a, raw, sizeof(int) * (size_t)n);
    memcpy(m, pin_mv, sizeof(int) * (size_t)n);
    sort_ints(a, n);
    sort_ints(m, n);
    const int trim = (n > 2 * BAT_TRIM) ? BAT_TRIM : 0;
    const int lo = trim, hi = n - trim;   /* kept: [lo, hi) */
    long sr = 0, sm = 0;
    for (int i = lo; i < hi; i++) {
        sr += a[i];
        sm += m[i];
    }
    const int k = hi - lo;
    r.raw = (int)((sr + k / 2) / k);
    r.pin_mv = (int)((sm + k / 2) / k);
    r.spread_mv = m[hi - 1] - m[lo];
    r.clipped = r.raw >= BAT_RAW_CLIP || r.pin_mv >= BAT_PIN_CLIP_MV;
    return r;
}

bool bat_take(bat_sample_fn fn, void *ctx, bool calibrated, bat_reading_t *out)
{
    int raw[BAT_SAMPLES], mv[BAT_SAMPLES], n = 0;
    for (int i = 0; i < BAT_SAMPLES; i++) {
        int v = 0, m = 0;
        if (!fn(ctx, &v, &m)) continue;
        raw[n] = v;
        mv[n] = m;
        n++;
    }
    if (n < BAT_SAMPLES / 2) return false;
    *out = bat_reduce(raw, mv, n, calibrated);
    return true;
}

int bat_vbat_mv(int pin_mv)
{
    return (pin_mv * BAT_DIV_NUM + BAT_DIV_DEN / 2) / BAT_DIV_DEN;
}

int bat_percent(int vbat_mv, bool clipped)
{
    if (clipped || vbat_mv >= k_table[TABLE_N - 1].mv) return 100;
    if (vbat_mv <= k_table[0].mv) return 0;
    for (int i = 1; i < TABLE_N; i++) {
        if (vbat_mv <= k_table[i].mv) {
            const int x0 = k_table[i - 1].mv, x1 = k_table[i].mv;
            const int y0 = k_table[i - 1].pct, y1 = k_table[i].pct;
            return y0 + ((vbat_mv - x0) * (y1 - y0) + (x1 - x0) / 2) / (x1 - x0);
        }
    }
    return 100;
}

bat_kind_t bat_kind(const bat_reading_t *r)
{
    if (!r->calibrated) return BAT_KIND_UNCALIBRATED;
    if (r->spread_mv > BAT_NOISE_PIN_MV) return BAT_KIND_NOISY;
    if (r->clipped) return BAT_KIND_CELL_CLIPPED;
    const int vbat = bat_vbat_mv(r->pin_mv);
    if (vbat < BAT_ABSENT_BELOW_MV) return BAT_KIND_DEAD;
    if (vbat < BAT_LOW_BELOW_MV) return BAT_KIND_LOW_CELL;
    if (vbat <= BAT_OVER_ABOVE_MV) return BAT_KIND_CELL;
    return BAT_KIND_OVER;
}

const char *bat_kind_name(bat_kind_t k)
{
    switch (k) {
    case BAT_KIND_UNCALIBRATED: return "uncalibrated";
    case BAT_KIND_NOISY:        return "noisy";
    case BAT_KIND_DEAD:         return "dead";
    case BAT_KIND_LOW_CELL:     return "low-cell";
    case BAT_KIND_CELL:         return "cell";
    case BAT_KIND_CELL_CLIPPED: return "cell-clipped";
    case BAT_KIND_OVER:         return "over";
    default:                    return "?";
    }
}

void bat_init(bat_state_t *s)
{
    memset(s, 0, sizeof(*s));
    s->shown_pct = -1;
    s->last_kind = BAT_KIND_UNCALIBRATED;
}

void bat_forget(bat_state_t *s)
{
    s->present = false;
    s->streak = 0;
    s->charging = false;
    s->outlier_streak = 0;
    s->ignored = false;
    s->have_ref = false;
    s->cell_mv = 0;
    s->have_ema = false;
    s->shown_pct = -1;
    s->ext = false;
    s->trend_n = 0;
    s->trend_div = 0;
}

void bat_trend_reset(bat_state_t *s)
{
    s->trend_n = 0;
    s->trend_div = 0;
}

/* One accepted cell reading's smoothed V_bat into the outside-power question (battery_logic.h). */
static void trend_step(bat_state_t *s, int mv)
{
    if (mv >= BAT_EXT_LEVEL_MV) s->ext = true;
    if (++s->trend_div < BAT_TREND_EVERY) return;
    s->trend_div = 0;
    if (s->trend_n == BAT_TREND_N) {
        memmove(s->trend, s->trend + 1, (BAT_TREND_N - 1) * sizeof(s->trend[0]));
        s->trend_n--;
    }
    s->trend[s->trend_n++] = (int16_t)mv;
    const int n = s->trend_n;
    if (n > BAT_TREND_OLD) {
        int lo = s->trend[0], hi = s->trend[0];
        for (int i = 1; i < n - BAT_TREND_OLD; i++) {
            if (s->trend[i] < lo) lo = s->trend[i];
            if (s->trend[i] > hi) hi = s->trend[i];
        }
        if (mv - hi >= BAT_EXT_RISE_MV) {
            s->ext = true;
        } else if (mv - lo <= -BAT_EXT_FALL_MV && mv < BAT_EXT_LEVEL_MV) {
            s->ext = false;
        }
    } else if (n >= BAT_EXT_EARLY_N) {
        const int d = mv - s->trend[0];
        if (d >= BAT_EXT_EARLY_RISE_MV) {
            s->ext = true;
        } else if (d <= -BAT_EXT_EARLY_FALL_MV && mv < BAT_EXT_LEVEL_MV) {
            s->ext = false;
        }
    }
}

/* One step of the exponential average toward mv; the last sixteenth of a millivolt is closed one
 * unit at a time, so a steady input is reached exactly. */
static void ema_step(bat_state_t *s, int mv)
{
    const int target = mv * 16;
    if (!s->have_ema) {
        s->ema_x16 = target;
        s->have_ema = true;
        return;
    }
    const int delta = target - s->ema_x16;
    int step = delta / BAT_EMA_N;
    if (step == 0 && delta != 0) step = delta > 0 ? 1 : -1;
    s->ema_x16 += step;
}

/* The shown percent follows the table of the smoothed V_bat through the dead band and the
 * hysteresis; 0 and 100 are reached on a 1 % step. */
static void percent_follow(bat_state_t *s, int sm)
{
    const int raw_pct = bat_percent(sm, false);
    const int d = abs(raw_pct - s->shown_pct);
    const bool moved = abs(sm - s->anchor_mv) >= BAT_HYST_MV;
    if (s->shown_pct < 0 || (moved && (d >= BAT_PCT_DEADBAND || (d > 0 && (raw_pct == 0 || raw_pct == 100))))) {
        s->shown_pct = raw_pct;
        s->anchor_mv = sm;
    }
}

bool bat_update(bat_state_t *s, const bat_reading_t *r, bool usb_host, bat_view_t *view)
{
    const bat_view_t before = {s->present, s->present ? s->shown_pct : -1, s->charging};
    const bat_kind_t kind = bat_kind(r);
    const int vbat = bat_vbat_mv(r->pin_mv);
    s->last_kind = kind;
    s->last_vbat_mv = vbat;

    /* An outlier is a transient until BAT_OUTLIER_CONFIRM in a row. Without calibration or with noise
     * the voltage means nothing, so such a reading is no jump. */
    const bool measured = kind != BAT_KIND_UNCALIBRATED && kind != BAT_KIND_NOISY;
    const bool over = kind == BAT_KIND_OVER || kind == BAT_KIND_CELL_CLIPPED;
    const bool jump = measured && !over && s->have_ref && abs(vbat - s->ref_mv) > BAT_JUMP_MV;
    if (!over && !jump) {
        s->outlier_streak = 0;
    } else if (s->outlier_streak < BAT_OUTLIER_CONFIRM) {
        s->outlier_streak++;
    }
    s->ignored = (over || jump) && s->outlier_streak < BAT_OUTLIER_CONFIRM;

    if (!s->ignored) {
        const int mv = over ? TABLE_TOP : vbat;
        if (measured) {
            s->ref_mv = mv;
            s->have_ref = true;
        }
        const bool cell = over || kind == BAT_KIND_CELL || kind == BAT_KIND_LOW_CELL;
        s->cell_mv = cell ? mv : 0;
        /* What is shown changes only after BAT_CONFIRM readings in a row disagree with it; when the
         * battery goes, its average and percent go with it. */
        if (cell == s->present) {
            s->streak = 0;
        } else if (++s->streak >= BAT_CONFIRM) {
            s->present = cell;
            s->streak = 0;
            if (!cell) {
                s->have_ema = false;
                s->shown_pct = -1;
            }
        }
        if (cell) ema_step(s, mv);
        s->last_smooth_mv = s->have_ema ? (s->ema_x16 + 8) / 16 : 0;
        if (s->present && cell) {
            percent_follow(s, s->last_smooth_mv);
            trend_step(s, s->last_smooth_mv);
        } else if (!s->present) {
            s->ext = false;
            s->trend_n = 0;
            s->trend_div = 0;
        }
    }
    s->charging = s->present && (usb_host || s->ext) && s->cell_mv >= BAT_LOW_BELOW_MV;

    view->present = s->present;
    view->pct = s->present ? s->shown_pct : -1;
    view->charging = s->charging;
    return view->present != before.present || view->pct != before.pct || view->charging != before.charging;
}
