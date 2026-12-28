#include "ui_alarm.h"

#include <stdio.h>
#include <string.h>

#include "backlight_policy.h"
#include "board_config.h"
#include "button.h"
#include "cygm_fonts.h"
#include "cygm_settings.h"
#include "esp_timer.h"
#include "ui.h"
#include "ui_alarm_text.h"
#include "ui_theme.h"

#define STR_(x) #x
#define STR(x) STR_(x)

#define POLL_MS        250
#define FLASH_MS       520        /* 2 Hz or slower: LVGL's tick moves in 2 ms steps here, so a 500 ms
                                      * timer was measured at 498-504 ms; 520 keeps every toggle >= 500 */
#define HOLD_MS        1500
#define ACT_GRACE_US   (3000 * 1000)   /* after SNOOZE or a hold, until the model reports it */
#define HIDE_AFTER_S   (15 * 60)  /* the home screen's rule: past this the number is "---" */
#define FLASH_LOG_N    4          /* toggles logged after each show, for the period from the log */

/* Geometry, from the display size. */
#define EDGE           8          /* the flashing border */
#define GAP            4          /* between the two targets; taps there land on the card */
#define TGT_X          EDGE
#define TGT_W          (UI_W - 2 * EDGE)
#define TOP_Y          EDGE
#define TOP_H          (UI_H / 2 - GAP / 2 - EDGE)
#define BOT_Y          (UI_H / 2 + GAP / 2)
#define BOT_H          (UI_H - EDGE - BOT_Y)
#define TGT_BORDER     2
#define INNER_W        (TGT_W - 2 * TGT_BORDER)
#define INNER_H_TOP    (TOP_H - 2 * TGT_BORDER)
#define INNER_H_BOT    (BOT_H - 2 * TGT_BORDER)
#define PAD            12
#define SHAPE_SZ       36
#define WORD_Y         4
#define WORD_X         (PAD + SHAPE_SZ + 10)
#define MARK_Y         (WORD_Y + 2)  /* the right column: TEST, then "Alarm sound fault" */
#define BTN_W          116
#define BTN_H          94
#define BTN_X          (INNER_W - PAD - BTN_W)
#define BTN_Y          (INNER_H_TOP - 8 - BTN_H)
#define NUM_LS         (-5)
#define NUM_LS_TIGHT   (-7)
#define BAR_H          48
#define BAR_W          (INNER_W - 2 * PAD)
#define BAR_Y          (INNER_H_BOT - 6 - BAR_H)

_Static_assert(TOP_H >= 100 && BOT_H >= 100, "alarm actions need 100 px targets");

static struct {
    lv_obj_t *root;                    /* lv_layer_top() child, opaque, absorbs every stray tap */
    lv_obj_t *edge[4];
    lv_obj_t *top;                     /* SNOOZE */
    lv_obj_t *shape, *word, *num, *unit, *btn, *btn_word, *btn_len, *test, *fault;
    lv_obj_t *bot;                     /* the hold */
    lv_obj_t *sentence, *bar, *fill, *hold_txt, *count;
} A;

static lv_timer_t *s_poll, *s_flash;
static bool s_have;
static uint32_t s_seq;
static cygm_snapshot_t s_cur;          /* as last presented */
static bool s_shown;
static int64_t s_shown_us;
static bool s_flash_on;
static uint32_t s_tier_rgb = COLOR_RED;
static ui_alarm_shape_t s_shape = UI_ALARM_SHAPE_NONE;

static struct {
    uint32_t toggles;
    int64_t last_us;
    int64_t min_us, max_us;
} F;

static bool s_holding;
static int64_t s_hold_t0;
static cygm_alarm_kind_t s_hold_kind;   /* the alarm the hold began on */
static int64_t s_acted_us;
static cygm_alarm_kind_t s_acted_kind;
static char s_sentence[160];

typedef struct {
    bool on;
    cygm_alarm_kind_t kind, test_of;
    int mgdl;
    cygm_trend_t trend;
    int age_s;
    int64_t t0_us;
    uint32_t faults;
} forced_t;

static forced_t O;                     /* ui_alarm_force(): an alarm the model is not raising */

/* ---- settings the takeover shows ---- */

static int setting_or(cygm_setting_id_t id, int fallback)
{
    int32_t v;
    return cygm_setting_get_i(id, &v) ? (int)v : fallback;
}

uint32_t ui_alarm_snooze_s(const cygm_snapshot_t *s)
{
    const int cfg = setting_or(CYGM_SETTING_ALARM_SNOOZE_MIN, UI_ALARM_SNOOZE_DEFAULT_MIN);
    return (uint32_t)ui_alarm_snooze_min(ui_alarm_presented(s->alarm_kind, s->alarm_test_of), cfg) * 60u;
}

static uint32_t tier_rgb(ui_alarm_tier_t t)
{
    switch (t) {
    case UI_ALARM_TIER_URGENT: return COLOR_RED;
    case UI_ALARM_TIER_LOW: return COLOR_YELLOW;
    default: return COLOR_ORANGE;
    }
}

/* ---- presses ---- */

/* A finger already down (on the screen beneath when the card appears, or on the card when it
 * goes) must not click anything when it lifts. */
static void swallow_presses(void)
{
    for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER && in->proc.state == LV_INDEV_STATE_PRESSED) {
            lv_indev_wait_release(in);
        }
    }
}

static void set_fill(int64_t held_us)
{
    lv_coord_t w = 0;
    char count[16];
    if (held_us > 0) {
        const int64_t ms = held_us / 1000 > HOLD_MS ? HOLD_MS : held_us / 1000;
        w = (lv_coord_t)(ms * (BAR_W - 2 * TGT_BORDER) / HOLD_MS);
        const int left = (int)((HOLD_MS - ms + 99) / 100);
        snprintf(count, sizeof count, "%d.%d s", left / 10, left % 10);
    } else {
        snprintf(count, sizeof count, "%d.%d s", HOLD_MS / 1000, (HOLD_MS % 1000) / 100);
    }
    if (lv_obj_get_style_width(A.fill, 0) != w) {
        lv_obj_set_width(A.fill, w);
    }
    ui_set_text(A.count, count);
}

/* ---- show, hide, present ---- */

static void set_edges(uint32_t rgb)
{
    for (int i = 0; i < 4; i++) {
        ui_set_bg(A.edge[i], rgb, LV_OPA_COVER);
    }
}

static void shape_draw_cb(lv_event_t *e)
{
    if (s_shape != UI_ALARM_SHAPE_DOWN && s_shape != UI_ALARM_SHAPE_UP) {
        return;
    }
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);
    const lv_coord_t cx = (lv_coord_t)((a.x1 + a.x2) / 2);
    lv_point_t tri[3];
    if (s_shape == UI_ALARM_SHAPE_UP) {
        tri[0] = (lv_point_t){cx, a.y1};
        tri[1] = (lv_point_t){a.x2, a.y2};
        tri[2] = (lv_point_t){a.x1, a.y2};
    } else {
        tri[0] = (lv_point_t){a.x1, a.y1};
        tri[1] = (lv_point_t){a.x2, a.y1};
        tri[2] = (lv_point_t){cx, a.y2};
    }
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = lv_color_hex(s_tier_rgb);
    r.bg_opa = LV_OPA_COVER;
    r.border_width = 0;
    r.shadow_width = 0;
    lv_draw_polygon(lv_event_get_draw_ctx(e), &r, tri, 3);
}

static void set_shape(ui_alarm_shape_t shape, uint32_t rgb)
{
    const lv_coord_t bw = shape == UI_ALARM_SHAPE_SQUARE ? 5 : 0;
    const lv_color_t c = lv_color_hex(rgb);
    if (lv_obj_get_style_border_width(A.shape, 0) != bw) {
        lv_obj_set_style_border_width(A.shape, bw, 0);
    }
    if (lv_obj_get_style_border_color(A.shape, 0).full != c.full) {
        lv_obj_set_style_border_color(A.shape, c, 0);
    }
    if (shape != s_shape) {
        s_shape = shape;
        lv_obj_invalidate(A.shape);
    }
}

static lv_coord_t text_w(const char *t, const lv_font_t *f, lv_coord_t ls)
{
    return lv_txt_get_width(t, (uint32_t)strlen(t), f, ls, LV_TEXT_FLAG_NONE);
}

static void set_pos(lv_obj_t *o, lv_coord_t x, lv_coord_t y)
{
    if (lv_obj_get_style_x(o, 0) != x || lv_obj_get_style_y(o, 0) != y) {
        lv_obj_set_pos(o, x, y);
    }
}

/* The numeral at the left, the unit on its baseline, clear of the SNOOZE button: the tighter
 * spacing, then a 16 px unit, for "20.4 mmol/L" (tests/audio/check_alarm_layout.py proves every
 * value from 39 to 401 mg/dL fits in both units). */
static void place_value(const char *num, const char *unit)
{
    const lv_font_t *nf = &font_glucose_120, *uf = &lv_font_montserrat_20;
    const lv_coord_t right = BTN_X - 8;
    lv_coord_t ls = NUM_LS;
    lv_coord_t nw = text_w(num, nf, ls);
    lv_coord_t uw = text_w(unit, uf, 0);
    if (PAD + nw + 8 + uw > right) {
        ls = NUM_LS_TIGHT;
        nw = text_w(num, nf, ls);
    }
    if (PAD + nw + 8 + uw > right) {
        uf = &lv_font_montserrat_16;
        uw = text_w(unit, uf, 0);
    }
    if (lv_obj_get_style_text_letter_space(A.num, 0) != ls) {
        lv_obj_set_style_text_letter_space(A.num, ls, 0);
    }
    if (lv_obj_get_style_text_font(A.unit, 0) != uf) {
        lv_obj_set_style_text_font(A.unit, uf, 0);
    }
    ui_set_text(A.num, num);
    ui_set_text(A.unit, unit);
    const lv_coord_t num_y = INNER_H_TOP - 6 - nf->line_height;
    const lv_coord_t base = num_y + nf->line_height - nf->base_line;
    set_pos(A.unit, PAD + nw + 8, base - (uf->line_height - uf->base_line));
    set_pos(A.num, PAD, num_y);
}

/* The right column's markers stacked from the top, then the state word in the room left of them
 * and of SNOOZE: 40 px when it fits, 28 px for the two-word states that would not, centred on the
 * shape either way. */
static void place_word(const char *word)
{
    lv_obj_t *const marks[] = {A.test, A.fault};
    lv_coord_t widest = 0, y = MARK_Y;
    for (size_t i = 0; i < sizeof marks / sizeof marks[0]; i++) {
        if (lv_obj_has_flag(marks[i], LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        const lv_coord_t w = text_w(lv_label_get_text(marks[i]), &lv_font_montserrat_16, 0);
        set_pos(marks[i], INNER_W - PAD - w, y);
        y += lv_font_montserrat_16.line_height;
        widest = w > widest ? w : widest;
    }
    lv_coord_t right = BTN_X - 8;
    if (widest && INNER_W - PAD - widest - 8 < right) {
        right = INNER_W - PAD - widest - 8;
    }
    const lv_font_t *f = WORD_X + text_w(word, &lv_font_montserrat_40, 0) <= right ? &lv_font_montserrat_40
                                                                                     : &lv_font_montserrat_28;
    if (lv_obj_get_style_text_font(A.word, 0) != f) {
        lv_obj_set_style_text_font(A.word, f, 0);
    }
    ui_set_text(A.word, word);
    const lv_coord_t centre = WORD_Y + lv_font_montserrat_40.line_height / 2;
    set_pos(A.word, WORD_X, centre - f->line_height / 2);
}

static void present(const cygm_snapshot_t *s)
{
    const cygm_alarm_kind_t kind = s->alarm_kind;
    const cygm_alarm_kind_t as = ui_alarm_presented(kind, s->alarm_test_of);
    s_tier_rgb = tier_rgb(ui_alarm_tier(kind, s->alarm_test_of, s->mgdl, &s->thresholds));

    char val[8], valunit[24];
    ui_fmt_glucose(s->mgdl, s->mmol, val, sizeof val);
    const char *unit = s->mmol ? "mmol/L" : "mg/dL";
    snprintf(valunit, sizeof valunit, "%s %s", val, unit);
    const bool hidden = as == CYGM_ALARM_DATA_GAP || !s->have_reading || s->age_s > HIDE_AFTER_S;
    const bool old = s->age_s >= s->stale_after_s;
    uint32_t num_rgb = COLOR_TEXT_DIM;
    if (!hidden && !old) {
        num_rgb = ui_zone_rgb(s->mgdl, &s->thresholds);
        num_rgb = num_rgb == COLOR_GREEN ? COLOR_TEXT_WHITE : num_rgb;
    }
    place_value(hidden ? "---" : val, unit);
    ui_set_text_color(A.num, num_rgb);

    ui_set_hidden(A.test, kind != CYGM_ALARM_TEST);
    ui_set_hidden(A.fault, s->speaker_ok && !(s->faults & CYGM_FAULT_SPEAKER));
    place_word(ui_alarm_state_word(kind, s->alarm_test_of));
    ui_set_text_color(A.word, s_tier_rgb);
    set_shape(ui_alarm_shape(kind, s->alarm_test_of, s->mgdl, &s->thresholds), s_tier_rgb);

    char len[16];
    snprintf(len, sizeof len, "%d min", (int)(ui_alarm_snooze_s(s) / 60));
    ui_set_text(A.btn_len, len);

    char ul[8], ulunit[24];
    ui_fmt_glucose(s->thresholds.urgent_low, s->mmol, ul, sizeof ul);
    snprintf(ulunit, sizeof ulunit, "%s %s", ul, unit);
    const ui_alarm_text_in_t in = {
        .kind = kind, .test_of = s->alarm_test_of, .value = valunit,
        .urgent_low = s->thresholds.urgent_low > 0 ? ulunit : NULL, .have_reading = s->have_reading,
        .ever_reading = s->mgdl > 0, .trend = s->trend, .age_s = s->age_s, .faults = s->faults, .state = s->state,
        .wifi_connected = s->wifi_connected,
        .predict_min = setting_or(CYGM_SETTING_ALARM_PREDICT_HORIZON, UI_ALARM_PREDICT_DEFAULT_MIN),
    };
    ui_alarm_sentence(&in, s_sentence, sizeof s_sentence);
    ui_set_text(A.sentence, s_sentence);
    ui_set_text(A.hold_txt, ui_alarm_hold_label(as));
    set_edges(s_flash_on ? s_tier_rgb : COLOR_BG);
}

static void act_done(const char *what, bool forced)
{
    printf("ALARMUI %s: %s%s\n", what, ui_alarm_kind_name(s_cur.alarm_kind),
           forced ? " (forced alarm: nothing sent to the model)" : "");
    s_acted_us = esp_timer_get_time();
    s_acted_kind = s_cur.alarm_kind;
    O.on = false;
}

static void hide(const char *why);

static void go_home(void)
{
    hide("action");
    if (ui_alarm_returns_home(s_acted_kind) && !ui_home_active()) {
        ui_show_home();
    }
}

static void snooze_cb(lv_event_t *e)
{
    (void)e;
    if (!s_shown) {
        return;
    }
    const bool forced = O.on;
    const uint32_t secs = ui_alarm_snooze_s(&s_cur);
    if (!forced) {
        cygm_alarm_snooze(secs);
    }
    char what[32];
    snprintf(what, sizeof what, "snooze %u min", (unsigned)(secs / 60));
    act_done(what, forced);
    go_home();
}

static void hold_complete(lv_indev_t *indev)
{
    s_holding = false;
    if (indev) {
        lv_indev_wait_release(indev);
    }
    const bool forced = O.on;
    if (!forced) {
        cygm_alarm_ack();
    }
    act_done(ui_alarm_is_urgent_low(ui_alarm_presented(s_cur.alarm_kind, s_cur.alarm_test_of))
                 ? "hold complete, ack (the engine pauses it " STR(UI_ALARM_PAUSE_MIN) " min)"
                 : "hold complete, ack",
             forced);
    go_home();
}

static void hold_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    if (!s_shown) {
        return;
    }
    if (code == LV_EVENT_PRESSED) {
        s_holding = true;
        s_hold_t0 = esp_timer_get_time();
        s_hold_kind = s_cur.alarm_kind;
        set_fill(1);
    } else if (code == LV_EVENT_PRESSING && s_holding) {
        const int64_t held = esp_timer_get_time() - s_hold_t0;
        if (s_cur.alarm_kind != s_hold_kind) {
            /* A new alarm replaced the one the finger agreed to dismiss: start again. */
            s_holding = false;
            set_fill(0);
        } else if (held >= (int64_t)HOLD_MS * 1000) {
            hold_complete(lv_event_get_indev(e));
        } else {
            set_fill(held > 0 ? held : 1);
        }
    } else if ((code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) && s_holding) {
        /* Let go early, or the finger left the indev: abandoned, never completed. */
        s_holding = false;
        set_fill(0);
    }
}

static lv_obj_t *target(lv_coord_t y, lv_coord_t h)
{
    lv_obj_t *o = ui_plain(A.root);
    lv_obj_set_pos(o, TGT_X, y);
    lv_obj_set_size(o, TGT_W, h);
    lv_obj_set_style_border_width(o, TGT_BORDER, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(CYGM_EDGE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, 12, 0);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static void build(void)
{
    A.root = ui_plain(lv_layer_top());
    lv_obj_set_pos(A.root, 0, 0);
    lv_obj_set_size(A.root, UI_W, UI_H);
    lv_obj_set_style_bg_color(A.root, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(A.root, LV_OPA_COVER, 0);
    lv_obj_add_flag(A.root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);

    /* Four strips, so a toggle repaints 8 px bands, not the card. */
    static const struct { lv_coord_t x, y, w, h; } e[4] = {
        {0, 0, UI_W, EDGE}, {0, UI_H - EDGE, UI_W, EDGE}, {0, EDGE, EDGE, UI_H - 2 * EDGE},
        {UI_W - EDGE, EDGE, EDGE, UI_H - 2 * EDGE},
    };
    for (int i = 0; i < 4; i++) {
        A.edge[i] = ui_plain(A.root);
        lv_obj_set_pos(A.edge[i], e[i].x, e[i].y);
        lv_obj_set_size(A.edge[i], e[i].w, e[i].h);
        lv_obj_set_style_bg_opa(A.edge[i], LV_OPA_COVER, 0);
    }

    A.top = target(TOP_Y, TOP_H);
    lv_obj_add_event_cb(A.top, snooze_cb, LV_EVENT_CLICKED, NULL);
    A.shape = ui_plain(A.top);
    lv_obj_set_size(A.shape, SHAPE_SZ, SHAPE_SZ);
    lv_obj_set_style_border_opa(A.shape, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(A.shape, shape_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    A.word = ui_label(A.top, &lv_font_montserrat_40, COLOR_RED, "");
    lv_obj_set_pos(A.word, WORD_X, WORD_Y);
    lv_obj_set_pos(A.shape, PAD, WORD_Y + (lv_font_montserrat_40.line_height - SHAPE_SZ) / 2);
    A.num = ui_label(A.top, &font_glucose_120, COLOR_TEXT_WHITE, "---");
    A.unit = ui_label(A.top, &lv_font_montserrat_20, COLOR_TEXT_GRAY, "mg/dL");
    A.test = ui_label(A.top, &lv_font_montserrat_16, COLOR_ACCENT_LIGHT, "TEST");
    A.fault = ui_label(A.top, &lv_font_montserrat_16, COLOR_RED, "Alarm sound fault");
    A.btn = ui_plain(A.top);
    lv_obj_set_pos(A.btn, BTN_X, BTN_Y);
    lv_obj_set_size(A.btn, BTN_W, BTN_H);
    lv_obj_set_style_bg_color(A.btn, lv_color_hex(CYGM_BTN_BG), 0);
    lv_obj_set_style_bg_opa(A.btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(A.btn, lv_color_hex(CYGM_EDGE), 0);
    lv_obj_set_style_border_width(A.btn, 2, 0);
    lv_obj_set_style_radius(A.btn, 12, 0);
    A.btn_word = ui_label(A.btn, &lv_font_montserrat_28, COLOR_TEXT_WHITE, "Snooze");
    lv_obj_align(A.btn_word, LV_ALIGN_TOP_MID, 0, 12);
    A.btn_len = ui_label(A.btn, &lv_font_montserrat_28, COLOR_TEXT_WHITE, "30 min");
    lv_obj_align(A.btn_len, LV_ALIGN_BOTTOM_MID, 0, -12);

    A.bot = target(BOT_Y, BOT_H);
    lv_obj_add_flag(A.bot, LV_OBJ_FLAG_PRESS_LOCK);   /* a drifting finger keeps holding */
    lv_obj_add_event_cb(A.bot, hold_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(A.bot, hold_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(A.bot, hold_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(A.bot, hold_cb, LV_EVENT_PRESS_LOST, NULL);
    A.sentence = ui_label(A.bot, &lv_font_montserrat_24, COLOR_TEXT_WHITE, "");
    lv_label_set_long_mode(A.sentence, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(A.sentence, INNER_W - 2 * PAD);
    lv_obj_set_pos(A.sentence, PAD, 4);
    A.bar = ui_plain(A.bot);
    lv_obj_set_pos(A.bar, PAD, BAR_Y);
    lv_obj_set_size(A.bar, BAR_W, BAR_H);
    lv_obj_set_style_bg_color(A.bar, lv_color_hex(CYGM_PANEL_BG), 0);
    lv_obj_set_style_bg_opa(A.bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(A.bar, lv_color_hex(CYGM_EDGE), 0);
    lv_obj_set_style_border_width(A.bar, TGT_BORDER, 0);
    lv_obj_set_style_radius(A.bar, 10, 0);
    A.fill = ui_plain(A.bar);
    lv_obj_set_pos(A.fill, 0, 0);
    lv_obj_set_size(A.fill, 0, BAR_H - 2 * TGT_BORDER);
    lv_obj_set_style_bg_color(A.fill, lv_color_hex(CYGM_EDGE), 0);
    lv_obj_set_style_bg_opa(A.fill, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(A.fill, 8, 0);
    A.hold_txt = ui_label(A.bar, &lv_font_montserrat_28, COLOR_TEXT_WHITE, "Hold to dismiss");
    lv_obj_align(A.hold_txt, LV_ALIGN_CENTER, -24, 0);
    A.count = ui_label(A.bar, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "");   /* white: it sits on the fill */
    lv_obj_align(A.count, LV_ALIGN_RIGHT_MID, -PAD, 0);
    set_fill(0);
}

static void show(const cygm_snapshot_t *s)
{
    if (!A.root) {
        build();
    }
    s_shown = true;
    s_shown_us = esp_timer_get_time();
    s_flash_on = true;
    s_holding = false;
    memset(&F, 0, sizeof F);
    F.min_us = INT64_MAX;
    set_fill(0);
    present(s);
    lv_obj_move_foreground(A.root);
    ui_set_hidden(A.root, false);
    swallow_presses();
    lv_timer_reset(s_flash);
    lv_timer_resume(s_flash);
    backlight_policy_takeover(true);
    printf("ALARMUI up kind=%s(%d)%s: \"%s\"\n", ui_alarm_kind_name(s->alarm_kind), (int)s->alarm_kind,
           O.on ? " forced" : "", s_sentence);
}

static void hide(const char *why)
{
    if (!s_shown) {
        return;
    }
    s_shown = false;
    s_holding = false;
    ui_set_hidden(A.root, true);
    swallow_presses();
    lv_timer_pause(s_flash);
    backlight_policy_takeover(false);
    printf("ALARMUI down (%s) flash toggles=%lu period_min_ms=%ld period_max_ms=%ld\n", why,
           (unsigned long)F.toggles, F.toggles > 1 ? (long)(F.min_us / 1000) : 0L,
           F.toggles > 1 ? (long)(F.max_us / 1000) : 0L);
}

static void flash_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_shown) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (F.last_us) {
        const int64_t d = now - F.last_us;
        F.min_us = d < F.min_us ? d : F.min_us;
        F.max_us = d > F.max_us ? d : F.max_us;
    }
    F.last_us = now;
    F.toggles++;
    s_flash_on = !s_flash_on;
    set_edges(s_flash_on ? s_tier_rgb : COLOR_BG);
    if (F.toggles <= FLASH_LOG_N) {
        printf("ALARMUI flash %s t=%ld ms\n", s_flash_on ? "on" : "off", (long)((now - s_shown_us) / 1000));
    }
}

static void apply_override(cygm_snapshot_t *s)
{
    if (!O.on) {
        return;
    }
    s->alarm_active = true;
    s->alarm_snoozed = false;
    s->snooze_left_s = 0;
    s->alarm_kind = O.kind;
    s->alarm_test_of = O.test_of;
    s->mgdl = O.mgdl;
    s->have_reading = O.mgdl > 0;
    s->trend = O.trend;
    s->age_s = O.age_s + (int)((esp_timer_get_time() - O.t0_us) / 1000000);
    s->faults = O.faults;
}

static void poll_cb(lv_timer_t *t)
{
    (void)t;
    const uint32_t seq = cygm_snapshot_seq();
    if (!s_shown && !O.on && !s_acted_us && s_have && seq == s_seq) {
        return;
    }
    cygm_snapshot_t s;
    if (!cygm_get_snapshot(&s)) {
        return;   /* keep what is shown; the next tick retries */
    }
    s_seq = seq;
    s_have = true;
    apply_override(&s);
    /* alarm_active alone: every snooze path already clears it, and an urgent low that breaks
     * through a live snooze sounds with alarm_snoozed still true. */
    bool want = s.alarm_active;
    if (s_acted_us) {
        /* The command posts and the model answers on its next tick: until it does, or for 3 s,
         * the same alarm stays down rather than flash back up. */
        if (!want || s.alarm_kind != s_acted_kind || esp_timer_get_time() - s_acted_us >= ACT_GRACE_US) {
            s_acted_us = 0;
        } else {
            want = false;
        }
    }
    s_cur = s;
    if (want && !s_shown) {
        show(&s);
    } else if (!want && s_shown) {
        hide(s.alarm_snoozed ? "snoozed or paused" : "cleared");
    } else if (s_shown) {
        present(&s);
    }
}

void ui_alarm_start(void)
{
    if (s_poll) {
        return;
    }
    s_poll = lv_timer_create(poll_cb, POLL_MS, NULL);
    s_flash = lv_timer_create(flash_cb, FLASH_MS, NULL);
    lv_timer_pause(s_flash);
    button_start();
}

/* ---- console ---- */

bool ui_alarm_ready(void)
{
    return s_poll != NULL;
}

void ui_alarm_force(cygm_alarm_kind_t kind, cygm_alarm_kind_t test_of, int mgdl, cygm_trend_t trend, int age_s,
                    uint32_t faults)
{
    O = (forced_t){
        .on = true, .kind = kind, .test_of = test_of, .mgdl = mgdl, .trend = trend, .age_s = age_s,
        .t0_us = esp_timer_get_time(), .faults = faults,
    };
    s_acted_us = 0;
    if (s_shown) {
        hide("forced alarm replaces it");
    }
    poll_cb(NULL);
}

void ui_alarm_force_off(void)
{
    O.on = false;
    poll_cb(NULL);
}

void ui_alarm_print(void)
{
    static const char *const shapes[] = {"none", "down-triangle", "up-triangle", "hollow-square"};
    if (!A.root) {
        printf("ALARMUI shown=0 built=0 (nothing has raised the takeover yet)\n");
        return;
    }
    printf("ALARMUI shown=%d forced=%d kind=%s(%d) test_of=%d word=\"%s\" shape=%s tier_rgb=%06lX num=\"%s\" "
           "unit=\"%s\" snooze=\"%s %s\" hold=\"%s\" fault=%d holding=%d flash_toggles=%lu period_min_ms=%ld "
           "period_max_ms=%ld\n",
           s_shown, O.on, ui_alarm_kind_name(s_cur.alarm_kind), (int)s_cur.alarm_kind, (int)s_cur.alarm_test_of,
           lv_label_get_text(A.word), shapes[s_shape], (unsigned long)s_tier_rgb, lv_label_get_text(A.num),
           lv_label_get_text(A.unit), lv_label_get_text(A.btn_word), lv_label_get_text(A.btn_len),
           lv_label_get_text(A.hold_txt), !lv_obj_has_flag(A.fault, LV_OBJ_FLAG_HIDDEN), s_holding,
           (unsigned long)F.toggles, F.toggles > 1 ? (long)(F.min_us / 1000) : 0L,
           F.toggles > 1 ? (long)(F.max_us / 1000) : 0L);
    printf("ALARMUI sentence=\"%s\"\n", s_sentence);
}

static void print_hit(const char *name, lv_obj_t *o)
{
    lv_area_t a;
    lv_obj_get_click_area(o, &a);
    const lv_point_t pts[5] = {
        {(lv_coord_t)((a.x1 + a.x2) / 2), (lv_coord_t)((a.y1 + a.y2) / 2)},
        {(lv_coord_t)(a.x1 + 2), (lv_coord_t)(a.y1 + 2)}, {(lv_coord_t)(a.x2 - 2), (lv_coord_t)(a.y1 + 2)},
        {(lv_coord_t)(a.x1 + 2), (lv_coord_t)(a.y2 - 2)}, {(lv_coord_t)(a.x2 - 2), (lv_coord_t)(a.y2 - 2)},
    };
    int self = 0;
    for (int i = 0; i < 5; i++) {
        lv_point_t p = pts[i];
        self += lv_indev_search_obj(lv_layer_top(), &p) == o;
    }
    printf("UIHIT %s x=%d y=%d w=%d h=%d clickable=%d probes_on_target=%d/5\n", name, a.x1, a.y1,
           lv_area_get_width(&a), lv_area_get_height(&a), lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE) ? 1 : 0, self);
}

void ui_alarm_print_hits(void)
{
    if (!s_shown) {
        printf("UIHIT alarm takeover hidden (raise one with alarmui show)\n");
        return;
    }
    print_hit("alarm_snooze", A.top);
    print_hit("alarm_hold", A.bot);
    /* Anything between and around them must land on the card, never on the screen beneath. */
    static const lv_point_t gaps[] = {{UI_W / 2, UI_H / 2}, {2, 2}, {UI_W - 3, UI_H - 3}, {UI_W / 2, 3}};
    int caught = 0;
    for (size_t i = 0; i < sizeof gaps / sizeof gaps[0]; i++) {
        lv_point_t p = gaps[i];
        caught += lv_indev_search_obj(lv_layer_top(), &p) == A.root;
    }
    printf("UIHIT alarm_card x=0 y=0 w=%d h=%d gaps_on_card=%d/%d\n", UI_W, UI_H, caught,
           (int)(sizeof gaps / sizeof gaps[0]));
}

bool ui_alarm_tap(const char *what)
{
    if (!s_shown) {
        return false;
    }
    if (!strcmp(what, "snooze")) {
        lv_event_send(A.top, LV_EVENT_CLICKED, NULL);
        return true;
    }
    if (!strcmp(what, "hold")) {
        hold_complete(NULL);
        return true;
    }
    return false;
}
