/*
 * The tier editor (ALARM_SETTINGS_PLAN.md section 3): one stepper page for Urgent low, Low, High and
 * Urgent high, built on kit_stepper_open(). The threshold moves with large keys and is stored only on
 * Save; its bounds come from the neighbouring tiers (they cannot cross, principle 6) and a press at a
 * bound says why. The header carries the on/off switch, or "Always on" for the urgent low; turning a
 * tier off asks once ("Turn off" / "Keep on"). Below the first screen: How it alerts, Tone, Volume and
 * Test this alarm. Switches and chips apply at once with a toast; the engine keeps the old threshold
 * until Save.
 */
#include <stdio.h>
#include <string.h>

#include "board_config.h"
#include "scr_alarm_ui.h"

/* The stepper's ctx: the tier's switch first (almui_switch_get/set take it), then the tier and its sound. */
typedef struct {
    almui_switch_t sw;
    almui_tier_t   t;
    almui_sound_t  sound;
} tier_ctx_t;

static void off_text(const almui_switch_t *s, char *buf, size_t n)
{
    almui_vals_t v;
    almui_fresh(&v);
    almui_off_sentence(&v, s->tier, buf, n);
}

static const tier_ctx_t k_tier[ALMUI_T_COUNT] = {
    [ALMUI_T_URGENT_LOW] = {{"Urgent low", ALMUI_T_URGENT_LOW, 0, NULL}, ALMUI_T_URGENT_LOW,
                            {"Urgent low", CYGM_SETTING_ALARM_URGENT_LOW_TONE, 0}},
    [ALMUI_T_LOW] = {{"Low", ALMUI_T_LOW, CYGM_SETTING_ALARM_LOW_ON, off_text}, ALMUI_T_LOW,
                     {"Low", CYGM_SETTING_ALARM_LOW_TONE, CYGM_SETTING_ALARM_LOW_VOLUME}},
    [ALMUI_T_HIGH] = {{"High", ALMUI_T_HIGH, CYGM_SETTING_ALARM_HIGH_ON, off_text}, ALMUI_T_HIGH,
                      {"High", CYGM_SETTING_ALARM_HIGH_TONE, CYGM_SETTING_ALARM_HIGH_VOLUME}},
    [ALMUI_T_URGENT_HIGH] = {{"Urgent high", ALMUI_T_URGENT_HIGH, CYGM_SETTING_ALARM_URGENT_HIGH_ON, off_text},
                             ALMUI_T_URGENT_HIGH,
                             {"Urgent high", CYGM_SETTING_ALARM_URGENT_HIGH_TONE,
                              CYGM_SETTING_ALARM_URGENT_HIGH_VOLUME}},
};

static almui_tier_t tier_of(void *ctx)
{
    return ((const tier_ctx_t *)ctx)->t;
}

/* ---- the stepper's callbacks ---- */

/* Bounds from the snapshot: a lock miss keeps the neighbours' last good values (never factory ones). */
static void bounds(void *ctx, almui_bounds_t *b)
{
    almui_vals_t v;
    almui_fresh(&v);
    almui_tier_bounds(&v, tier_of(ctx), b);
}

static int32_t min_of(void *ctx)
{
    almui_bounds_t b;
    bounds(ctx, &b);
    return b.lo;
}

static int32_t max_of(void *ctx)
{
    almui_bounds_t b;
    bounds(ctx, &b);
    return b.hi;
}

static void sentence(int32_t draft, char *out, size_t n, void *ctx)
{
    almui_vals_t v;
    almui_fresh(&v);
    almui_tier_sentence(&v, tier_of(ctx), draft, out, n);
}

static void refused(int32_t bound, bool at_max, char *out, size_t n, void *ctx)
{
    (void)bound;
    almui_vals_t v;
    almui_fresh(&v);
    almui_refused_text(&v, tier_of(ctx), at_max, out, n);
}

/* Save checks the bounds again against a read that found every setting, so a draft taken against stale
 * neighbours is never stored. */
static bool on_save(int32_t draft, void *ctx)
{
    const almui_tier_t t = tier_of(ctx);
    almui_vals_t v;
    if (!almui_fresh(&v)) {
        kit_toast("Could not check the other alarms. Tap Save again.", NULL, NULL);
        return false;
    }
    almui_bounds_t b;
    almui_tier_bounds(&v, t, &b);
    if (draft < b.lo || draft > b.hi) {
        char why[128];
        almui_refused_text(&v, t, draft > b.hi, why, sizeof(why));
        kit_toast(why, NULL, NULL);
        printf("ALMUI save of %s refused: %ld outside %ld-%ld\n", almui_tiers[t].name, (long)draft, (long)b.lo,
               (long)b.hi);
        return false;
    }
    return almui_save(almui_tiers[t].mgdl, draft);
}

/* ---- the range bar: 40-400 mg/dL, the four thresholds, the edited one marked ---- */

#define BAR_PAD 8
#define TRACK_Y 11
#define TRACK_H 10

typedef struct {
    lv_obj_t *seg[4];   /* red, yellow, orange, red over the green track */
    lv_obj_t *tick[ALMUI_T_COUNT];
} bar_t;

static void bar_delete(lv_event_t *e)
{
    lv_mem_free(lv_event_get_user_data(e));
}

static lv_obj_t *rect(lv_obj_t *parent, uint32_t rgb)
{
    lv_obj_t *o = ui_plain(parent);
    lv_obj_set_style_bg_color(o, lv_color_hex(rgb), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

static bar_t *bar_build(lv_obj_t *bar)
{
    bar_t *b = lv_mem_alloc(sizeof(*b));
    if (!b) {
        return NULL;
    }
    memset(b, 0, sizeof(*b));
    lv_obj_set_user_data(bar, b);
    lv_obj_add_event_cb(bar, bar_delete, LV_EVENT_DELETE, b);
    lv_obj_update_layout(bar);
    lv_obj_t *track = rect(bar, COLOR_GREEN);
    lv_obj_set_pos(track, BAR_PAD, TRACK_Y);
    lv_obj_set_size(track, lv_obj_get_width(bar) - 2 * BAR_PAD, TRACK_H);
    static const uint32_t rgb[4] = {COLOR_RED, COLOR_YELLOW, COLOR_ORANGE, COLOR_RED};
    for (int i = 0; i < 4; i++) {
        b->seg[i] = rect(bar, rgb[i]);
    }
    for (int t = 0; t < ALMUI_T_COUNT; t++) {
        b->tick[t] = rect(bar, COLOR_TEXT_WHITE);
    }
    return b;
}

static void seg(lv_obj_t *o, bool show, int x0, int x1)
{
    show = show && x1 > x0;
    ui_set_hidden(o, !show);
    if (show) {
        lv_obj_set_pos(o, BAR_PAD + x0, TRACK_Y);
        lv_obj_set_size(o, x1 - x0, TRACK_H);
    }
}

static void on_draft(int32_t draft, lv_obj_t *bar, void *ctx)
{
    if (!bar) {
        return;
    }
    bar_t *b = lv_obj_get_user_data(bar);
    if (!b && !(b = bar_build(bar))) {
        return;
    }
    const almui_tier_t edited = tier_of(ctx);
    almui_vals_t v;
    almui_fresh(&v);
    v.tier[edited].mgdl = draft;
    const int w = lv_obj_get_width(bar) - 2 * BAR_PAD;
    int x[ALMUI_T_COUNT];
    bool on[ALMUI_T_COUNT];
    for (int t = 0; t < ALMUI_T_COUNT; t++) {
        x[t] = almui_bar_x(v.tier[t].mgdl, w);
        on[t] = almui_tier_alerting(&v, (almui_tier_t)t);
    }
    seg(b->seg[0], true, 0, x[ALMUI_T_URGENT_LOW] + 1);
    seg(b->seg[1], on[ALMUI_T_LOW], x[ALMUI_T_URGENT_LOW] + 1, x[ALMUI_T_LOW] + 1);
    seg(b->seg[2], on[ALMUI_T_HIGH], x[ALMUI_T_HIGH], on[ALMUI_T_URGENT_HIGH] ? x[ALMUI_T_URGENT_HIGH] : w);
    seg(b->seg[3], on[ALMUI_T_URGENT_HIGH], x[ALMUI_T_URGENT_HIGH], w);
    for (int t = 0; t < ALMUI_T_COUNT; t++) {
        /* The edited threshold is a wide accent mark over the whole bar; the others thin white ticks. */
        const bool me = t == edited;
        ui_set_hidden(b->tick[t], !on[t] && !me);
        ui_set_bg(b->tick[t], me ? COLOR_ACCENT_LIGHT : COLOR_TEXT_WHITE, LV_OPA_COVER);
        const lv_coord_t tw = me ? 6 : 2, th = me ? 32 : TRACK_H + 8;
        lv_obj_set_size(b->tick[t], tw, th);
        lv_obj_set_pos(b->tick[t], BAR_PAD + x[t] - tw / 2, me ? 0 : TRACK_Y - 4);
    }
    lv_obj_move_foreground(b->tick[edited]);
}

/* ---- below the first screen ---- */

static bool alert_pick(uint8_t i, void *ctx)
{
    const almui_tier_t t = tier_of(ctx);
    cygm_setting_id_t ids[2];
    int32_t vals[2];
    if (!almui_alert_group(t, i, ids, vals)) {
        return false;
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "How it alerts changed to %s.", almui_alert_labels[i]);
    return almui_change(msg, ids, vals, 2);
}

static int8_t alert_selected(void *ctx)
{
    almui_vals_t v;
    almui_fresh(&v);
    return almui_alert_selected(&v, tier_of(ctx));
}

static void fixed_alert(char *out, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(out, n, "Sound and screen, always");
}

static void fixed_volume(char *out, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(out, n, "100%%, always");
}

static void extras(lv_obj_t *body, void *ctx)
{
    const tier_ctx_t *c = ctx;
    const cygm_alarm_kind_t kind = almui_tiers[c->t].kind;
    if (c->t == ALMUI_T_URGENT_LOW) {
        kit_row_info(body, "How it alerts", fixed_alert);
        almui_row_tone(body, &c->sound);
        kit_row_info(body, "Volume", fixed_volume);
        almui_row_test(body, "Test this alarm", &kind, 1);
        almui_text_card(body, &lv_font_montserrat_14, COLOR_TEXT_GRAY,
                        "Urgent low is always on, always at full volume, and never stops by itself. It snoozes for "
                        "at most 30 min; holding the alarm pauses it for 15 min.");
        return;
    }
    lv_obj_t *alerts = kit_row_chips(body, "How it alerts", almui_alert_labels, ALMUI_ALERT_CHOICES,
                                     alert_selected(ctx), alert_pick, ctx);
    almui_chips_follow(alerts, alert_selected, ctx);
    almui_row_tone(body, &c->sound);
    almui_row_volume(body, &c->sound);
    almui_row_test(body, "Test this alarm", &kind, 1);
}

bool almui_tier_open(almui_tier_t t)
{
    if (t < 0 || t >= ALMUI_T_COUNT) {
        return false;
    }
    const almui_tier_def_t *d = &almui_tiers[t];
    almui_vals_t v, f;
    almui_fresh(&v);
    almui_vals_defaults(&f);
    const kit_stepper_req_t r = {
        .title = d->name,
        .value = v.tier[t].mgdl,
        .def = f.tier[t].mgdl,
        .glucose = true,
        .min_of = min_of,
        .max_of = max_of,
        .sentence = sentence,
        .refused = refused,
        .has_bar = true,
        .on_draft = on_draft,
        .build_extras = extras,
        .has_switch = t != ALMUI_T_URGENT_LOW,
        .switch_get = almui_switch_get,
        .switch_set = almui_switch_set,
        .fixed_state = t == ALMUI_T_URGENT_LOW ? "Always on" : NULL,
        .on_save = on_save,
        .ctx = (void *)&k_tier[t],
        .setting = d->mgdl,
    };
    lv_obj_t *body = kit_stepper_open(&r);
    if (!body) {
        printf("ALMUI %s editor not opened\n", d->name);
        return false;
    }
    almui_own(body);
    printf("ALMUI open tier %s\n", d->name);
    return true;
}
