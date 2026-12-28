/*
 * The history page (W12): a tap on the home chart opens a kit page with the chart over the whole width, five
 * ranges, a tap to inspect a reading, and the window's statistics (history_stats.h; what they mean is in
 * DECISIONS.md, 2026-11-08, "History page statistics"). W15 adds a day mode: one local calendar day at a time
 * from cygm_days.h, stepped through the days that hold readings.
 *
 * Body (480 x 276 at y 44, not scrolling), top to bottom:
 *   y   2- 49  live mode: range pills 1 h, 3 h, 6 h, 12 h, 24 h and "Days", 73 x 48 each, 6 apart from x 6;
 *              day mode: the day bar in their place: "<" 48 x 48 at x 6, the date centred on x 193 (with
 *              "from the card" beside it), ">" 48 x 48 at x 332, "Live" 88 x 48 at x 386
 *   y  53-152  plot card, x 6-473: y labels in its left 36 px, the data area x 42-465 / y 59-135 (screen
 *              x 42-465, y 103-179), the time labels in the 17 px under it
 *   y 156-197  tiles Low, Average, High, In your range, GMI est., CV
 *   y 201-242  tiles Readings, Coverage, Longest gap, then the zone bar over the rest of the width
 *   y 246-260  "Information only. Not for treatment decisions.", whole on one line
 *   y 261-275  the estimate note, right aligned: at 12 px the two do not fit one 468 px line (277 + 253 px)
 * The header's right end holds the current reading and its age, in both modes.
 *
 * Everything the page holds, the 1,600-point copy (a window or a day) and the day list included, is one PSRAM
 * block allocated on open and freed on the body's LV_EVENT_DELETE, whoever deletes the page (Back, the 120 s
 * idle return, an alarm's return home). A 250 ms timer reads the snapshot when its seq moves. In live mode it
 * copies the history only when the newest reading's time, the range, the unit, the clock format or the
 * thresholds changed. In day mode it reads the day's status only when cygm_day_seq() moved and copies the day
 * only when that status is READY for the day the page asked for, so a late answer for a day stepped past is
 * ignored. The plot is invalidated only then and when a reading is inspected, so a page with nothing new
 * draws no frame. Holding "<" or ">" steps a week (seven days of the list) at 600 ms and every 600 ms after,
 * counted on this timer, which runs every 50 ms while an arrow is held.
 */
#include "scr_history.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board_config.h"
#include "cygm_days.h"
#include "cygm_model.h"
#include "days_rules.h"
#include "esp_heap_caps.h"
#include "history_stats.h"
#include "ui_age.h"
#include "ui_chart.h"
#include "ui_kit.h"
#include "ui_theme.h"

#define H_POINTS     1600          /* 24 h at one reading a minute (1,441) plus gap points; one 25 h day */
#define H_POLL_MS    250
#define H_HOLD_POLL_MS 50          /* the timer's period while "<" or ">" is held */
#define H_HOLD_MS    600           /* a hold steps a week after this, and again every this long */
#define H_WEEK       7             /* list entries a held step moves */
#define H_LIST_TICKS 8             /* day mode reads the list again after this many ticks (2 s) */
#define H_IDLE_MS    120000
#define H_JOIN_S     (15 * 60)     /* readings this close are joined by the line */
#define H_SHADE_S    (30 * 60)     /* a longer gap is shaded */
#define H_LEVEL_MGDL 5             /* a change this small is level in the inspect pill */
#define H_HIDE_S     (15 * 60)     /* the header's number becomes "---", as on the home screen */
#define H_DAY_TICK_H 4             /* day mode's time labels: every 4 hours of the clock */
#define H_CHANGE_S   (2 * 3600)    /* on a clock-change day, readings before 02:00 take the day's first offset */
#define Y_MIN        40
#define Y_MAX        400

#define M_X          6
#define CONTENT_W    (UI_W - 2 * M_X)
#define ROW_Y        2
#define ROW_H        48
#define PILL_W       73
#define PILL_GAP     6
#define ARROW_W      48
#define LIVE_W       88
#define NEXT_X       (CONTENT_W - LIVE_W - PILL_GAP - ARROW_W)
#define PLOT_Y       53
#define PLOT_H       100
#define TILE1_Y      156
#define TILE2_Y      201
#define TILE_H       42
#define TILE_GAP     4
#define FOOT_Y       246
#define GUTTER_L     36            /* the plot's y labels */
#define PAD_R        8
#define PAD_T        6
#define TIME_ROW     17            /* the time labels under the data area */
#define BAR_X        8             /* the zone bar inside its tile */
#define BAR_Y        8
#define BAR_H        10
#define PCT_Y        21
#define MAX_TICKS    8
#define ARROW_SZ     14            /* the inspect pill's change arrow */

enum { ARROW_NONE = 0, ARROW_UP, ARROW_DOWN, ARROW_LEVEL };

#define RANGES 5
static const int k_hours[RANGES] = {1, 3, 6, 12, 24};
static const int k_step_min[RANGES] = {15, 30, 60, 120, 240};

enum { T_LOW, T_AVG, T_HIGH, T_RANGE, T_GMI, T_CV, T_COUNT, T_COVER, T_GAP, TILES };
static const char *const k_tile_name[TILES] = {"Low", "Average", "High", "In your range", "GMI est.", "CV",
                                               "Readings", "Coverage", "Longest gap"};
/* The widest value each tile shows, which sizes it with its name. */
static const char *const k_tile_widest[TILES] = {"22.2", "22.2", "33.3", "100%", "10.0%", "100.0%",
                                                 "1441", "100%", "23 h 55 min"};
static const uint32_t k_zone_rgb[HS_ZONES] = {COLOR_RED, COLOR_YELLOW, COLOR_GREEN, COLOR_ORANGE, COLOR_RED};

static const char k_note[] = "GMI and CV are estimates for this window.";
static const char k_note_little[] = "* little data in this window.";
static const char k_note_day[] = "GMI and CV are estimates for this day.";
static const char k_note_day_little[] = "* little data on this day.";
static const char k_failed[] = "That day could not be read from the card.";

typedef struct {
    time_t t;
    char txt[32];
} tick_t;

typedef struct {
    cygm_point_t pts[H_POINTS];
    size_t n;
    int newest;                    /* index of the newest reading in pts, -1 none */
    int sel;                       /* index of the inspected reading, -1 none */
    hs_stats_t st;
    cygm_snapshot_t snap;
    uint32_t seq;
    bool have_snap;
    bool have_plot;                /* the plot has something computed to draw */
    struct {
        bool valid;
        time_t reading_time;
        int range;
        bool mmol, hour24, time_valid;
        cygm_thresholds_t thr;
    } key;                         /* what the plot and the tiles were computed from */
    int range;                     /* index into k_hours */
    uint32_t window;
    time_t start, right;
    cygm_thresholds_t thr;         /* the snapshot's: 0 is a tier switched off */
    cygm_thresholds_t zone_thr;    /* for ui_zone_rgb(): an off tier moved out of reach */
    bool mmol;
    tick_t tick[MAX_TICKS];
    int nticks;

    /* Day mode (W15). */
    bool day_mode;
    int live_range;                /* the range to return to */
    int32_t day;                   /* the day asked for, YYYYMMDD */
    int32_t today;                 /* the local date as the page last saw it */
    uint32_t day_seq;              /* cygm_day_seq() last handled */
    uint8_t day_state, day_source;
    time_t day_start, day_end;
    int64_t day_mid;               /* the day's local midnight, counted as if it were UTC */
    int off_start, off_end;        /* the offset at the day's start and at its end */
    bool day_older, day_newer;     /* the list has a day that way */
    int hold_dir;                  /* -1 "<" held, +1 ">" held, 0 none */
    int hold_done;                 /* week steps the hold has made */
    uint32_t hold_t0;
    int list_age;
    struct {
        bool mmol, hour24;
        cygm_thresholds_t thr;
        time_t reading_time;
    } dkey;                        /* what the day's figures were computed from */
    int32_t list[DAYS_LIST_MAX];
    size_t list_n;

    lv_timer_t *timer;
    lv_obj_t *body, *plot, *pill, *pill_val, *pill_arrow, *pill_time, *nodata, *value, *age, *note;
    lv_obj_t *pills[RANGES];
    lv_obj_t *range_row, *days_pill, *days_lbl;
    lv_obj_t *day_bar, *day_label, *card_label, *prev, *next, *prev_lbl, *next_lbl;
    lv_obj_t *tile_name[TILES], *tile_val[TILES];
    lv_obj_t *zseg[HS_ZONES], *zpct[HS_ZONES], *zdash;
    lv_coord_t bar_w;
} hist_t;

static hist_t *s_h;

/* ---- helpers ---- */

static void no_focus(lv_obj_t *o)
{
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
}

static lv_coord_t text_w(const char *t, const lv_font_t *f)
{
    return lv_txt_get_width(t, (uint32_t)strlen(t), f, 0, LV_TEXT_FLAG_NONE);
}

static int range_index(int hours)
{
    for (int i = 0; i < RANGES; i++) {
        if (k_hours[i] == hours) {
            return i;
        }
    }
    return -1;
}

/* ui_zone_rgb() reads a 0 threshold as a real one; an off tier is moved where no reading reaches it, which
 * folds it into its neighbour as the statistics do. */
static cygm_thresholds_t zone_thresholds(const cygm_thresholds_t *t)
{
    return (cygm_thresholds_t){
        .urgent_low = t->urgent_low > 0 ? t->urgent_low : -1,
        .low = t->low > 0 ? t->low : -1,
        .high = t->high > 0 ? t->high : 100000,
        .urgent_high = t->urgent_high > 0 ? t->urgent_high : 100000,
    };
}

/* A statistic's colour by its zone as the statistics count it (both range thresholds in range): white in
 * range, as the home numeral is. */
static uint32_t stat_rgb(int mgdl, const cygm_thresholds_t *t)
{
    static const uint32_t rgb[HS_ZONES] = {COLOR_RED, COLOR_YELLOW, COLOR_TEXT_WHITE, COLOR_ORANGE, COLOR_RED};
    return rgb[hs_zone(mgdl, t)];
}

static void data_area(const hist_t *h, lv_area_t *d)
{
    lv_area_t a;
    lv_obj_get_coords(h->plot, &a);
    d->x1 = (lv_coord_t)(a.x1 + GUTTER_L);
    d->x2 = (lv_coord_t)(a.x2 - PAD_R);
    d->y1 = (lv_coord_t)(a.y1 + PAD_T);
    d->y2 = (lv_coord_t)(a.y2 - TIME_ROW);
}

static lv_coord_t x_of(const hist_t *h, const lv_area_t *d, time_t t)
{
    int64_t dt = (int64_t)t - (int64_t)h->start;
    dt = dt < 0 ? 0 : dt > (int64_t)h->window ? (int64_t)h->window : dt;
    return (lv_coord_t)(d->x1 + dt * (lv_area_get_width(d) - 1) / (int64_t)h->window);
}

static lv_coord_t y_of(const lv_area_t *d, int v)
{
    v = v < Y_MIN ? Y_MIN : v > Y_MAX ? Y_MAX : v;
    return (lv_coord_t)(d->y2 - (v - Y_MIN) * (lv_area_get_height(d) - 1) / (Y_MAX - Y_MIN));
}

/* The local time of t, counted as if it were UTC. Live mode uses the offset now; day mode the day's own (a
 * summer day keeps its summer clock in winter), the first offset before 02:00 on a clock-change day. */
static int64_t local_of(const hist_t *h, time_t t)
{
    if (!h->day_mode) {
        return (int64_t)t + h->snap.utc_offset_s;
    }
    const int64_t a = (int64_t)t + h->off_start;
    return h->off_start == h->off_end || a < h->day_mid + H_CHANGE_S ? a : (int64_t)t + h->off_end;
}

static void fmt_local(const hist_t *h, int64_t local, bool hours_only, char *buf, size_t n)
{
    const time_t lt = (time_t)local;
    struct tm tm;
    gmtime_r(&lt, &tm);
    if (h->snap.hour24) {
        snprintf(buf, n, "%02d:%02d", tm.tm_hour, tm.tm_min);
    } else {
        const int h12 = tm.tm_hour % 12 ? tm.tm_hour % 12 : 12;
        const char *ap = tm.tm_hour >= 12 ? "PM" : "AM";
        if (hours_only) {
            snprintf(buf, n, "%d %s", h12, ap);
        } else {
            snprintf(buf, n, "%d:%02d %s", h12, tm.tm_min, ap);
        }
    }
}

/* The clock time of t ("2:35 PM", "14:35"; "2 PM" with hours_only), or how long before the window's right
 * edge it is when the clock is not set ("-42 min"). */
static void fmt_time(const hist_t *h, time_t t, bool hours_only, char *buf, size_t n)
{
    if (!h->snap.time_valid && !h->day_mode) {
        if (n > 1) {
            buf[0] = '-';
            ui_fmt_duration((int)(h->right - t), buf + 1, n - 1);
        }
        return;
    }
    fmt_local(h, local_of(h, t), hours_only, buf, n);
}

/* ---- drawing ---- */

static void hline(lv_draw_ctx_t *ctx, const lv_area_t *d, lv_coord_t y, uint32_t rgb, lv_opa_t opa)
{
    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.color = lv_color_hex(rgb);
    l.opa = opa;
    l.width = 1;
    l.dash_width = 4;
    l.dash_gap = 4;
    const lv_point_t p1 = {d->x1, y}, p2 = {d->x2, y};
    lv_draw_line(ctx, &l, &p1, &p2);
}

static void disc(lv_draw_ctx_t *ctx, lv_coord_t x, lv_coord_t y, int r, lv_color_t col)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = col;
    d.bg_opa = LV_OPA_COVER;
    d.radius = LV_RADIUS_CIRCLE;
    const lv_area_t a = {(lv_coord_t)(x - r), (lv_coord_t)(y - r), (lv_coord_t)(x + r), (lv_coord_t)(y + r)};
    lv_draw_rect(ctx, &d, &a);
}

static void shade(lv_draw_ctx_t *ctx, lv_coord_t x1, lv_coord_t y1, lv_coord_t x2, lv_coord_t y2, uint32_t rgb,
                  lv_opa_t opa)
{
    if (x2 < x1 || y2 < y1) {
        return;
    }
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = lv_color_hex(rgb);
    r.bg_opa = opa;
    const lv_area_t a = {x1, y1, x2, y2};
    lv_draw_rect(ctx, &r, &a);
}

static void caret(lv_draw_ctx_t *ctx, lv_coord_t x, lv_coord_t base, int dir, uint32_t rgb)
{
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = lv_color_hex(rgb);
    r.bg_opa = LV_OPA_COVER;
    const lv_point_t p[3] = {{(lv_coord_t)(x - 4), base}, {(lv_coord_t)(x + 4), base},
                             {x, (lv_coord_t)(base + 4 * dir)}};
    lv_draw_triangle(ctx, &r, p);
}

static void text(lv_draw_ctx_t *ctx, const char *t, lv_coord_t x1, lv_coord_t x2, lv_coord_t y,
                 lv_text_align_t align)
{
    lv_draw_label_dsc_t l;
    lv_draw_label_dsc_init(&l);
    l.font = &lv_font_montserrat_12;
    l.color = lv_color_hex(COLOR_TEXT_GRAY);
    l.align = align;
    const lv_area_t a = {x1, y, x2, (lv_coord_t)(y + lv_font_montserrat_12.line_height - 1)};
    lv_draw_label(ctx, &l, &a, t, NULL);
}

/* The y labels at High, Low and 300, a line apart and inside the card; 300 gives way to a threshold. */
static void draw_ylabels(lv_draw_ctx_t *ctx, const hist_t *h, const lv_area_t *a, const lv_area_t *d)
{
    const lv_coord_t lh = lv_font_montserrat_12.line_height;
    int v[3], n = 0;
    if (h->thr.high > 0) v[n++] = h->thr.high;
    if (h->thr.low > 0) v[n++] = h->thr.low;
    lv_coord_t y[3];
    for (int i = 0; i < n; i++) {
        y[i] = (lv_coord_t)(y_of(d, v[i]) - lh / 2);
    }
    if (n == 2 && y[1] < y[0] + lh) {
        y[1] = (lv_coord_t)(y[0] + lh);
    }
    const lv_coord_t y300 = (lv_coord_t)(y_of(d, 300) - lh / 2);
    bool clear = true;
    for (int i = 0; i < n; i++) {
        clear = clear && (y300 + lh <= y[i] || y300 >= y[i] + lh);
    }
    if (clear) {
        v[n] = 300;
        y[n++] = y300;
    }
    for (int i = 0; i < n; i++) {
        char b[8];
        ui_fmt_glucose(v[i], h->mmol, b, sizeof(b));
        lv_coord_t yy = y[i] < a->y1 + 1 ? (lv_coord_t)(a->y1 + 1) : y[i];
        yy = yy > d->y2 - lh / 2 ? (lv_coord_t)(d->y2 - lh / 2) : yy;
        text(ctx, b, (lv_coord_t)(a->x1 + 2), (lv_coord_t)(d->x1 - 5), yy, LV_TEXT_ALIGN_RIGHT);
    }
}

static void draw_ticks(lv_draw_ctx_t *ctx, const hist_t *h, const lv_area_t *d)
{
    lv_draw_line_dsc_t g;
    lv_draw_line_dsc_init(&g);
    g.color = lv_color_hex(CYGM_EDGE);
    g.opa = 90;
    g.width = 1;
    g.dash_width = 2;
    g.dash_gap = 4;
    lv_coord_t last_r = -1000;
    for (int i = 0; i < h->nticks; i++) {
        const lv_coord_t x = x_of(h, d, h->tick[i].t);
        const lv_point_t p1 = {x, d->y1}, p2 = {x, d->y2};
        lv_draw_line(ctx, &g, &p1, &p2);
        const lv_coord_t w = text_w(h->tick[i].txt, &lv_font_montserrat_12);
        const lv_coord_t l = (lv_coord_t)(x - w / 2);
        if (l < d->x1 - GUTTER_L + 4 || l + w > d->x2 + PAD_R - 2 || l < last_r + 8) {
            continue;
        }
        text(ctx, h->tick[i].txt, l, (lv_coord_t)(l + w), (lv_coord_t)(d->y2 + 3), LV_TEXT_ALIGN_LEFT);
        last_r = (lv_coord_t)(l + w);
    }
}

/* The line: readings 15 minutes or less apart are joined, a segment coloured by the zone of its middle; two
 * readings in the same pixel column draw once. A reading joined to nothing is a dot. */
static void draw_line(lv_draw_ctx_t *ctx, const hist_t *h, const lv_area_t *d)
{
    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.width = 3;
    l.opa = LV_OPA_COVER;
    l.round_start = 1;
    l.round_end = 1;
    bool have = false, single = false;
    lv_coord_t px = 0, py = 0;
    int pv = 0;
    time_t pt = 0;
    lv_coord_t cx_top = -100, cx_bot = -100;
    for (size_t i = 0; i < h->n; i++) {
        const int v = h->pts[i].mgdl;
        if (v <= 0) {
            continue;
        }
        const time_t t = h->pts[i].t;
        const lv_coord_t x = x_of(h, d, t), y = y_of(d, v);
        if (v > Y_MAX && x - cx_top >= 8) {
            caret(ctx, x, (lv_coord_t)(d->y1 - 1), -1, ui_zone_rgb(v, &h->zone_thr));
            cx_top = x;
        } else if (v < Y_MIN && x - cx_bot >= 8) {
            caret(ctx, x, (lv_coord_t)(d->y2 + 1), 1, ui_zone_rgb(v, &h->zone_thr));
            cx_bot = x;
        }
        if (have && t - pt <= H_JOIN_S) {
            single = false;
            if (x == px && (int)i != h->newest) {
                pt = t;
                continue;
            }
            l.color = lv_color_hex(ui_zone_rgb((pv + v) / 2, &h->zone_thr));
            const lv_point_t p1 = {px, py}, p2 = {x, y};
            lv_draw_line(ctx, &l, &p1, &p2);
        } else {
            if (have && single) {
                disc(ctx, px, py, 2, lv_color_hex(ui_zone_rgb(pv, &h->zone_thr)));
            }
            single = true;
        }
        have = true;
        px = x;
        py = y;
        pv = v;
        pt = t;
    }
    if (have && single) {
        disc(ctx, px, py, 2, lv_color_hex(ui_zone_rgb(pv, &h->zone_thr)));
    }
}

static void plot_draw_cb(lv_event_t *e)
{
    const hist_t *h = lv_event_get_user_data(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    if (!h->have_plot) {
        return;
    }
    lv_area_t a, d;
    lv_obj_get_coords(h->plot, &a);
    data_area(h, &d);

    /* The range band, the gaps over 30 minutes, then the dashed thresholds (a tier that is off has none). */
    const int lo = h->thr.low > 0 ? h->thr.low : h->thr.urgent_low;
    const int hi = h->thr.high > 0 ? h->thr.high : h->thr.urgent_high;
    shade(ctx, d.x1, hi > 0 ? y_of(&d, hi) : d.y1, d.x2, lo > 0 ? y_of(&d, lo) : d.y2, COLOR_GREEN, 30);
    time_t pt = 0;
    for (size_t i = 0; i < h->n; i++) {
        if (h->pts[i].mgdl <= 0) {
            continue;
        }
        if (pt && h->pts[i].t - pt > H_SHADE_S) {
            shade(ctx, (lv_coord_t)(x_of(h, &d, pt) + 2), d.y1, (lv_coord_t)(x_of(h, &d, h->pts[i].t) - 2), d.y2,
                  CYGM_EDGE, 60);
        }
        pt = h->pts[i].t;
    }
    if (h->thr.high > 0) hline(ctx, &d, y_of(&d, h->thr.high), 0x6496DC, 140);
    if (h->thr.low > 0) hline(ctx, &d, y_of(&d, h->thr.low), 0x6496DC, 140);
    if (h->thr.urgent_high > 0) hline(ctx, &d, y_of(&d, h->thr.urgent_high), COLOR_RED, 110);
    if (h->thr.urgent_low > 0) hline(ctx, &d, y_of(&d, h->thr.urgent_low), COLOR_RED, 110);

    draw_ticks(ctx, h, &d);
    draw_ylabels(ctx, h, &a, &d);
    draw_line(ctx, h, &d);

    if (h->newest >= 0) {
        const cygm_point_t *p = &h->pts[h->newest];
        const lv_coord_t x = x_of(h, &d, p->t), y = y_of(&d, p->mgdl);
        disc(ctx, x, y, 5, ui_card_color());
        disc(ctx, x, y, 4, lv_color_hex(ui_zone_rgb(p->mgdl, &h->zone_thr)));
    }
    if (h->sel >= 0) {
        const cygm_point_t *p = &h->pts[h->sel];
        const lv_coord_t x = x_of(h, &d, p->t), y = y_of(&d, p->mgdl);
        lv_draw_line_dsc_t c;
        lv_draw_line_dsc_init(&c);
        c.color = lv_color_hex(COLOR_TEXT_WHITE);
        c.opa = 170;
        c.width = 1;
        const lv_point_t p1 = {x, d.y1}, p2 = {x, d.y2};
        lv_draw_line(ctx, &c, &p1, &p2);
        disc(ctx, x, y, 6, lv_color_hex(COLOR_TEXT_WHITE));
        disc(ctx, x, y, 4, lv_color_hex(ui_zone_rgb(p->mgdl, &h->zone_thr)));
    }
}

/* ---- the header's reading ---- */

static void header_update(hist_t *h)
{
    const cygm_snapshot_t *s = &h->snap;
    const bool have = s->have_reading && s->state != CYGM_DATA_NONE && s->state != CYGM_DATA_NOT_CONFIGURED;
    char v[8] = "---", age[24] = "";
    uint32_t rgb = COLOR_TEXT_DIM;
    if (have && s->age_s <= H_HIDE_S) {
        ui_fmt_glucose(s->mgdl, s->mmol, v, sizeof(v));
        const cygm_thresholds_t zt = zone_thresholds(&s->thresholds);
        const bool old = s->state != CYGM_DATA_OK || s->age_s >= s->stale_after_s;
        rgb = old ? COLOR_TEXT_DIM : ui_zone_rgb(s->mgdl, &zt);
    }
    if (have) {
        ui_fmt_duration(s->age_s, age, sizeof(age));
    }
    ui_set_text(h->value, v);
    ui_set_text_color(h->value, rgb);
    ui_set_text(h->age, age);
}

/* ---- tiles and the zone bar ---- */

static void tile_set(hist_t *h, int t, const char *txt, uint32_t rgb)
{
    ui_set_text(h->tile_val[t], txt);
    ui_set_text_color(h->tile_val[t], rgb);
}

static void tiles_update(hist_t *h)
{
    const hs_stats_t *st = &h->st;
    const bool ok = hs_enough(st), little = ok && hs_little(st);
    ui_set_text(h->tile_name[T_GMI], little ? "GMI est.*" : "GMI est.");
    ui_set_text(h->tile_name[T_CV], little ? "CV*" : "CV");
    ui_set_text(h->note, h->day_mode ? (little ? k_note_day_little : k_note_day) : little ? k_note_little : k_note);
    if (!ok) {
        for (int t = 0; t < TILES; t++) {
            tile_set(h, t, "--", COLOR_TEXT_WHITE);
        }
        return;
    }
    char b[32];
    ui_fmt_glucose(st->low, h->mmol, b, sizeof(b));
    tile_set(h, T_LOW, b, stat_rgb(st->low, &h->thr));
    ui_fmt_glucose(st->avg, h->mmol, b, sizeof(b));
    tile_set(h, T_AVG, b, stat_rgb(st->avg, &h->thr));
    ui_fmt_glucose(st->high, h->mmol, b, sizeof(b));
    tile_set(h, T_HIGH, b, stat_rgb(st->high, &h->thr));
    snprintf(b, sizeof(b), "%d%%", st->in_range_pct);
    tile_set(h, T_RANGE, b, COLOR_TEXT_WHITE);
    snprintf(b, sizeof(b), "%d.%d%%", st->gmi_x10 / 10, st->gmi_x10 % 10);
    tile_set(h, T_GMI, b, little ? COLOR_TEXT_DIM : COLOR_TEXT_WHITE);
    snprintf(b, sizeof(b), "%d.%d%%", st->cv_x10 / 10, st->cv_x10 % 10);
    tile_set(h, T_CV, b, little ? COLOR_TEXT_DIM : st->cv_x10 > HS_CV_HIGH_X10 ? COLOR_ORANGE : COLOR_GREEN);
    snprintf(b, sizeof(b), "%d", st->n);
    tile_set(h, T_COUNT, b, COLOR_TEXT_WHITE);
    snprintf(b, sizeof(b), "%d%%", st->coverage_pct);
    tile_set(h, T_COVER, b, COLOR_TEXT_WHITE);
    if (st->longest_gap_min) {
        ui_fmt_duration(st->longest_gap_min * 60, b, sizeof(b));
    } else {
        snprintf(b, sizeof(b), "none");
    }
    tile_set(h, T_GAP, b, COLOR_TEXT_WHITE);
}

/* Segments as wide as their share of the readings; under them the low, in-range and high shares, each centred
 * on its segment and kept inside the bar, printed when it does not run into one placed before it. */
static void zone_update(hist_t *h)
{
    const hs_stats_t *st = &h->st;
    const bool ok = hs_enough(st);
    ui_set_hidden(h->zdash, ok);
    lv_coord_t seg_x[HS_ZONES], seg_w[HS_ZONES];
    int cum = 0;
    lv_coord_t prev = 0;
    for (int z = 0; z < HS_ZONES; z++) {
        cum += ok ? st->zone_n[z] : 0;
        const lv_coord_t x = ok ? (lv_coord_t)((h->bar_w * cum + st->n / 2) / st->n) : 0;
        seg_x[z] = prev;
        seg_w[z] = (lv_coord_t)(x - prev);
        prev = x;
        if (seg_w[z] > 0) {
            lv_obj_set_pos(h->zseg[z], (lv_coord_t)(BAR_X + seg_x[z]), BAR_Y);
            lv_obj_set_size(h->zseg[z], seg_w[z], BAR_H);
        }
        ui_set_hidden(h->zseg[z], seg_w[z] <= 0);
    }
    static const int order[3] = {HS_Z_IN_RANGE, HS_Z_LOW, HS_Z_HIGH};
    lv_coord_t placed_l[3], placed_r[3];
    int placed = 0;
    for (int k = 0; k < 3; k++) {
        const int z = order[k];
        lv_obj_t *l = h->zpct[z];
        bool show = ok && st->zone_pct[z] > 0;
        if (show) {
            char b[16];
            snprintf(b, sizeof(b), "%d%%", st->zone_pct[z]);
            ui_set_text(l, b);
            const lv_coord_t w = text_w(b, &lv_font_montserrat_12);
            lv_coord_t x = (lv_coord_t)(seg_x[z] + seg_w[z] / 2 - w / 2);
            x = x < 0 ? 0 : x + w > h->bar_w ? (lv_coord_t)(h->bar_w - w) : x;
            for (int i = 0; i < placed; i++) {
                show = show && (x + w + 4 <= placed_l[i] || x >= placed_r[i] + 4);
            }
            if (show) {
                lv_obj_set_pos(l, (lv_coord_t)(BAR_X + x), PCT_Y);
                placed_l[placed] = x;
                placed_r[placed++] = (lv_coord_t)(x + w);
            }
        }
        ui_set_hidden(l, !show);
    }
}

/* ---- computing ---- */

static void ticks_compute(hist_t *h)
{
    const int step = k_step_min[h->range] * 60;
    const bool hours_only = k_hours[h->range] >= 6;
    h->nticks = 0;
    if (h->snap.time_valid) {
        const int64_t off = h->snap.utc_offset_s;
        for (int64_t lt = ((int64_t)h->start + off + step - 1) / step * step;
             lt <= (int64_t)h->right + off && h->nticks < MAX_TICKS; lt += step) {
            tick_t *k = &h->tick[h->nticks++];
            k->t = (time_t)(lt - off);
            fmt_time(h, k->t, hours_only, k->txt, sizeof(k->txt));
        }
    } else {
        for (int i = 1; h->nticks < MAX_TICKS && (int64_t)i * step <= (int64_t)h->window; i++) {
            tick_t *k = &h->tick[h->nticks++];
            k->t = h->right - (time_t)i * step;
            if (step < 3600) {
                snprintf(k->txt, sizeof(k->txt), "-%d min", i * step / 60);
            } else {
                snprintf(k->txt, sizeof(k->txt), "-%d h", i * step / 3600);
            }
        }
    }
}

/* The newest real reading's index, -1 for none. */
static int newest_index(const hist_t *h)
{
    for (size_t i = h->n; i-- > 0;) {
        if (h->pts[i].mgdl > 0) {
            return (int)i;
        }
    }
    return -1;
}

static void recompute(hist_t *h)
{
    cygm_snapshot_t s;
    if (cygm_get_snapshot(&s)) {   /* the clock as it is now, not when the seq last moved */
        h->snap = s;
        h->have_snap = true;
    }
    const cygm_snapshot_t *sn = &h->snap;
    h->window = (uint32_t)k_hours[h->range] * 3600u;
    h->right = sn->time_valid ? sn->now : sn->reading_time;
    h->start = h->right - (time_t)h->window;
    h->thr = sn->thresholds;
    h->zone_thr = zone_thresholds(&sn->thresholds);
    h->mmol = sn->mmol;
    h->n = h->right > 0 ? cygm_history_copy(h->pts, H_POINTS, h->window) : 0;
    hs_compute(h->pts, h->n, &h->thr, h->start, h->window, &h->st);
    h->newest = newest_index(h);
    ticks_compute(h);
    tiles_update(h);
    zone_update(h);
    header_update(h);
    ui_set_text(h->nodata, "Not enough data for this range");
    ui_set_hidden(h->nodata, hs_enough(&h->st));
    h->sel = -1;
    ui_set_hidden(h->pill, true);
    h->have_plot = true;
    h->key.valid = true;
    h->key.reading_time = sn->reading_time;
    h->key.range = h->range;
    h->key.mmol = sn->mmol;
    h->key.hour24 = sn->hour24;
    h->key.time_valid = sn->time_valid;
    h->key.thr = sn->thresholds;
    lv_obj_invalidate(h->plot);
    printf("HIST %dh: copied %u points, %d readings, right=%lld\n", k_hours[h->range], (unsigned)h->n, h->st.n,
           (long long)h->right);
}

static bool key_moved(const hist_t *h)
{
    const cygm_snapshot_t *s = &h->snap;
    return !h->key.valid || h->key.reading_time != s->reading_time || h->key.range != h->range ||
           h->key.mmol != s->mmol || h->key.hour24 != s->hour24 || h->key.time_valid != s->time_valid ||
           memcmp(&h->key.thr, &s->thresholds, sizeof(h->key.thr)) != 0;
}

/* ---- day mode (W15) ---- */

static void pills_update(hist_t *h);

/* The local date now, as the snapshot says (the day service works it out the same way); 0 with no clock. */
static int32_t today_of(const cygm_snapshot_t *s)
{
    if (!s->time_valid) {
        return 0;
    }
    const time_t local = s->now + s->utc_offset_s;
    struct tm tm;
    gmtime_r(&local, &tm);
    return days_make(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

/* The day as a sentence takes it: "today", "yesterday", "Sun 8 Nov". */
static void day_phrase(const hist_t *h, char *out, size_t n)
{
    char w[DAYS_WORDS_MAX];
    days_words(h->day, h->today, w, sizeof(w));
    if (h->day == h->today) {
        snprintf(out, n, "today");
    } else if (h->day == days_add(h->today, -1)) {
        snprintf(out, n, "yesterday");
    } else {
        snprintf(out, n, "%s", w);
    }
}

/* The list entry `steps` away from the day shown in the list's order (newest first): negative older, positive
 * newer, stopping at the list's ends. 0 when the list holds no day that way. */
static int32_t day_target(const hist_t *h, int steps)
{
    const size_t n = h->list_n;
    if (steps < 0) {
        size_t i = 0;
        while (i < n && h->list[i] >= h->day) {
            i++;
        }
        if (i >= n) {
            return 0;
        }
        i += (size_t)(-steps - 1);
        return h->list[i < n ? i : n - 1];
    }
    size_t i = n;
    while (i > 0 && h->list[i - 1] <= h->day) {
        i--;
    }
    if (i == 0) {
        return 0;
    }
    const size_t back = (size_t)(steps - 1);
    return h->list[i - 1 >= back ? i - 1 - back : 0];
}

/* The arrows: dim and inert where the list has no day that way. */
static void arrows_update(hist_t *h)
{
    h->day_older = day_target(h, -1) != 0;
    h->day_newer = day_target(h, 1) != 0;
    ui_set_text_color(h->prev_lbl, h->day_older ? COLOR_TEXT_WHITE : COLOR_TEXT_DIM);
    ui_set_text_color(h->next_lbl, h->day_newer ? COLOR_TEXT_WHITE : COLOR_TEXT_DIM);
}

static void list_read(hist_t *h)
{
    h->list_n = cygm_day_list(h->list, DAYS_LIST_MAX);
    h->list_age = 0;
    arrows_update(h);
}

/* The day bar's words and "from the card". */
static void bar_update(hist_t *h)
{
    char w[DAYS_WORDS_MAX];
    days_words(h->day, h->today, w, sizeof(w));
    ui_set_text(h->day_label, w);
    ui_set_hidden(h->card_label, !(h->day_state == CYGM_DAY_READY && h->day_source == CYGM_DAY_SRC_CARD));
}

static void ticks_day(hist_t *h)
{
    h->nticks = 0;
    for (int k = 0; k * H_DAY_TICK_H < 24 && h->nticks < MAX_TICKS; k++) {
        const int64_t local = h->day_mid + (int64_t)k * H_DAY_TICK_H * 3600;
        tick_t *t = &h->tick[h->nticks++];
        t->t = (time_t)(local - (k == 0 ? h->off_start : h->off_end));
        fmt_local(h, local, true, t->txt, sizeof(t->txt));
    }
}

/* The plot, the tiles and the messages from the day's status and the readings in pts. */
static void day_refresh(hist_t *h)
{
    const cygm_snapshot_t *sn = &h->snap;
    h->thr = sn->thresholds;
    h->zone_thr = zone_thresholds(&sn->thresholds);
    h->mmol = sn->mmol;
    if (h->day_end <= h->day_start) {   /* not known yet: the day as the snapshot's offset has it */
        h->day_start = (time_t)(days_local_midnight(h->day) - sn->utc_offset_s);
        h->day_end = h->day_start + 86400;
    }
    h->day_mid = days_local_midnight(h->day);
    h->off_start = (int)(h->day_mid - (int64_t)h->day_start);
    h->off_end = (int)(h->day_mid + 86400 - (int64_t)h->day_end);
    h->start = h->day_start;
    h->right = h->day_end;
    h->window = (uint32_t)(h->day_end - h->day_start);
    const bool ready = h->day_state == CYGM_DAY_READY;
    if (!ready) {
        h->n = 0;
    }
    hs_compute(h->pts, h->n, &h->thr, h->start, h->window, &h->st);
    h->newest = ready && h->day == h->today ? newest_index(h) : -1;
    ticks_day(h);
    tiles_update(h);
    zone_update(h);
    header_update(h);
    char phrase[DAYS_WORDS_MAX], msg[64] = "";
    day_phrase(h, phrase, sizeof(phrase));
    if (h->day_state == CYGM_DAY_LOADING || h->day_state == CYGM_DAY_IDLE) {
        snprintf(msg, sizeof(msg), "Loading %s...", phrase);
    } else if (h->day_state == CYGM_DAY_EMPTY) {
        if (h->day == h->today || h->day == days_add(h->today, -1)) {
            snprintf(msg, sizeof(msg), "No readings %s.", phrase);
        } else {
            snprintf(msg, sizeof(msg), "No readings on %s.", phrase);
        }
    } else if (h->day_state == CYGM_DAY_FAILED) {
        snprintf(msg, sizeof(msg), "%s", k_failed);
    } else if (!hs_enough(&h->st)) {
        snprintf(msg, sizeof(msg), "Not enough data for this day");
    }
    ui_set_text(h->nodata, msg);
    ui_set_hidden(h->nodata, !msg[0]);
    bar_update(h);
    h->sel = -1;
    ui_set_hidden(h->pill, true);
    h->have_plot = true;
    h->dkey.mmol = sn->mmol;
    h->dkey.hour24 = sn->hour24;
    h->dkey.thr = sn->thresholds;
    h->dkey.reading_time = sn->reading_time;
    lv_obj_invalidate(h->plot);
    static const char *const k_state[] = {"idle", "loading", "ready", "empty", "failed"};
    printf("HIST day %ld %s: %u readings%s\n", (long)h->day, k_state[h->day_state <= CYGM_DAY_FAILED ? h->day_state : 0],
           (unsigned)h->n, h->card_label && !lv_obj_has_flag(h->card_label, LV_OBJ_FLAG_HIDDEN) ? ", from the card" : "");
}

/* Reads the day's status when its seq moved; copies the readings only when they are READY for this day.
 * True when it showed what it read. */
static bool day_poll(hist_t *h)
{
    const uint32_t seq = cygm_day_seq();
    if (seq == h->day_seq) {
        return false;
    }
    cygm_day_status_t st;
    if (!cygm_day_status(&st)) {
        return false;
    }
    if (st.day != h->day) {   /* a late answer for a day stepped past */
        h->day_seq = seq;
        return false;
    }
    size_t n = 0;
    if (st.state == CYGM_DAY_READY) {
        n = cygm_day_copy(h->pts, H_POINTS);
        if (n == 0 && st.count > 0) {
            return false;   /* the buffer was busy: the next tick */
        }
    }
    h->day_seq = seq;
    h->day_state = st.state;
    h->day_source = st.source;
    if (st.state != CYGM_DAY_IDLE) {
        h->day_start = st.start;
        h->day_end = st.end;
    }
    h->n = n;
    day_refresh(h);
    return true;
}

/* Asks for a day and shows what the service has for it at once (a day in memory is READY straight away). */
static void day_show(hist_t *h, int32_t day)
{
    h->day = day;
    h->n = 0;
    h->day_start = h->day_end = 0;
    if (cygm_day_request(day)) {
        h->day_state = CYGM_DAY_LOADING;
        h->day_seq = cygm_day_seq() - 1;   /* read the status now, whatever its seq */
    } else {
        h->day_state = CYGM_DAY_FAILED;
        h->day_seq = cygm_day_seq();
    }
    h->day_source = CYGM_DAY_SRC_NONE;
    arrows_update(h);
    if (!day_poll(h)) {
        day_refresh(h);   /* "Loading ..." until the answer comes, or why there is none */
    }
}

/* Steps through the list: negative older, positive newer. Nothing where the list ends. */
static void day_step(hist_t *h, int steps)
{
    list_read(h);
    const int32_t d = day_target(h, steps);
    if (d == 0) {
        printf("HIST day step %+d: none that way\n", steps);
        return;
    }
    printf("HIST day step %+d: %ld\n", steps, (long)d);
    day_show(h, d);
}

static void modes_show(hist_t *h)
{
    ui_set_hidden(h->range_row, h->day_mode);
    ui_set_hidden(h->day_bar, !h->day_mode);
}

static bool day_enter(hist_t *h, int32_t day)
{
    if (!h->have_snap || !h->snap.time_valid) {
        printf("HIST days: the clock is not set\n");
        return false;
    }
    h->today = today_of(&h->snap);
    if (!h->day_mode) {
        h->live_range = h->range;
        h->day_mode = true;
        modes_show(h);
    }
    list_read(h);
    day_show(h, day ? day : h->today);
    return true;
}

static void day_leave(hist_t *h)
{
    if (!h->day_mode) {
        return;
    }
    h->day_mode = false;
    h->hold_dir = 0;
    lv_timer_set_period(h->timer, H_POLL_MS);
    h->range = h->live_range;
    h->key.valid = false;
    modes_show(h);
    pills_update(h);
    recompute(h);
    printf("HIST live %dh\n", k_hours[h->range]);
}

static void day_tick(hist_t *h)
{
    if (h->hold_dir) {
        const uint32_t held = lv_tick_elaps(h->hold_t0);
        const int due = held < H_HOLD_MS ? 0 : (int)((held - H_HOLD_MS) / H_HOLD_MS) + 1;
        while (h->hold_done < due) {
            h->hold_done++;
            day_step(h, h->hold_dir * H_WEEK);
        }
    }
    const int32_t today = today_of(&h->snap);
    if (today && today != h->today) {   /* past midnight: the words move on */
        h->today = today;
        list_read(h);
        day_refresh(h);
    }
    if (++h->list_age >= H_LIST_TICKS) {
        list_read(h);
    }
    day_poll(h);
}

/* ---- the timer ---- */

static void tick_cb(lv_timer_t *t)
{
    hist_t *h = t->user_data;
    const uint32_t seq = cygm_snapshot_seq();
    bool snap_moved = false;
    if (!h->have_snap || seq != h->seq) {
        cygm_snapshot_t s;
        if (cygm_get_snapshot(&s)) {
            h->snap = s;
            h->seq = seq;
            h->have_snap = true;
            snap_moved = true;
            header_update(h);
            ui_set_text_color(h->days_lbl, s.time_valid ? COLOR_TEXT_WHITE : COLOR_TEXT_DIM);
        }
    }
    if (!h->have_snap) {
        return;
    }
    if (!h->day_mode) {
        if (key_moved(h)) {
            recompute(h);
        }
        return;
    }
    if (snap_moved) {
        const cygm_snapshot_t *s = &h->snap;
        if (h->day == h->today && h->dkey.reading_time != s->reading_time) {
            day_show(h, h->day);   /* a new reading today: today again, from memory at once */
        } else if (h->dkey.mmol != s->mmol || h->dkey.hour24 != s->hour24 ||
                   memcmp(&h->dkey.thr, &s->thresholds, sizeof(h->dkey.thr)) != 0) {
            day_refresh(h);
        }
    }
    day_tick(h);
}

/* ---- input ---- */

static void pills_update(hist_t *h)
{
    for (int i = 0; i < RANGES; i++) {
        ui_set_bg(h->pills[i], i == h->range ? COLOR_BTN_BLUE : CYGM_BTN_BG, LV_OPA_COVER);
    }
}

/* Shows the range now and copies on the timer's next pass; 3-24 h become the home chart's range too. */
static void choose(hist_t *h, int i, bool store)
{
    if (i < 0 || i >= RANGES || i == h->range) {
        return;
    }
    h->range = i;
    h->sel = -1;
    ui_set_hidden(h->pill, true);
    pills_update(h);
    const bool home = store && k_hours[i] >= 3;
    if (home) {
        ui_chart_set_range(i - 1);
    }
    lv_timer_ready(h->timer);
    printf("HIST range %dh%s\n", k_hours[i], home ? ", stored for the home chart" : "");
}

static void pill_cb(lv_event_t *e)
{
    choose(lv_event_get_user_data(e), (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e)), true);
}

static void days_pill_cb(lv_event_t *e)
{
    day_enter(lv_event_get_user_data(e), 0);
}

static void live_pill_cb(lv_event_t *e)
{
    day_leave(lv_event_get_user_data(e));
}

/* "<" and ">": a tap steps one day of the list; a hold steps a week at 600 ms and every 600 ms after. */
static void arrow_cb(lv_event_t *e)
{
    hist_t *h = lv_event_get_user_data(e);
    const int dir = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    switch (lv_event_get_code(e)) {
    case LV_EVENT_PRESSED:
        h->hold_dir = dir;
        h->hold_done = 0;
        h->hold_t0 = lv_tick_get();
        lv_timer_set_period(h->timer, H_HOLD_POLL_MS);
        break;
    case LV_EVENT_RELEASED:
    case LV_EVENT_PRESS_LOST:
        h->hold_dir = 0;
        lv_timer_set_period(h->timer, H_POLL_MS);
        break;
    case LV_EVENT_CLICKED:
        if (h->hold_done == 0) {   /* a hold that stepped weeks is not also a tap */
            day_step(h, dir);
        }
        break;
    default:
        break;
    }
}

/* The inspect pill's change arrow in its ARROW_SZ square: up, down, or level (pointing right). */
static void arrow_draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    const int dir = (int)(intptr_t)lv_obj_get_user_data(o);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    const lv_coord_t cx = (lv_coord_t)((a.x1 + a.x2) / 2), cy = (lv_coord_t)((a.y1 + a.y2) / 2);
    lv_point_t s1, s2, tri[3];
    if (dir == ARROW_UP) {
        s1 = (lv_point_t){cx, (lv_coord_t)(a.y2 - 1)};
        s2 = (lv_point_t){cx, (lv_coord_t)(a.y1 + 5)};
        tri[0] = (lv_point_t){(lv_coord_t)(cx - 5), (lv_coord_t)(a.y1 + 6)};
        tri[1] = (lv_point_t){(lv_coord_t)(cx + 5), (lv_coord_t)(a.y1 + 6)};
        tri[2] = (lv_point_t){cx, a.y1};
    } else if (dir == ARROW_DOWN) {
        s1 = (lv_point_t){cx, (lv_coord_t)(a.y1 + 1)};
        s2 = (lv_point_t){cx, (lv_coord_t)(a.y2 - 5)};
        tri[0] = (lv_point_t){(lv_coord_t)(cx - 5), (lv_coord_t)(a.y2 - 6)};
        tri[1] = (lv_point_t){(lv_coord_t)(cx + 5), (lv_coord_t)(a.y2 - 6)};
        tri[2] = (lv_point_t){cx, a.y2};
    } else if (dir == ARROW_LEVEL) {
        s1 = (lv_point_t){(lv_coord_t)(a.x1 + 1), cy};
        s2 = (lv_point_t){(lv_coord_t)(a.x2 - 5), cy};
        tri[0] = (lv_point_t){(lv_coord_t)(a.x2 - 6), (lv_coord_t)(cy - 5)};
        tri[1] = (lv_point_t){(lv_coord_t)(a.x2 - 6), (lv_coord_t)(cy + 5)};
        tri[2] = (lv_point_t){a.x2, cy};
    } else {
        return;
    }
    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.color = lv_color_hex(COLOR_TEXT_WHITE);
    l.width = 2;
    lv_draw_line(ctx, &l, &s1, &s2);
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = lv_color_hex(COLOR_TEXT_WHITE);
    r.bg_opa = LV_OPA_COVER;
    lv_draw_triangle(ctx, &r, tri);
}

static void inspect(hist_t *h, int i)
{
    h->sel = i;
    lv_obj_invalidate(h->plot);
    if (i < 0) {
        ui_set_hidden(h->pill, true);
        printf("HIST inspect cleared\n");
        return;
    }
    const cygm_point_t *p = &h->pts[i];
    int prev = -1;
    for (int k = i - 1; k >= 0; k--) {
        if (h->pts[k].mgdl > 0) {
            prev = k;
            break;
        }
    }
    /* The change against the reading before it, when that one is close enough to be joined to it. */
    int dir = ARROW_NONE;
    if (prev >= 0 && p->t - h->pts[prev].t <= H_JOIN_S) {
        const int dv = p->mgdl - h->pts[prev].mgdl;
        dir = dv > H_LEVEL_MGDL ? ARROW_UP : dv < -H_LEVEL_MGDL ? ARROW_DOWN : ARROW_LEVEL;
    }
    static const char *const k_dir_word[] = {"none", "up", "down", "level"};
    char v[8], tm[32];
    ui_fmt_glucose(p->mgdl, h->mmol, v, sizeof(v));
    fmt_time(h, p->t, false, tm, sizeof(tm));
    ui_set_text(h->pill_val, v);
    ui_set_text(h->pill_time, tm);
    lv_obj_set_user_data(h->pill_arrow, (void *)(intptr_t)dir);
    ui_set_hidden(h->pill_arrow, dir == ARROW_NONE);
    const lv_coord_t vw = text_w(v, &lv_font_montserrat_16), tw = text_w(tm, &lv_font_montserrat_16);
    lv_coord_t cx = (lv_coord_t)(8 + vw + 6);
    if (dir != ARROW_NONE) {
        lv_obj_align(h->pill_arrow, LV_ALIGN_LEFT_MID, cx, 0);
        cx = (lv_coord_t)(cx + ARROW_SZ + 6);
    }
    lv_obj_align(h->pill_time, LV_ALIGN_LEFT_MID, cx, 0);

    lv_area_t a, d;
    lv_obj_get_coords(h->plot, &a);
    data_area(h, &d);
    const lv_coord_t x = x_of(h, &d, p->t), y = y_of(&d, p->mgdl);
    const lv_coord_t pw = (lv_coord_t)(cx + tw + 8);
    const lv_coord_t ph = (lv_coord_t)(lv_font_montserrat_16.line_height + 6);
    lv_coord_t px = (lv_coord_t)(x - pw / 2), py = (lv_coord_t)(y - 10 - ph);
    px = px < a.x1 + 4 ? (lv_coord_t)(a.x1 + 4) : px + pw > a.x2 - 4 ? (lv_coord_t)(a.x2 - 4 - pw) : px;
    if (py < a.y1 + 2) {
        py = (lv_coord_t)(y + 10);   /* no room above: under the point */
    }
    lv_obj_set_size(h->pill, pw, ph);
    lv_obj_set_pos(h->pill, (lv_coord_t)(px - a.x1), (lv_coord_t)(py - a.y1));
    ui_set_hidden(h->pill, false);
    printf("HIST inspect %s %s change %s\n", v, tm, k_dir_word[dir]);
}

static void plot_click_cb(lv_event_t *e)
{
    hist_t *h = lv_event_get_user_data(e);
    lv_indev_t *in = lv_indev_get_act();
    if (!in || h->st.n == 0) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(in, &p);
    lv_area_t d;
    data_area(h, &d);
    int best = -1;
    lv_coord_t best_dx = 0;
    for (size_t i = 0; i < h->n; i++) {
        if (h->pts[i].mgdl <= 0) {
            continue;
        }
        lv_coord_t dx = (lv_coord_t)(x_of(h, &d, h->pts[i].t) - p.x);
        dx = dx < 0 ? (lv_coord_t)-dx : dx;
        if (best < 0 || dx <= best_dx) {   /* on a tie the newer reading */
            best = (int)i;
            best_dx = dx;
        }
    }
    inspect(h, best == h->sel ? -1 : best);
}

/* A swipe across the plot steps the range, left to a longer one, right to a shorter one; in day mode it steps
 * the day, left to an older one. A swipe in any direction is never a tap, so an up or down one does nothing. */
static void plot_gesture_cb(lv_event_t *e)
{
    hist_t *h = lv_event_get_user_data(e);
    lv_indev_t *in = lv_indev_get_act();
    const lv_dir_t dir = lv_indev_get_gesture_dir(in);
    lv_indev_wait_release(in);
    if (dir != LV_DIR_LEFT && dir != LV_DIR_RIGHT) {
        return;
    }
    printf("HIST swipe %s\n", dir == LV_DIR_LEFT ? "left" : "right");
    if (h->day_mode) {
        day_step(h, dir == LV_DIR_LEFT ? -1 : 1);
        return;
    }
    choose(h, h->range + (dir == LV_DIR_LEFT ? 1 : -1), true);
}

static void body_delete_cb(lv_event_t *e)
{
    hist_t *h = lv_event_get_user_data(e);
    if (h->timer) {
        lv_timer_del(h->timer);
    }
    if (s_h == h) {
        s_h = NULL;
    }
    heap_caps_free(h);
    printf("HIST closed\n");
}

/* ---- building ---- */

static lv_obj_t *card(lv_obj_t *parent, lv_coord_t x, lv_coord_t y, lv_coord_t w, lv_coord_t hgt)
{
    lv_obj_t *c = ui_plain(parent);
    ui_glass_card(c);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, hgt);
    return c;
}

/* A 48 px tall pill button with its label centred; the label is returned through `lbl`. */
static lv_obj_t *button(lv_obj_t *parent, lv_coord_t x, lv_coord_t w, const lv_font_t *f, const char *txt,
                        lv_obj_t **lbl)
{
    lv_obj_t *b = ui_plain(parent);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    no_focus(b);
    lv_obj_set_pos(b, x, 0);
    lv_obj_set_size(b, w, ROW_H);
    lv_obj_set_style_radius(b, ROW_H / 2, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(CYGM_BTN_BG), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_mix(lv_color_hex(CYGM_EDGE), lv_color_hex(CYGM_BTN_BG), CYGM_EDGE_OPA), 0);
    lv_obj_t *l = ui_label(b, f, COLOR_TEXT_WHITE, txt);
    lv_obj_center(l);
    if (lbl) {
        *lbl = l;
    }
    return b;
}

static void build_tile(hist_t *h, int t, lv_coord_t x, lv_coord_t y, lv_coord_t w)
{
    lv_obj_t *c = card(h->body, x, y, w, TILE_H);
    h->tile_name[t] = ui_label(c, &lv_font_montserrat_12, COLOR_TEXT_GRAY, k_tile_name[t]);
    lv_obj_align(h->tile_name[t], LV_ALIGN_TOP_MID, 0, 3);
    h->tile_val[t] = ui_label(c, &lv_font_montserrat_18, COLOR_TEXT_WHITE, "--");
    lv_obj_align(h->tile_val[t], LV_ALIGN_BOTTOM_MID, 0, -2);
}

/* Each tile as wide as its name or its widest value plus 12 px, the rest of the row shared out evenly. */
static lv_coord_t tile_min_w(int t)
{
    const lv_coord_t a = text_w(k_tile_name[t], &lv_font_montserrat_12);
    const lv_coord_t b = text_w(k_tile_widest[t], &lv_font_montserrat_18);
    return (lv_coord_t)((a > b ? a : b) + 12);
}

static lv_obj_t *row_box(hist_t *h)
{
    lv_obj_t *r = ui_plain(h->body);
    lv_obj_set_pos(r, M_X, ROW_Y);
    lv_obj_set_size(r, CONTENT_W, ROW_H);
    return r;
}

static void build_rows(hist_t *h)
{
    /* Live mode: the five ranges and "Days". */
    h->range_row = row_box(h);
    for (int i = 0; i < RANGES; i++) {
        char t[16];
        snprintf(t, sizeof(t), "%d h", k_hours[i]);
        lv_obj_t *b = button(h->range_row, (lv_coord_t)(i * (PILL_W + PILL_GAP)), PILL_W, &lv_font_montserrat_18, t,
                             NULL);
        lv_obj_set_user_data(b, (void *)(intptr_t)i);
        lv_obj_add_event_cb(b, pill_cb, LV_EVENT_CLICKED, h);
        h->pills[i] = b;
    }
    h->days_pill = button(h->range_row, (lv_coord_t)(RANGES * (PILL_W + PILL_GAP)), PILL_W, &lv_font_montserrat_18,
                          "Days", &h->days_lbl);
    lv_obj_add_event_cb(h->days_pill, days_pill_cb, LV_EVENT_CLICKED, h);
    pills_update(h);

    /* Day mode: "<", the date, ">", "Live". */
    h->day_bar = row_box(h);
    h->prev = button(h->day_bar, 0, ARROW_W, &lv_font_montserrat_20, LV_SYMBOL_LEFT, &h->prev_lbl);
    h->next = button(h->day_bar, NEXT_X, ARROW_W, &lv_font_montserrat_20, LV_SYMBOL_RIGHT, &h->next_lbl);
    lv_obj_set_user_data(h->prev, (void *)(intptr_t)-1);
    lv_obj_set_user_data(h->next, (void *)(intptr_t)1);
    lv_obj_add_event_cb(h->prev, arrow_cb, LV_EVENT_ALL, h);
    lv_obj_add_event_cb(h->next, arrow_cb, LV_EVENT_ALL, h);
    lv_obj_t *live = button(h->day_bar, (lv_coord_t)(CONTENT_W - LIVE_W), LIVE_W, &lv_font_montserrat_18, "Live", NULL);
    lv_obj_add_event_cb(live, live_pill_cb, LV_EVENT_CLICKED, h);
    lv_obj_t *g = ui_plain(h->day_bar);   /* the date and "from the card", centred between the arrows */
    lv_obj_set_size(g, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_layout(g, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(g, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(g, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(g, 8, 0);
    lv_obj_align(g, LV_ALIGN_CENTER, (ARROW_W + PILL_GAP + NEXT_X - PILL_GAP) / 2 - CONTENT_W / 2, 0);
    h->day_label = ui_label(g, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "Today");
    h->card_label = ui_label(g, &lv_font_montserrat_12, COLOR_TEXT_GRAY, "from the card");
    lv_obj_add_flag(h->card_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(h->day_bar, LV_OBJ_FLAG_HIDDEN);
}

static void build(hist_t *h)
{
    lv_obj_t *scr = lv_obj_get_screen(h->body);

    /* The current reading, pinned at the header's right end. */
    lv_obj_t *r = ui_plain(scr);
    lv_obj_set_size(r, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_layout(r, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(r, 8, 0);
    lv_obj_align(r, LV_ALIGN_TOP_RIGHT, -10, 10);
    h->value = ui_label(r, &lv_font_montserrat_20, COLOR_TEXT_DIM, "---");
    h->age = ui_label(r, &lv_font_montserrat_16, COLOR_TEXT_GRAY, "");

    build_rows(h);

    h->plot = card(h->body, M_X, PLOT_Y, CONTENT_W, PLOT_H);
    lv_obj_add_flag(h->plot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(h->plot, LV_OBJ_FLAG_GESTURE_BUBBLE);
    no_focus(h->plot);
    lv_obj_add_event_cb(h->plot, plot_draw_cb, LV_EVENT_DRAW_MAIN, h);
    lv_obj_add_event_cb(h->plot, plot_click_cb, LV_EVENT_CLICKED, h);
    lv_obj_add_event_cb(h->plot, plot_gesture_cb, LV_EVENT_GESTURE, h);
    h->nodata = ui_label(h->plot, &lv_font_montserrat_16, COLOR_TEXT_GRAY, "Not enough data for this range");
    lv_obj_align(h->nodata, LV_ALIGN_CENTER, (GUTTER_L - PAD_R) / 2, -(TIME_ROW - PAD_T) / 2);
    lv_obj_add_flag(h->nodata, LV_OBJ_FLAG_HIDDEN);
    h->pill = ui_plain(h->plot);
    lv_obj_set_style_bg_color(h->pill, lv_color_hex(CYGM_PANEL_BG), 0);
    lv_obj_set_style_bg_opa(h->pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(h->pill, lv_color_hex(COLOR_ACCENT_BLUE), 0);
    lv_obj_set_style_border_width(h->pill, 1, 0);
    lv_obj_set_style_radius(h->pill, 12, 0);
    h->pill_val = ui_label(h->pill, &lv_font_montserrat_16, COLOR_TEXT_WHITE, "");
    lv_obj_align(h->pill_val, LV_ALIGN_LEFT_MID, 8, 0);
    h->pill_arrow = ui_plain(h->pill);
    lv_obj_set_size(h->pill_arrow, ARROW_SZ, ARROW_SZ);
    lv_obj_add_event_cb(h->pill_arrow, arrow_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    h->pill_time = ui_label(h->pill, &lv_font_montserrat_16, COLOR_TEXT_WHITE, "");
    lv_obj_add_flag(h->pill, LV_OBJ_FLAG_HIDDEN);

    /* Row one: the six in the legacy order, sized to their words. */
    lv_coord_t w[TILES], sum = 0;
    for (int t = T_LOW; t <= T_CV; t++) {
        w[t] = tile_min_w(t);
        sum = (lv_coord_t)(sum + w[t]);
    }
    const lv_coord_t extra = (lv_coord_t)((CONTENT_W - 5 * TILE_GAP - sum) / 6);
    lv_coord_t x = M_X;
    for (int t = T_LOW; t <= T_CV; t++) {
        w[t] = (lv_coord_t)(w[t] + extra);
        if (t == T_CV) {
            w[t] = (lv_coord_t)(M_X + CONTENT_W - x);   /* the last one takes the rounding */
        }
        build_tile(h, t, x, TILE1_Y, w[t]);
        x = (lv_coord_t)(x + w[t] + TILE_GAP);
    }
    /* Row two: three tiles sized to their words, then the zone bar over the rest. */
    x = M_X;
    for (int t = T_COUNT; t <= T_GAP; t++) {
        w[t] = tile_min_w(t);
        build_tile(h, t, x, TILE2_Y, w[t]);
        x = (lv_coord_t)(x + w[t] + TILE_GAP);
    }
    lv_obj_t *z = card(h->body, x, TILE2_Y, (lv_coord_t)(M_X + CONTENT_W - x), TILE_H);
    h->bar_w = (lv_coord_t)(M_X + CONTENT_W - x - 2 * BAR_X);
    for (int k = 0; k < HS_ZONES; k++) {
        h->zseg[k] = ui_plain(z);
        lv_obj_set_style_bg_color(h->zseg[k], lv_color_hex(k_zone_rgb[k]), 0);
        lv_obj_set_style_bg_opa(h->zseg[k], LV_OPA_COVER, 0);
        lv_obj_add_flag(h->zseg[k], LV_OBJ_FLAG_HIDDEN);
        h->zpct[k] = NULL;
    }
    h->zpct[HS_Z_LOW] = ui_label(z, &lv_font_montserrat_12, COLOR_YELLOW, "");
    h->zpct[HS_Z_IN_RANGE] = ui_label(z, &lv_font_montserrat_12, COLOR_GREEN, "");
    h->zpct[HS_Z_HIGH] = ui_label(z, &lv_font_montserrat_12, COLOR_ORANGE, "");
    for (int k = HS_Z_LOW; k <= HS_Z_HIGH; k++) {
        lv_obj_add_flag(h->zpct[k], LV_OBJ_FLAG_HIDDEN);
    }
    h->zdash = ui_label(z, &lv_font_montserrat_18, COLOR_TEXT_WHITE, "--");
    lv_obj_center(h->zdash);

    lv_obj_t *f = ui_label(h->body, &lv_font_montserrat_12, COLOR_TEXT_GRAY, "Information only. Not for treatment decisions.");
    lv_obj_set_pos(f, M_X, FOOT_Y);
    h->note = ui_label(h->body, &lv_font_montserrat_12, COLOR_TEXT_GRAY, k_note);
    lv_obj_align(h->note, LV_ALIGN_TOP_RIGHT, -M_X, FOOT_Y + lv_font_montserrat_12.line_height);
}

/* ---- entry points ---- */

void scr_history_open(int range_h)
{
    int idx = range_index(range_h);
    if (idx < 0) {
        idx = range_index(ui_chart_hours());
    }
    if (idx < 0) {
        idx = 2;
    }
    if (s_h) {
        /* Already open (the console asking again): show that range there, as the console's choice. */
        day_leave(s_h);
        choose(s_h, idx, false);
        return;
    }
    hist_t *h = heap_caps_calloc(1, sizeof(*h), MALLOC_CAP_SPIRAM);
    if (!h) {
        printf("HIST not opened: no PSRAM for %u B\n", (unsigned)sizeof(*h));
        return;
    }
    const kit_page_opts_t o = {.no_scroll = true, .idle_ms = H_IDLE_MS};
    lv_obj_t *b = kit_page_open("History", &o);
    if (!b) {
        heap_caps_free(h);
        return;
    }
    h->body = b;
    h->range = idx;
    h->sel = -1;
    h->newest = -1;
    build(h);
    lv_obj_add_event_cb(b, body_delete_cb, LV_EVENT_DELETE, h);
    h->timer = lv_timer_create(tick_cb, H_POLL_MS, h);
    s_h = h;
    printf("HIST open %dh, %u B in PSRAM\n", k_hours[idx], (unsigned)sizeof(*h));
    tick_cb(h->timer);
}

bool scr_history_close(void)
{
    if (!s_h || lv_scr_act() != lv_obj_get_screen(s_h->body)) {
        return false;
    }
    kit_page_close();
    return true;
}

int scr_history_hours(void)
{
    return s_h ? k_hours[s_h->range] : 0;
}

bool scr_history_day(int32_t yyyymmdd)
{
    return s_h && day_enter(s_h, yyyymmdd);
}

bool scr_history_live(void)
{
    if (!s_h || !s_h->day_mode) {
        return false;
    }
    day_leave(s_h);
    return true;
}

int32_t scr_history_day_shown(void)
{
    return s_h && s_h->day_mode ? s_h->day : 0;
}

void scr_history_print(void)
{
    const hist_t *h = s_h;
    if (!h) {
        printf("HIST status open=0\n");
        return;
    }
    static const char *const k_state[] = {"idle", "loading", "ready", "empty", "failed"};
    static const char *const k_source[] = {"none", "memory", "card"};
    const hs_stats_t *st = &h->st;
    printf("HIST status open=1 range=%dh n=%d low=%d avg=%d high=%d in_range=%d gmi=%d.%d cv=%d.%d coverage=%d "
           "gap_min=%d zones=%d/%d/%d/%d/%d enough=%d little=%d sel=%d mode=%s day=%ld words=\"%s\" state=%s "
           "source=%s card=%d msg=\"%s\" older=%d newer=%d ring=%d window=%lld tiles=\"%s\" \"%s\" \"%s\" \"%s\" \"%s\" "
           "\"%s\" \"%s\" \"%s\" \"%s\"\n",
           k_hours[h->range], st->n, st->low, st->avg, st->high, st->in_range_pct, st->gmi_x10 / 10, st->gmi_x10 % 10,
           st->cv_x10 / 10, st->cv_x10 % 10, st->coverage_pct, st->longest_gap_min, st->zone_pct[0], st->zone_pct[1],
           st->zone_pct[2], st->zone_pct[3], st->zone_pct[4], hs_enough(st), hs_enough(st) && hs_little(st), h->sel,
           h->day_mode ? "day" : "live", (long)(h->day_mode ? h->day : 0),
           h->day_mode ? lv_label_get_text(h->day_label) : "",
           k_state[h->day_mode && h->day_state <= CYGM_DAY_FAILED ? h->day_state : 0],
           k_source[h->day_mode && h->day_source <= CYGM_DAY_SRC_CARD ? h->day_source : 0],
           h->day_mode && !lv_obj_has_flag(h->card_label, LV_OBJ_FLAG_HIDDEN),
           lv_obj_has_flag(h->nodata, LV_OBJ_FLAG_HIDDEN) ? "" : lv_label_get_text(h->nodata),
           h->day_mode && h->day_older, h->day_mode && h->day_newer, h->newest >= 0, (long long)h->window,
           lv_label_get_text(h->tile_val[T_LOW]), lv_label_get_text(h->tile_val[T_AVG]),
           lv_label_get_text(h->tile_val[T_HIGH]), lv_label_get_text(h->tile_val[T_RANGE]),
           lv_label_get_text(h->tile_val[T_GMI]), lv_label_get_text(h->tile_val[T_CV]),
           lv_label_get_text(h->tile_val[T_COUNT]), lv_label_get_text(h->tile_val[T_COVER]),
           lv_label_get_text(h->tile_val[T_GAP]));
}
