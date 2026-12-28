#include "ui_chart.h"

#include <stdio.h>
#include <string.h>
#include "cygm_settings.h"
#include "esp_heap_caps.h"
#include "ui_screens.h"
#include "ui_theme.h"

#define SLOT_S     300           /* history is bucketed into 5-minute slots */
#define MAX_SLOTS  (24 * 12 + 1)
/* The copy keeps the newest points, so it must hold the whole 24 h window at the densest spacing a provider
 * sends (one a minute: 1,441 readings) plus its gap points. */
#define HIST_POINTS 1600
#define Y_MIN      40
#define Y_MAX      400
#define YLAB_W     32
/* A card shorter than this has no room for the row of time labels under the plot (the dual-card
 * arrangement's half-height chart): the range label moves to its own column and the plot takes the
 * height. */
#define COMPACT_BELOW_H 64

static const int RANGE_H[] = {3, 6, 12, 24};
#define RANGE_N ((int)(sizeof(RANGE_H) / sizeof(RANGE_H[0])))

static lv_obj_t *s_card, *s_plot, *s_range_lbl, *s_ylab[2], *s_tlab[3];
static int s_range;                 /* index into RANGE_H; follows display.chart_range */
static bool s_range_read;
static uint32_t s_range_seq;        /* cygm_settings_seq() when the range was last read */
static int s_nslots;
static int s_points;
static int16_t s_slot[MAX_SLOTS];          /* mg/dL, 0 = no reading in that slot */
static cygm_point_t *s_hist;               /* HIST_POINTS in PSRAM, allocated once and kept */
static cygm_thresholds_t s_thr;
static lv_area_t s_plot_area;
static bool s_compact;              /* the range label has its own column (ui_chart_place()) */
static bool s_hidden;               /* ui_chart_set_hidden(): nothing drawn, nothing recomputed */

/* What the plot was last computed from; any difference triggers a recompute. */
static struct {
    bool valid;
    time_t reading_time;
    time_t bucket;
    int range;
    bool mmol;
    cygm_thresholds_t thr;
} s_key;

static lv_coord_t y_of(const lv_area_t *a, int v)
{
    if (v < Y_MIN) {
        v = Y_MIN;
    }
    if (v > Y_MAX) {
        v = Y_MAX;
    }
    const int h = lv_area_get_height(a) - 1;
    return (lv_coord_t)(a->y2 - (v - Y_MIN) * h / (Y_MAX - Y_MIN));
}

static lv_coord_t x_of(const lv_area_t *a, int i)
{
    const int w = lv_area_get_width(a) - 1;
    return (lv_coord_t)(a->x1 + (s_nslots > 1 ? i * w / (s_nslots - 1) : w));
}

static void hline(lv_draw_ctx_t *ctx, const lv_area_t *a, lv_coord_t y, uint32_t rgb, lv_opa_t opa)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(rgb);
    d.opa = opa;
    d.width = 1;
    d.dash_width = 4;
    d.dash_gap = 4;
    const lv_point_t p1 = {a->x1, y}, p2 = {a->x2, y};
    lv_draw_line(ctx, &d, &p1, &p2);
}

static void disc(lv_draw_ctx_t *ctx, lv_coord_t x, lv_coord_t y, int r, lv_color_t col)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = col;
    d.bg_opa = LV_OPA_COVER;
    d.radius = LV_RADIUS_CIRCLE;
    d.border_width = 0;
    const lv_area_t a = {(lv_coord_t)(x - r), (lv_coord_t)(y - r), (lv_coord_t)(x + r), (lv_coord_t)(y + r)};
    lv_draw_rect(ctx, &d, &a);
}

static void plot_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    if (!s_key.valid) {
        return;
    }

    /* Target band, then the low/high lines (blue, as the 240x320 chart) and the urgent ones. */
    lv_draw_rect_dsc_t band;
    lv_draw_rect_dsc_init(&band);
    band.bg_color = lv_color_hex(COLOR_GREEN);
    band.bg_opa = 30;
    band.border_width = 0;
    const lv_area_t ba = {a.x1, y_of(&a, s_thr.high), a.x2, y_of(&a, s_thr.low)};
    lv_draw_rect(ctx, &band, &ba);
    hline(ctx, &a, y_of(&a, s_thr.high), 0x6496DC, 140);
    hline(ctx, &a, y_of(&a, s_thr.low), 0x6496DC, 140);
    hline(ctx, &a, y_of(&a, s_thr.urgent_high), COLOR_RED, 110);
    hline(ctx, &a, y_of(&a, s_thr.urgent_low), COLOR_RED, 110);

    /* Faint verticals at the time labels. */
    lv_draw_line_dsc_t g;
    lv_draw_line_dsc_init(&g);
    g.color = lv_color_hex(CYGM_EDGE);
    g.opa = 90;
    g.width = 1;
    g.dash_width = 2;
    g.dash_gap = 4;
    for (int k = 1; k < 3; k++) {
        const lv_coord_t x = (lv_coord_t)(a.x1 + (lv_area_get_width(&a) - 1) * k / 3);
        const lv_point_t p1 = {x, a.y1}, p2 = {x, a.y2};
        lv_draw_line(ctx, &g, &p1, &p2);
    }

    /* The line: one segment per pair of neighbouring slots that both hold a reading, coloured by
     * zone. An empty slot breaks the line, so a gap is drawn as a gap. */
    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.width = 3;
    l.opa = LV_OPA_COVER;
    l.round_start = 1;
    l.round_end = 1;
    int last = -1;
    for (int i = 0; i < s_nslots; i++) {
        if (!s_slot[i]) {
            continue;
        }
        last = i;
        const bool prev = i > 0 && s_slot[i - 1];
        const bool next = i + 1 < s_nslots && s_slot[i + 1];
        if (next) {
            l.color = lv_color_hex(ui_zone_rgb((s_slot[i] + s_slot[i + 1]) / 2, &s_thr));
            const lv_point_t p1 = {x_of(&a, i), y_of(&a, s_slot[i])};
            const lv_point_t p2 = {x_of(&a, i + 1), y_of(&a, s_slot[i + 1])};
            lv_draw_line(ctx, &l, &p1, &p2);
        } else if (!prev) {
            disc(ctx, x_of(&a, i), y_of(&a, s_slot[i]), 2, lv_color_hex(ui_zone_rgb(s_slot[i], &s_thr)));
        }
    }
    if (last >= 0) {
        const lv_coord_t x = x_of(&a, last), y = y_of(&a, s_slot[last]);
        disc(ctx, x, y, 5, ui_card_color());
        disc(ctx, x, y, 4, lv_color_hex(ui_zone_rgb(s_slot[last], &s_thr)));
    }
}

static void card_click_cb(lv_event_t *e)
{
    (void)e;
    printf("UI chart tap: history at %dh\n", RANGE_H[s_range]);
    scr_history_open(RANGE_H[s_range]);
}

static void place_labels(void)
{
    /* From the geometry given at creation: the plot's coords are not laid out yet on the first
     * call. */
    const lv_area_t a = s_plot_area;
    char buf[16];
    const int v[2] = {s_thr.high, s_thr.low};
    const lv_coord_t h = lv_font_get_line_height(&lv_font_montserrat_12);
    lv_coord_t y[2];
    for (int i = 0; i < 2; i++) {
        ui_fmt_glucose(v[i], s_key.mmol, buf, sizeof(buf));
        ui_set_text(s_ylab[i], buf);
        y[i] = (lv_coord_t)(y_of(&a, v[i]) - h / 2);
    }
    /* The thresholds reach the whole 40-400 scale (High 390 under 400, Low 50 over 40), so the two labels keep
     * a line apart, stay under the range label that shares their column (it has a column of its own when
     * compact) and inside the plot's height, which ends near the screen's edge in the dual arrangement. */
    const lv_coord_t top = s_compact ? a.y1
                                     : (lv_coord_t)(lv_obj_get_style_y(s_range_lbl, 0) +
                                                    lv_font_get_line_height(&lv_font_montserrat_16));
    const lv_coord_t bottom = (lv_coord_t)(a.y2 + 1 - h);
    if (y[0] < top) y[0] = top;
    if (y[1] < y[0] + h) y[1] = (lv_coord_t)(y[0] + h);
    if (y[1] > bottom) {
        y[1] = bottom;
        if (y[0] > y[1] - h) y[0] = (lv_coord_t)(y[1] - h);
    }
    for (int i = 0; i < 2; i++) {
        lv_obj_set_y(s_ylab[i], y[i]);
    }
    const int hours = RANGE_H[s_range];
    snprintf(buf, sizeof(buf), "%dh", hours);
    ui_set_text(s_range_lbl, buf);
    snprintf(buf, sizeof(buf), "-%dh", hours * 2 / 3);
    ui_set_text(s_tlab[0], buf);
    snprintf(buf, sizeof(buf), "-%dh", hours / 3);
    ui_set_text(s_tlab[1], buf);
}

void ui_chart_place(int x, int y, int w, int h)
{
    if (!s_plot) {
        return;
    }
    const bool compact = h < COMPACT_BELOW_H;
    s_compact = compact;
    lv_obj_set_pos(s_card, x, y);
    lv_obj_set_size(s_card, w, h);

    const int ylab_x = compact ? x + 40 : x + 4;
    const int px = compact ? ylab_x + YLAB_W + 4 : x + YLAB_W + 8;
    const int py = compact ? y + 4 : y + 6;
    const int pw = w - (px - x) - 10, ph = compact ? h - 8 : h - 6 - 22;
    lv_obj_set_pos(s_plot, px, py);
    lv_obj_set_size(s_plot, pw, ph);
    s_plot_area = (lv_area_t){(lv_coord_t)px, (lv_coord_t)py, (lv_coord_t)(px + pw - 1), (lv_coord_t)(py + ph - 1)};

    lv_obj_set_pos(s_range_lbl, x + 8, compact ? y + (h - lv_font_get_line_height(&lv_font_montserrat_16)) / 2 : py - 2);
    for (int i = 0; i < 2; i++) {
        lv_obj_set_x(s_ylab[i], ylab_x);
    }
    const int ty = py + ph + 3;
    for (int i = 0; i < 3; i++) {
        const int cx = px + (pw - 1) * (i + 1) / 3;
        lv_obj_set_pos(s_tlab[i], i == 2 ? cx - 48 + 1 : cx - 24, ty);
        ui_set_hidden(s_tlab[i], compact || s_hidden);
    }
    s_key.valid = false;   /* the labels and the plot are recomputed for the new rectangle */
}

void ui_chart_set_hidden(bool hidden)
{
    if (!s_plot || hidden == s_hidden) {
        return;
    }
    s_hidden = hidden;
    lv_obj_t *const all[] = {s_card, s_plot, s_range_lbl, s_ylab[0], s_ylab[1]};
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        ui_set_hidden(all[i], hidden);
    }
    for (int i = 0; i < 3; i++) {
        ui_set_hidden(s_tlab[i], hidden || s_compact);
    }
    s_key.valid = false;   /* updates were skipped while hidden */
}

void ui_chart_create(lv_obj_t *scr, int x, int y, int w, int h)
{
    if (!s_hist) {
        s_hist = heap_caps_malloc(HIST_POINTS * sizeof(cygm_point_t), MALLOC_CAP_SPIRAM);
        if (!s_hist) {
            printf("UI chart: no PSRAM for the history copy, the chart stays empty\n");
        }
    }
    s_card = ui_plain(scr);
    ui_glass_card(s_card);
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_card, card_click_cb, LV_EVENT_CLICKED, NULL);

    s_plot = ui_plain(scr);
    lv_obj_add_event_cb(s_plot, plot_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    s_range_lbl = ui_label(scr, &lv_font_montserrat_16, COLOR_ACCENT_LIGHT, "3h");
    for (int i = 0; i < 2; i++) {
        s_ylab[i] = ui_label(scr, &lv_font_montserrat_12, COLOR_TEXT_GRAY, "");
        lv_obj_set_width(s_ylab[i], YLAB_W);
        lv_obj_set_style_text_align(s_ylab[i], LV_TEXT_ALIGN_RIGHT, 0);
    }
    static const lv_text_align_t al[3] = {LV_TEXT_ALIGN_CENTER, LV_TEXT_ALIGN_CENTER, LV_TEXT_ALIGN_RIGHT};
    for (int i = 0; i < 3; i++) {
        s_tlab[i] = ui_label(scr, &lv_font_montserrat_12, COLOR_TEXT_GRAY, i == 2 ? "now" : "");
        lv_obj_set_width(s_tlab[i], 48);
        lv_obj_set_style_text_align(s_tlab[i], al[i], 0);
    }
    ui_chart_place(x, y, w, h);
}

void ui_chart_forget(void)
{
    s_card = s_plot = s_range_lbl = NULL;
    s_ylab[0] = s_ylab[1] = NULL;
    s_tlab[0] = s_tlab[1] = s_tlab[2] = NULL;
    s_key.valid = false;
    s_hidden = false;
}

/* The range is the setting display.chart_range; it is read again only when a setting moved. */
static void follow_setting(void)
{
    const uint32_t seq = cygm_settings_seq();
    if (s_range_read && seq == s_range_seq) {
        return;
    }
    int32_t v;
    if (cygm_setting_get_i(CYGM_SETTING_DISPLAY_CHART_RANGE, &v)) {
        s_range_read = true;
        s_range_seq = seq;
        if (v >= 0 && v < RANGE_N) {
            s_range = (int)v;
        }
    }
}

bool ui_chart_update(const cygm_snapshot_t *s, bool force)
{
    if (!s_plot || s_hidden) {
        return false;
    }
    follow_setting();
    const time_t right = s->time_valid ? s->now : s->reading_time;
    const time_t bucket = right / SLOT_S;
    if (!force && s_key.valid && s_key.reading_time == s->reading_time && s_key.bucket == bucket &&
        s_key.range == s_range && s_key.mmol == s->mmol && !memcmp(&s_key.thr, &s->thresholds, sizeof(s_thr))) {
        return false;
    }
    s_key.valid = true;
    s_key.reading_time = s->reading_time;
    s_key.bucket = bucket;
    s_key.range = s_range;
    s_key.mmol = s->mmol;
    s_key.thr = s->thresholds;
    s_thr = s->thresholds;

    const uint32_t window = (uint32_t)RANGE_H[s_range] * 3600u;
    s_nslots = (int)(window / SLOT_S) + 1;
    memset(s_slot, 0, sizeof(s_slot));
    s_points = 0;
    if (right > 0 && s_hist) {
        const size_t n = cygm_history_copy(s_hist, HIST_POINTS, window);
        const time_t start = right - (time_t)window;
        for (size_t k = 0; k < n; k++) {
            if (s_hist[k].mgdl <= 0 || s_hist[k].t < start - SLOT_S / 2) {
                continue;
            }
            int i = (int)((s_hist[k].t - start + SLOT_S / 2) / SLOT_S);
            if (i >= s_nslots) {
                i = s_nslots - 1;
            }
            if (!s_slot[i]) {
                s_points++;
            }
            s_slot[i] = s_hist[k].mgdl;
        }
    }
    place_labels();
    lv_obj_invalidate(s_plot);
    return true;
}

int ui_chart_hours(void)
{
    return RANGE_H[s_range];
}

void ui_chart_set_range(int index)
{
    if (index < 0 || index >= RANGE_N) {
        return;
    }
    s_range = index;   /* drawn at once; the stored value follows within a second */
    const cygm_set_err_t err = cygm_setting_set_i(CYGM_SETTING_DISPLAY_CHART_RANGE, index);
    if (err != CYGM_SET_OK) {
        printf("UI chart range %dh not stored: err %d\n", RANGE_H[index], (int)err);
    }
}

lv_obj_t *ui_chart_card(void)
{
    return s_card;
}

void ui_chart_counts(int *points, int *slots)
{
    *points = s_points;
    *slots = s_nslots;
}
