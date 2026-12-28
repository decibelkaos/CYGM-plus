/*
 * Rows and their editors: toggle, stepper, slider, choice list, time picker, and the hold rows.
 * Spec D.3.
 *
 * A row is a 56 px card: title (16 px) with the current value (14 px, grey) under it, and the
 * editor at the right. A setting row renders only from its store (the settings cache), on the kit
 * timer when the store's sequence moved, never from the widget's own idea: the switch is not
 * checkable, so a tap asks the service and the next refresh shows what was applied. The one
 * exception is a slider, which shows the finger during the drag and the dropped value until the
 * store moves (or a second passes).
 */
#include "kit_internal.h"

#include <stdio.h>
#include <string.h>

#include "board_config.h"

#define ROW_MAGIC      0x4B524F57u
#define ROW_W          (UI_W - KIT_BODY_PAD - KIT_BODY_PAD_R)
#define STEP_BTN_W     56
#define TOGGLE_W       56
#define TOGGLE_H       30
#define SLIDER_W       236
#define SLIDER_TRACK_H 10
#define SLIDER_KNOB    (SLIDER_TRACK_H + 4)   /* knob = track + 4 px, never larger */
#define SLIDER_INSET   (SLIDER_KNOB / 2)
#define DRAG_HOLD_MS   1000                   /* the dropped value shows this long at most */

enum { R_SETTING, R_NAV, R_ACTION, R_INFO };
enum { E_NONE, E_TOGGLE, E_STEPPER, E_SLIDER, E_KEYPAD, E_CHOICE, E_TIME, E_TEXT };

struct kit_row {
    uint32_t magic;
    uint8_t kind, edit;
    lv_obj_t *obj, *title, *value, *sw, *minus, *plus, *fill;
    char shown[64];                  /* the value text last set (the label may hold a dotted cut) */
    lv_obj_t *sl, *sl_ind, *sl_knob;
    cygm_setting_id_t id;
    const kit_store_t *store;
    cygm_setting_desc_t desc;
    bool have_desc;
    kit_row_opts_t o;
    kit_value_fn value_fn;
    kit_open_fn fn;
    void *ctx;
    kit_hold_t hold_kind;
    uint32_t hold_ms;
    kit_holder_t *holder;            /* freed by kit_hold.c on the row's DELETE */
    char *card_body;                 /* copied confirmation text, or NULL */
    bool seen;
    uint32_t seen_seq, seen_gseq;
    int32_t cur;                     /* last value read from the store */
    bool dragging;
    int32_t drag_v;
    uint32_t drop_t, drop_seq;       /* slider: the release, and the store's seq at it */
    bool dropped;
    char name[48];                   /* the title as given (the label may hold a dotted cut) */
    kit_accel_t accel;               /* stepper: the held key */
    int8_t held_dir;
    lv_obj_t *held_key;
    lv_obj_t *kbd;                   /* stepper: the keyboard glyph after the value (tapping the row types) */
    bool drafting;                   /* stepper: steps shown, written KIT_ROW_SETTLE_MS after the last press */
    int32_t draft, draft_base;       /* the draft, and the stored value it started from */
    lv_timer_t *rep, *settle;
};

typedef struct kit_row kit_row_t;

/* ---- lookup and lifetime ---- */

static void draft_flush_later(kit_row_t *r);
static void draft_cancel(kit_row_t *r, const char *why);
static void settle_arm(kit_row_t *r);
static kit_row_t *s_drafting;   /* the one row with a draft waiting to be written */

static void row_delete_cb(lv_event_t *e)
{
    kit_row_t *r = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != r->obj) {
        return;
    }
    if (r->rep) {
        lv_timer_del(r->rep);
    }
    if (r->settle) {
        lv_timer_del(r->settle);
    }
    draft_flush_later(r);   /* steps taken just before Back are still written */
    if (s_drafting == r) {
        s_drafting = NULL;
    }
    if (r->card_body) {
        lv_mem_free(r->card_body);
    }
    r->magic = 0;
    lv_mem_free(r);
}

kit_row_t *kit_row_of(lv_obj_t *o)
{
    kit_row_t *r = lv_obj_get_event_user_data(o, row_delete_cb);
    return (r && r->magic == ROW_MAGIC) ? r : NULL;
}

/* ---- formatting ---- */

static void fmt_value(const cygm_setting_desc_t *d, const kit_row_opts_t *o, int32_t v, char *buf, size_t n)
{
    switch (d->type) {
    case CYGM_ST_BOOL:
        snprintf(buf, n, "%s", v ? "On" : "Off");
        break;
    case CYGM_ST_ENUM: {
        const int32_t i = v - d->min;
        if (o && o->labels && i >= 0 && i < o->n_labels) {
            snprintf(buf, n, "%s", o->labels[i]);
        } else {
            snprintf(buf, n, "%ld", (long)v);
        }
        break;
    }
    default:
        if (d->flags & CYGM_SF_GLUCOSE) {
            const bool mmol = kit_units_mmol();
            char g[12];
            kit_fmt_glucose((int)v, mmol, g, sizeof(g));
            snprintf(buf, n, "%s %s", g, mmol ? "mmol/L" : "mg/dL");
        } else if (d->flags & CYGM_SF_MINUTES) {
            kit_fmt_minutes(v, kit_clock_24h(), buf, n);
        } else {
            snprintf(buf, n, "%ld%s", (long)v, o && o->unit ? o->unit : "");
        }
        break;
    }
}

/* ---- rendering ---- */

static void set_checked(lv_obj_t *o, bool on)
{
    if (lv_obj_has_state(o, LV_STATE_CHECKED) != on) {
        if (on) {
            lv_obj_add_state(o, LV_STATE_CHECKED);
        } else {
            lv_obj_clear_state(o, LV_STATE_CHECKED);
        }
    }
}

static void slider_show(kit_row_t *r, int32_t v)
{
    const int32_t span = SLIDER_W - 2 * SLIDER_INSET;
    const int32_t range = r->desc.max - r->desc.min;
    int32_t px = range > 0 ? (v - r->desc.min) * span / range : 0;
    if (px < 0) {
        px = 0;
    }
    if (px > span) {
        px = span;
    }
    const lv_coord_t iw = (lv_coord_t)(px + SLIDER_INSET);
    if (lv_obj_get_width(r->sl_ind) != iw) {
        lv_obj_set_width(r->sl_ind, iw);
    }
    lv_obj_set_x(r->sl_knob, (lv_coord_t)px);
}

static void render(kit_row_t *r, int32_t v)
{
    char buf[48];
    fmt_value(&r->desc, &r->o, v, buf, sizeof(buf));
    kit_set_dot_text(r->value, r->shown, sizeof(r->shown), buf);
    if (r->kbd) {
        const lv_coord_t x = KIT_ROW_INSET + 6 +
                             lv_txt_get_width(buf, (uint32_t)strlen(buf), &lv_font_montserrat_14, 0, LV_TEXT_FLAG_NONE);
        if (lv_obj_get_x(r->kbd) != x) {
            lv_obj_set_x(r->kbd, x);
        }
    }
    switch (r->edit) {
    case E_TOGGLE:
        set_checked(r->sw, v != 0);
        break;
    case E_STEPPER:
        ui_set_text_color(lv_obj_get_child(r->minus, 0), v <= r->desc.min ? COLOR_TEXT_DIM : COLOR_TEXT_WHITE);
        ui_set_text_color(lv_obj_get_child(r->plus, 0), v >= r->desc.max ? COLOR_TEXT_DIM : COLOR_TEXT_WHITE);
        break;
    case E_SLIDER:
        slider_show(r, v);
        break;
    default:
        break;
    }
}

void kit_row_refresh(kit_row_t *r, bool force)
{
    char buf[64];
    if (r->kind == R_NAV || r->kind == R_INFO) {
        if (r->value_fn) {
            buf[0] = '\0';
            r->value_fn(buf, sizeof(buf), r->kind == R_INFO ? NULL : r->ctx);
            buf[sizeof(buf) - 1] = '\0';
            kit_set_dot_text(r->value, r->shown, sizeof(r->shown), buf);
        }
        return;
    }
    if (r->kind != R_SETTING || !r->have_desc) {
        return;
    }
    const uint32_t seq = r->store->seq(), gseq = cygm_settings_seq();
    if (!force && r->seen && seq == r->seen_seq && gseq == r->seen_gseq && !r->dropped) {
        return;
    }
    if (r->desc.type == CYGM_ST_STR) {
        if (!cygm_setting_get_s(r->id, buf, sizeof(buf))) {
            return;
        }
        kit_set_dot_text(r->value, r->shown, sizeof(r->shown), buf[0] ? buf : "Not set");
        r->seen = true;
        r->seen_seq = seq;
        r->seen_gseq = gseq;
        return;
    }
    int32_t v;
    if (!r->store->get(r->id, &v)) {
        return;   /* lock miss: keep what is shown, the next tick retries */
    }
    r->seen = true;
    r->seen_seq = seq;
    r->seen_gseq = gseq;
    r->cur = v;
    if (r->drafting && v != r->draft_base) {
        draft_cancel(r, "the setting changed under it");
    }
    if (r->dragging || r->drafting) {
        return;   /* the finger's value shows until it is written */
    }
    if (r->dropped) {
        if (seq == r->drop_seq && lv_tick_elaps(r->drop_t) < DRAG_HOLD_MS) {
            return;   /* the store has not caught up with the release yet */
        }
        r->dropped = false;
    }
    render(r, v);
}

/* Writes a value and re-reads at once (the fake applies immediately, the real core within a
 * tick; the kit timer shows it then). */
static void commit(kit_row_t *r, int32_t v)
{
    const cygm_set_err_t err = kit_commit(r->id, r->store, v, r->cur, r->name, &r->o);
    if (err != CYGM_SET_OK) {
        printf("KIT set %s=%ld refused: err %d\n", r->desc.name ? r->desc.name : "?", (long)v, (int)err);
        kit_toast(err == CYGM_SET_LOCKED ? "Settings are locked" : "Could not change that", NULL, NULL);
    }
    kit_row_refresh(r, true);
}

/* ---- row construction ---- */

/* The room at a row's right for its control; a nav row keeps room for its chevron like an editor row. */
static lv_coord_t right_room(uint8_t kind, uint8_t edit)
{
    if (kind == R_NAV) {
        return 36;
    }
    switch (edit) {
    case E_TOGGLE: return TOGGLE_W + 24;
    case E_STEPPER: return 2 * STEP_BTN_W + 8 + 16;
    case E_SLIDER: return SLIDER_W + 20;
    case E_KEYPAD:
    case E_CHOICE:
    case E_TIME:
    case E_TEXT: return 36;
    default: return 8;
    }
}

static kit_row_t *row_new(lv_obj_t *body, const char *title, uint8_t kind, uint8_t edit, bool has_value)
{
    if (!body) {
        return NULL;
    }
    kit_row_t *r = lv_mem_alloc(sizeof(*r));
    if (!r) {
        printf("KIT row alloc failed\n");
        return NULL;
    }
    memset(r, 0, sizeof(*r));
    r->magic = ROW_MAGIC;
    r->kind = kind;
    r->edit = edit;
    lv_obj_t *o = ui_plain(body);
    lv_obj_set_size(o, LV_PCT(100), KIT_ROW_H);
    ui_glass_card(o);
    kit_no_focus(o);
    lv_obj_add_event_cb(o, row_delete_cb, LV_EVENT_DELETE, r);
    r->obj = o;
    kit_text_cut(r->name, sizeof(r->name), title);
    const lv_coord_t tw = ROW_W - KIT_ROW_INSET - right_room(kind, edit);
    /* One line each: LONG_DOT only shortens a label whose height is fixed, otherwise it wraps. */
    r->title = ui_label(o, &lv_font_montserrat_16, COLOR_TEXT_WHITE, title ? title : "");
    lv_label_set_long_mode(r->title, LV_LABEL_LONG_DOT);
    lv_obj_set_size(r->title, tw, lv_font_montserrat_16.line_height);
    r->value = ui_label(o, &lv_font_montserrat_14, COLOR_TEXT_GRAY, "");
    lv_label_set_long_mode(r->value, LV_LABEL_LONG_DOT);
    lv_obj_set_size(r->value, tw, lv_font_montserrat_14.line_height);
    if (has_value) {
        lv_obj_set_pos(r->title, KIT_ROW_INSET, 8);
        lv_obj_set_pos(r->value, KIT_ROW_INSET, 30);
    } else {
        lv_obj_align(r->title, LV_ALIGN_LEFT_MID, KIT_ROW_INSET, 0);
        ui_set_hidden(r->value, true);
    }
    return r;
}

static void add_chevron(kit_row_t *r)
{
    lv_obj_t *c = ui_label(r->obj, &lv_font_montserrat_16, COLOR_TEXT_GRAY, LV_SYMBOL_RIGHT);
    lv_obj_align(c, LV_ALIGN_RIGHT_MID, -14, 0);
}

void kit_style_switch(lv_obj_t *sw)
{
    lv_obj_remove_style_all(sw);
    lv_obj_set_size(sw, TOGGLE_W, TOGGLE_H);
    lv_obj_set_style_anim_time(sw, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sw, lv_color_hex(0x0D1520), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_MAIN);
    /* The off track's edge is what shows the switch is there: 3:1 or more on a card and on black. */
    lv_obj_set_style_border_color(sw, lv_color_hex(COLOR_TEXT_GRAY), LV_PART_MAIN);
    lv_obj_set_style_border_width(sw, 2, LV_PART_MAIN);
    lv_obj_set_style_border_opa(sw, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sw, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sw, lv_color_hex(COLOR_ACCENT_BLUE), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_bg_color(sw, lv_color_hex(0xE6EAF0), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sw, -3, LV_PART_KNOB);
}

/* ---- editor actions ---- */

static void toggle_now(kit_row_t *r)
{
    int32_t v = r->cur;
    if (!r->store->get(r->id, &v)) {
        v = r->cur;
    }
    printf("KIT toggle %s -> %d\n", r->desc.name ? r->desc.name : "?", !v);
    commit(r, v ? 0 : 1);
}

static void text_ok(const char *text, void *ctx)
{
    const cygm_setting_id_t id = (cygm_setting_id_t)(uintptr_t)ctx;
    const cygm_set_err_t err = cygm_setting_set_s(id, text);
    if (err != CYGM_SET_OK) {
        printf("KIT set text id=%u refused: err %d\n", (unsigned)id, (int)err);
        kit_toast("Could not change that", NULL, NULL);
    }
    kit_refresh_soon();
}

/* The keypad's OK on a stepper row: inside the range and on the step grid, the value is written at once
 * (one change, its toast); a pending draft from the keys is dropped in its favour. */
static bool row_typed_ok(const char *text, char *msg, size_t n, void *ctx)
{
    kit_row_t *r = ctx;
    if (!r || r->magic != ROW_MAGIC) {
        return true;
    }
    const bool glu = (r->desc.flags & CYGM_SF_GLUCOSE) != 0, mmol = glu && kit_units_mmol();
    int32_t lo = r->desc.min, hi = r->desc.max;
    if (glu) {
        kit_glucose_bounds(r->desc.min, r->desc.max, mmol, &lo, &hi);
    }
    const int32_t st = glu ? 1 : (r->desc.step > 0 ? r->desc.step : 1);
    int32_t c = 0;
    kit_typed_t t = kit_typed_parse(text, glu, mmol, glu ? 0 : kit_int_digits(r->desc.max), &c);
    if (t == KIT_TYPED_OK) {
        t = kit_typed_check(c, lo, hi, st, glu ? 0 : r->desc.min);
    }
    if (t != KIT_TYPED_OK) {
        char a[48], b[48];
        fmt_value(&r->desc, &r->o, r->desc.min, a, sizeof(a));
        fmt_value(&r->desc, &r->o, r->desc.max, b, sizeof(b));
        switch (kit_typed_say(t)) {
        case KIT_SAY_BOUND:
            snprintf(msg, n, "%s allowed: %s", t == KIT_TYPED_ABOVE ? "Highest" : "Lowest", t == KIT_TYPED_ABOVE ? b : a);
            break;
        case KIT_SAY_STEP:
            snprintf(msg, n, "Use steps of %ld.", (long)st);
            break;
        default:
            snprintf(msg, n, "Type a value from %s to %s.", a, b);
            break;
        }
        return false;
    }
    const int32_t v = mmol ? kit_glucose_store(c, true, r->cur, r->desc.min, r->desc.max) : c;
    if (r->drafting) {
        draft_cancel(r, "a typed value replaces it");
    }
    printf("KIT stepper row %s typed %ld\n", r->desc.name ? r->desc.name : "?", (long)v);
    if (v != r->cur) {
        commit(r, v);
    }
    return true;
}

/* Cancel: the keys' draft the keypad held back is written after the settle as usual. */
static void row_typed_cancel(void *ctx)
{
    kit_row_t *r = ctx;
    if (r && r->magic == ROW_MAGIC && r->drafting) {
        settle_arm(r);
    }
}

static void row_keypad(kit_row_t *r)
{
    const bool glu = (r->desc.flags & CYGM_SF_GLUCOSE) != 0, mmol = glu && kit_units_mmol();
    char cur[16], lo[16], hi[16], range[96];
    const char *unit = glu ? (mmol ? "mmol/L" : "mg/dL") : (r->o.unit ? r->o.unit : "");
    if (unit[0] == ' ') {
        unit++;
    }
    int32_t v = r->cur;
    r->store->get(r->id, &v);
    if (glu) {
        kit_fmt_glucose((int)v, mmol, cur, sizeof(cur));
        kit_fmt_glucose((int)r->desc.min, mmol, lo, sizeof(lo));
        kit_fmt_glucose((int)r->desc.max, mmol, hi, sizeof(hi));
    } else {
        snprintf(cur, sizeof(cur), "%ld", (long)v);
        snprintf(lo, sizeof(lo), "%ld", (long)r->desc.min);
        snprintf(hi, sizeof(hi), "%ld", (long)r->desc.max);
    }
    snprintf(range, sizeof(range), "From %s to %s%s%s", lo, hi, unit[0] ? " " : "", unit);
    const kit_numpad_req_t np = {
        .title = r->name, .initial = cur, .unit = unit, .range = range, .glucose = glu, .mmol = mmol,
        .max_int = glu ? 0 : kit_int_digits(r->desc.max), .ok = row_typed_ok, .cancel = row_typed_cancel, .ctx = r,
    };
    /* A draft from the keys waits while the keypad is up: OK replaces it, Cancel lets it settle. */
    if (r->settle) {
        lv_timer_del(r->settle);
        r->settle = NULL;
    }
    kit_numpad_open(&np);
}

static void row_click_cb(lv_event_t *e)
{
    kit_row_t *r = lv_event_get_user_data(e);
    const char *title = r->name;
    if (r->kind == R_NAV || (r->kind == R_ACTION && r->hold_kind == KIT_HOLD_NONE)) {
        if (r->fn) {
            r->fn(r->ctx);
        }
        return;
    }
    if (r->kind != R_SETTING) {
        return;
    }
    switch (r->edit) {
    case E_TOGGLE:
        if (r->hold_ms == 0) {
            toggle_now(r);
        }
        break;
    case E_STEPPER:
        if (r->kbd) {
            row_keypad(r);
        }
        break;
    case E_KEYPAD: {
        const kit_num_req_t req = {
            .title = title, .min = r->desc.min, .max = r->desc.max, .initial = r->cur,
            .glucose = (r->desc.flags & CYGM_SF_GLUCOSE) != 0,
        };
        kit_keypad_open_store(&req, r->id, r->store);
        break;
    }
    case E_CHOICE:
        kit_choice_open(title, r->id, r->store, r->o.labels, r->o.n_labels);
        break;
    case E_TIME:
        kit_time_open(title, r->id, r->store);
        break;
    case E_TEXT: {
        char cur[KIT_TEXT_MAX + 1] = "";
        cygm_setting_get_s(r->id, cur, sizeof(cur));
        const kit_text_req_t req = {
            .title = title, .initial = cur, .max_len = r->desc.max_len, .secret = false,
            .on_ok = text_ok, .ctx = (void *)(uintptr_t)r->id,
        };
        kit_keyboard_open(&req);
        break;
    }
    default:
        break;
    }
}

/* ---- hold rows (kit_hold.c) ---- */

static void row_hold_done(void *ctx)
{
    kit_row_t *r = ctx;
    if (r->kind == R_ACTION) {
        kit_confirm_card(r->name, r->name, r->card_body, r->fn, r->ctx);
    } else {
        toggle_now(r);
    }
}

static void row_hold_short(void *ctx)
{
    kit_row_t *r = ctx;
    char msg[40];
    snprintf(msg, sizeof(msg), "Hold for %lu seconds.", (unsigned long)((r->hold_ms + 999) / 1000));
    kit_toast(msg, NULL, NULL);
}

/* While the fill runs, the row's text is white: accent or grey text on the fill is under 4.5:1. */
static void row_hold_fill(uint16_t permille, void *ctx)
{
    kit_row_t *r = ctx;
    const bool on = permille > 0;
    ui_set_text_color(r->title, on ? COLOR_TEXT_WHITE : r->kind == R_ACTION ? COLOR_ACCENT_LIGHT : COLOR_TEXT_WHITE);
    ui_set_text_color(r->value, on ? COLOR_TEXT_WHITE : COLOR_TEXT_GRAY);
}

static void make_hold(kit_row_t *r, uint32_t hold_ms)
{
    r->hold_ms = hold_ms;
    /* The fill sits behind the labels: create it first and move it to the back. */
    r->fill = ui_plain(r->obj);
    lv_obj_set_pos(r->fill, 0, 0);
    lv_obj_set_size(r->fill, 0, KIT_ROW_H);
    lv_obj_set_style_radius(r->fill, 10, 0);
    lv_obj_set_style_bg_color(r->fill, lv_color_mix(lv_color_hex(COLOR_ACCENT_BLUE), ui_card_color(), 110), 0);
    lv_obj_set_style_bg_opa(r->fill, LV_OPA_COVER, 0);
    lv_obj_move_background(r->fill);
    r->holder = kit_hold_bind(r->obj, r->fill, hold_ms, row_hold_done, row_hold_short, row_hold_fill, r);
}

void kit_row_debug_fill(lv_obj_t *row, uint16_t permille)
{
    kit_row_t *r = kit_row_of(row);
    if (r && r->holder) {
        lv_obj_update_layout(r->obj);
        kit_holder_show(r->holder, permille);
    }
}

/* ---- stepper ---- */

/* A tap is one step; a held key repeats on the kit's acceleration curve. Steps only change what the row
 * shows (the draft); the row writes once, KIT_ROW_SETTLE_MS after the last press, so a burst of taps or a
 * hold is one change, one store write and one toast. */

#define ROW_REPEAT_TICK 25

typedef struct {
    cygm_setting_id_t id;
    const kit_store_t *store;
    int32_t v, before;
    char name[48];
    kit_row_opts_t o;
} row_flush_t;

static void stop_rep(kit_row_t *r)
{
    if (r->rep) {
        lv_timer_del(r->rep);
        r->rep = NULL;
    }
}

static bool draft_step(kit_row_t *r, int dir, bool fast)
{
    const int32_t nv = kit_row_hold_step(r->draft, dir, fast, r->desc.min, r->desc.max, r->desc.step);
    if (nv == r->draft) {
        return false;
    }
    r->draft = nv;
    render(r, nv);
    return true;
}

static void draft_end(kit_row_t *r)
{
    r->drafting = false;
    if (s_drafting == r) {
        s_drafting = NULL;
    }
}

static void draft_cancel(kit_row_t *r, const char *why)
{
    if (!r->drafting) {
        return;
    }
    stop_rep(r);
    kit_accel_lost(&r->accel);
    if (r->settle) {
        lv_timer_del(r->settle);
        r->settle = NULL;
    }
    draft_end(r);
    printf("KIT stepper row %s draft dropped: %s\n", r->desc.name ? r->desc.name : "?", why);
    render(r, r->cur);
}

static void draft_write(kit_row_t *r)
{
    if (!r->drafting) {
        return;
    }
    /* Re-read: an Undo or another writer may have moved the setting since the last redraw. */
    int32_t now;
    if (r->store->get(r->id, &now) && now != r->draft_base) {
        r->cur = now;
        draft_cancel(r, "the setting changed under it");
        return;
    }
    draft_end(r);
    if (r->draft != r->cur) {
        printf("KIT stepper row %s writes %ld\n", r->desc.name ? r->desc.name : "?", (long)r->draft);
        commit(r, r->draft);
    } else {
        render(r, r->cur);
    }
}

static void settle_cb(lv_timer_t *t)
{
    kit_row_t *r = t->user_data;
    r->settle = NULL;   /* a one-shot timer deletes itself after its callback */
    draft_write(r);
}

static void settle_arm(kit_row_t *r)
{
    if (r->settle) {
        lv_timer_del(r->settle);
    }
    r->settle = lv_timer_create(settle_cb, KIT_ROW_SETTLE_MS, r);
    lv_timer_set_repeat_count(r->settle, 1);
}

/* After the row is gone: the parent page shows the toast. With no kit page left (idle return, an alarm took
 * the screen), or another toast up or on its way (the large stepper's Save, when the row sat in its extras),
 * the value is written without one. */
static void flush_job(void *arg)
{
    row_flush_t *f = arg;
    cygm_set_err_t err;
    if (kit_front_page() && !kit_toast_showing() && !kit_stepper_confirm_pending()) {
        err = kit_commit(f->id, f->store, f->v, f->before, f->name, &f->o);
    } else {
        err = f->store->set(f->id, f->v);
    }
    printf("KIT stepper row written after close: id=%u %ld%s\n", (unsigned)f->id, (long)f->v, err ? " refused" : "");
    lv_mem_free(f);
}

static void draft_flush_later(kit_row_t *r)
{
    if (!r->drafting) {
        return;
    }
    draft_end(r);
    if (r->draft == r->cur) {
        return;
    }
    row_flush_t *f = lv_mem_alloc(sizeof(*f));
    if (!f) {
        printf("KIT stepper row flush alloc failed\n");
        return;
    }
    f->id = r->id;
    f->store = r->store;
    f->v = r->draft;
    f->before = r->cur;
    memcpy(f->name, r->name, sizeof(f->name));
    f->o = r->o;
    if (!kit_defer(flush_job, f)) {
        /* Not queued: write now, without a toast (no LVGL object is touched), and free the record. */
        const cygm_set_err_t err = f->store->set(f->id, f->v);
        printf("KIT stepper row written at close: id=%u %ld%s\n", (unsigned)f->id, (long)f->v, err ? " refused" : "");
        lv_mem_free(f);
    }
}

static void row_rep_cb(lv_timer_t *t)
{
    kit_row_t *r = t->user_data;
    if (!kit_key_held(r->held_key)) {
        /* Released, slid off, or the alarm takeover holds the finger (lv_indev_wait_release): no step
         * nobody can see. The steps already shown are written after the settle as usual. */
        kit_accel_lost(&r->accel);
        stop_rep(r);
        printf("KIT stepper row repeat stopped: the key is no longer held\n");
        return;
    }
    uint32_t fast = 0;
    uint32_t slow = kit_accel_tick(&r->accel, lv_tick_get(), &fast);
    bool moved = true;
    while (moved && slow--) {
        moved = draft_step(r, r->held_dir, false);
    }
    while (moved && fast--) {
        moved = draft_step(r, r->held_dir, true);
    }
    if (!moved) {
        kit_accel_lost(&r->accel);   /* at a bound: the hold has nothing more to do */
        stop_rep(r);
    }
}

static void step_key_cb(lv_event_t *e)
{
    kit_row_t *r = lv_event_get_user_data(e);
    const int dir = lv_event_get_target(e) == r->plus ? +1 : -1;
    switch (lv_event_get_code(e)) {
    case LV_EVENT_PRESSED:
        /* One draft at a time: another row's pending steps are written now, with their own toast. */
        if (s_drafting && s_drafting != r) {
            kit_row_t *o = s_drafting;
            if (o->settle) {
                lv_timer_del(o->settle);
                o->settle = NULL;
            }
            draft_write(o);
        }
        if (!r->drafting) {
            int32_t v;
            if (!r->store->get(r->id, &v)) {
                v = r->cur;
            }
            r->draft = v;
            r->draft_base = v;
            r->drafting = true;
            s_drafting = r;
        }
        if (r->settle) {
            lv_timer_del(r->settle);
            r->settle = NULL;
        }
        kit_accel_press(&r->accel, lv_tick_get());
        r->held_dir = (int8_t)dir;
        r->held_key = lv_event_get_target(e);
        stop_rep(r);
        r->rep = lv_timer_create(row_rep_cb, ROW_REPEAT_TICK, r);
        break;
    case LV_EVENT_RELEASED:
        stop_rep(r);
        if (kit_accel_release(&r->accel)) {
            draft_step(r, dir, false);
        }
        if (r->drafting) {
            settle_arm(r);
        }
        break;
    case LV_EVENT_PRESS_LOST:
        stop_rep(r);
        kit_accel_lost(&r->accel);
        if (r->drafting) {
            settle_arm(r);
        }
        break;
    default:
        break;
    }
}

static void make_stepper(kit_row_t *r)
{
    r->plus = kit_button(r->obj, LV_SYMBOL_PLUS, &lv_font_montserrat_20, CYGM_BTN_BG, COLOR_TEXT_WHITE);
    lv_obj_set_size(r->plus, STEP_BTN_W, UI_HIT_MIN);
    lv_obj_align(r->plus, LV_ALIGN_RIGHT_MID, -4, 0);
    r->minus = kit_button(r->obj, LV_SYMBOL_MINUS, &lv_font_montserrat_20, CYGM_BTN_BG, COLOR_TEXT_WHITE);
    lv_obj_set_size(r->minus, STEP_BTN_W, UI_HIT_MIN);
    lv_obj_align(r->minus, LV_ALIGN_RIGHT_MID, -4 - STEP_BTN_W - 8, 0);
    lv_obj_t *const keys[] = {r->plus, r->minus};
    for (size_t i = 0; i < 2; i++) {
        lv_obj_clear_flag(keys[i], LV_OBJ_FLAG_SCROLL_CHAIN);   /* a hold on a key never scrolls the page */
        lv_obj_add_event_cb(keys[i], step_key_cb, LV_EVENT_PRESSED, r);
        lv_obj_add_event_cb(keys[i], step_key_cb, LV_EVENT_RELEASED, r);
        lv_obj_add_event_cb(keys[i], step_key_cb, LV_EVENT_PRESS_LOST, r);
    }
}

/* ---- slider ---- */

static int32_t slider_value_at(kit_row_t *r, lv_coord_t x)
{
    lv_area_t a;
    lv_obj_get_coords(r->sl, &a);
    const int32_t span = SLIDER_W - 2 * SLIDER_INSET;
    int32_t rel = x - (a.x1 + SLIDER_INSET);
    if (rel < 0) {
        rel = 0;
    }
    if (rel > span) {
        rel = span;
    }
    const int32_t range = r->desc.max - r->desc.min;
    int32_t v = r->desc.min + (rel * range + span / 2) / span;
    const int32_t step = r->desc.step > 0 ? r->desc.step : 1;
    v = r->desc.min + ((v - r->desc.min + step / 2) / step) * step;
    if (v > r->desc.max) {
        v = r->desc.max;
    }
    return v;
}

static void slider_cb(lv_event_t *e)
{
    kit_row_t *r = lv_event_get_user_data(e);
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        lv_point_t p;
        lv_indev_get_point(lv_indev_get_act(), &p);
        const int32_t v = slider_value_at(r, p.x);
        if (!r->dragging || v != r->drag_v) {
            r->dragging = true;
            r->drag_v = v;
            slider_show(r, v);
            char buf[48];
            fmt_value(&r->desc, &r->o, v, buf, sizeof(buf));
            kit_set_dot_text(r->value, r->shown, sizeof(r->shown), buf);
            if (r->o.preview) {
                r->o.preview(v, true, r->o.ctx);
            }
        }
    } else if (code == LV_EVENT_RELEASED) {
        if (!r->dragging) {
            return;
        }
        r->dragging = false;
        const int32_t v = r->drag_v;
        if (r->o.preview) {
            r->o.preview(v, false, r->o.ctx);
        }
        printf("KIT slider %s released at %ld\n", r->desc.name ? r->desc.name : "?", (long)v);
        r->dropped = true;
        r->drop_t = lv_tick_get();
        r->drop_seq = r->store->seq();
        if (v != r->cur) {
            const cygm_set_err_t err = kit_commit(r->id, r->store, v, r->cur, r->name, &r->o);
            if (err != CYGM_SET_OK) {
                printf("KIT set %s=%ld refused: err %d\n", r->desc.name ? r->desc.name : "?", (long)v, (int)err);
                r->dropped = false;
            }
        } else {
            r->dropped = false;
        }
        kit_row_refresh(r, true);
    } else if (code == LV_EVENT_PRESS_LOST) {
        if (r->dragging) {
            r->dragging = false;
            if (r->o.preview) {
                r->o.preview(r->cur, false, r->o.ctx);
            }
            printf("KIT slider %s abandoned\n", r->desc.name ? r->desc.name : "?");
            render(r, r->cur);
        }
    }
}

static void make_slider(kit_row_t *r)
{
    lv_obj_t *s = ui_plain(r->obj);
    lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
    kit_no_focus(s);
    /* A drag that starts on the slider never scrolls the page. */
    lv_obj_clear_flag(s, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_set_size(s, SLIDER_W, UI_HIT_MIN);
    lv_obj_align(s, LV_ALIGN_RIGHT_MID, -12, 0);
    const lv_coord_t ty = (UI_HIT_MIN - SLIDER_TRACK_H) / 2;
    lv_obj_t *track = ui_plain(s);
    lv_obj_set_pos(track, 0, ty);
    lv_obj_set_size(track, SLIDER_W, SLIDER_TRACK_H);
    lv_obj_set_style_radius(track, SLIDER_TRACK_H / 2, 0);
    lv_obj_set_style_bg_color(track, lv_color_hex(0x0D1520), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(track, lv_color_hex(0x1E2D3D), 0);
    lv_obj_set_style_border_width(track, 1, 0);
    lv_obj_set_style_border_opa(track, LV_OPA_COVER, 0);
    r->sl_ind = ui_plain(s);
    lv_obj_set_pos(r->sl_ind, 0, ty);
    lv_obj_set_size(r->sl_ind, SLIDER_INSET, SLIDER_TRACK_H);
    lv_obj_set_style_radius(r->sl_ind, SLIDER_TRACK_H / 2, 0);
    lv_obj_set_style_bg_color(r->sl_ind, lv_color_hex(COLOR_ACCENT_BLUE), 0);
    lv_obj_set_style_bg_opa(r->sl_ind, LV_OPA_COVER, 0);
    r->sl_knob = ui_plain(s);
    lv_obj_set_pos(r->sl_knob, 0, ty - (SLIDER_KNOB - SLIDER_TRACK_H) / 2);
    lv_obj_set_size(r->sl_knob, SLIDER_KNOB, SLIDER_KNOB);
    lv_obj_set_style_radius(r->sl_knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(r->sl_knob, lv_color_hex(0xE6EAF0), 0);
    lv_obj_set_style_bg_opa(r->sl_knob, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(r->sl_knob, lv_color_hex(0x5A6475), 0);
    lv_obj_set_style_border_width(r->sl_knob, 1, 0);
    lv_obj_set_style_border_opa(r->sl_knob, LV_OPA_COVER, 0);
    r->sl = s;
    lv_obj_add_event_cb(s, slider_cb, LV_EVENT_PRESSED, r);
    lv_obj_add_event_cb(s, slider_cb, LV_EVENT_PRESSING, r);
    lv_obj_add_event_cb(s, slider_cb, LV_EVENT_RELEASED, r);
    lv_obj_add_event_cb(s, slider_cb, LV_EVENT_PRESS_LOST, r);
}

/* ---- public rows ---- */

static uint8_t pick_editor(const cygm_setting_desc_t *d, const kit_row_opts_t *o)
{
    if (d->flags & CYGM_SF_READONLY) {
        return E_NONE;
    }
    switch (d->type) {
    case CYGM_ST_BOOL: return E_TOGGLE;
    case CYGM_ST_ENUM: return E_CHOICE;
    case CYGM_ST_STR: return E_TEXT;
    default: break;
    }
    if (o && o->edit == KIT_EDIT_SLIDER) {
        return E_SLIDER;
    }
    if (o && o->edit == KIT_EDIT_KEYPAD) {
        return E_KEYPAD;
    }
    if (o && o->edit == KIT_EDIT_STEPPER) {
        return E_STEPPER;
    }
    if (d->flags & CYGM_SF_GLUCOSE) {
        return E_KEYPAD;
    }
    if (d->flags & CYGM_SF_MINUTES) {
        return E_TIME;
    }
    return E_STEPPER;
}

lv_obj_t *kit_row_bound(lv_obj_t *body, const char *title, cygm_setting_id_t id, const kit_store_t *store,
                        const kit_row_opts_t *o)
{
    const cygm_setting_desc_t *d = store->desc ? store->desc(id) : NULL;
    if (!d) {
        kit_row_t *r = row_new(body, title, R_SETTING, E_NONE, true);
        if (!r) {
            return NULL;
        }
        r->id = id;
        r->store = store;
        kit_set_dot_text(r->value, r->shown, sizeof(r->shown), "Not available");
        ui_set_text_color(r->title, COLOR_TEXT_GRAY);   /* dim text on a card is under 4.5:1 */
        printf("KIT row: setting %u has no descriptor\n", (unsigned)id);
        return r->obj;
    }
    const uint8_t edit = pick_editor(d, o);
    kit_row_t *r = row_new(body, title, R_SETTING, edit, true);
    if (!r) {
        return NULL;
    }
    r->id = id;
    r->store = store;
    r->desc = *d;
    r->have_desc = true;
    if (o) {
        r->o = *o;
    }
    switch (edit) {
    case E_TOGGLE:
        r->sw = lv_switch_create(r->obj);
        kit_style_switch(r->sw);
        lv_obj_clear_flag(r->sw, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CHECKABLE);
        kit_no_focus(r->sw);
        lv_obj_align(r->sw, LV_ALIGN_RIGHT_MID, -14, 0);
        if (o && o->hold_ms) {
            make_hold(r, o->hold_ms);
        } else {
            lv_obj_add_flag(r->obj, LV_OBJ_FLAG_CLICKABLE);
        }
        break;
    case E_STEPPER:
        make_stepper(r);
        if (!r->o.no_keypad) {
            /* Tapping the row (anywhere but its keys) types the value; the glyph says so. */
            lv_obj_add_flag(r->obj, LV_OBJ_FLAG_CLICKABLE);
            r->kbd = ui_label(r->obj, &lv_font_montserrat_14, COLOR_TEXT_GRAY, LV_SYMBOL_KEYBOARD);
            lv_obj_set_pos(r->kbd, KIT_ROW_INSET, 30);
        }
        break;
    case E_SLIDER:
        make_slider(r);
        break;
    case E_KEYPAD:
    case E_CHOICE:
    case E_TIME:
    case E_TEXT:
        add_chevron(r);
        lv_obj_add_flag(r->obj, LV_OBJ_FLAG_CLICKABLE);
        break;
    default:
        break;
    }
    if (lv_obj_has_flag(r->obj, LV_OBJ_FLAG_CLICKABLE) && !r->hold_ms) {
        lv_obj_add_event_cb(r->obj, row_click_cb, LV_EVENT_CLICKED, r);
    }
    kit_row_refresh(r, true);
    return r->obj;
}

/* Names for the Wave 1 enums (D.1); a screen with its own names passes them in kit_row_opts_t. */
static const char *const L_LAYOUT[] = {"Chart", "Weather card"};
static const char *const L_RANGE[] = {"3 hours", "6 hours", "12 hours", "24 hours"};
static const char *const L_WEATHER[] = {"Every 15 min", "Every 30 min", "Every 60 min"};

lv_obj_t *kit_row_setting_ex(lv_obj_t *body, const char *title, cygm_setting_id_t id, const kit_row_opts_t *o)
{
    kit_row_opts_t def = {0};
    if (o) {
        def = *o;
    }
    if (!def.labels) {
        if (id == CYGM_SETTING_DISPLAY_HOME_LAYOUT) {
            def.labels = L_LAYOUT;
            def.n_labels = 2;
        } else if (id == CYGM_SETTING_DISPLAY_CHART_RANGE) {
            def.labels = L_RANGE;
            def.n_labels = 4;
        } else if (id == CYGM_SETTING_PLACE_WEATHER_MIN) {
            def.labels = L_WEATHER;
            def.n_labels = 3;
        }
    }
    return kit_row_bound(body, title, id, &kit_store_settings, &def);
}

lv_obj_t *kit_row_setting(lv_obj_t *body, const char *title, cygm_setting_id_t id)
{
    return kit_row_setting_ex(body, title, id, NULL);
}

lv_obj_t *kit_row_nav(lv_obj_t *body, const char *title, kit_value_fn value, kit_open_fn open, void *ctx)
{
    kit_row_t *r = row_new(body, title, R_NAV, E_NONE, value != NULL);
    if (!r) {
        return NULL;
    }
    r->value_fn = value;
    r->fn = open;
    r->ctx = ctx;
    add_chevron(r);
    lv_obj_add_flag(r->obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(r->obj, row_click_cb, LV_EVENT_CLICKED, r);
    kit_row_refresh(r, true);
    return r->obj;
}

lv_obj_t *kit_row_action(lv_obj_t *body, const char *title, kit_open_fn fn, void *ctx, kit_hold_t hold)
{
    return kit_row_action_ex(body, title, fn, ctx, hold, NULL);
}

lv_obj_t *kit_row_action_ex(lv_obj_t *body, const char *title, kit_open_fn fn, void *ctx, kit_hold_t hold,
                            const char *card_body)
{
    kit_row_t *r = row_new(body, title, R_ACTION, E_NONE, hold != KIT_HOLD_NONE);
    if (!r) {
        return NULL;
    }
    if (card_body && hold == KIT_HOLD_CONFIRM) {
        const size_t n = strlen(card_body);
        r->card_body = lv_mem_alloc(n + 1);
        if (r->card_body) {
            memcpy(r->card_body, card_body, n + 1);
        }
    }
    r->fn = fn;
    r->ctx = ctx;
    r->hold_kind = hold;
    ui_set_text_color(r->title, COLOR_ACCENT_LIGHT);
    if (hold == KIT_HOLD_CONFIRM) {
        kit_set_dot_text(r->value, r->shown, sizeof(r->shown), "Hold for 2 seconds");
        make_hold(r, KIT_HOLD_FILL_MS);
    } else {
        lv_obj_add_flag(r->obj, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(r->obj, row_click_cb, LV_EVENT_CLICKED, r);
    }
    return r->obj;
}

lv_obj_t *kit_row_info(lv_obj_t *body, const char *title, kit_value_fn value)
{
    kit_row_t *r = row_new(body, title, R_INFO, E_NONE, value != NULL);
    if (!r) {
        return NULL;
    }
    r->value_fn = value;
    kit_row_refresh(r, true);
    return r->obj;
}

/* ---- choice list editor ---- */

typedef struct {
    cygm_setting_id_t id;
    const kit_store_t *store;
    int32_t pick, before;
    kit_row_opts_t o;                /* the labels, for the toast */
    char title[48];
} choice_t;

static void choice_delete(kit_page_t *p)
{
    lv_mem_free(p->state);
    p->state = NULL;
}

static void choice_commit(void *arg)
{
    kit_page_t *ed = arg;
    if (ed != kit_editor_active() || !ed->state) {
        return;
    }
    choice_t *c = ed->state;
    const cygm_setting_id_t id = c->id;
    const kit_store_t *store = c->store;
    const int32_t pick = c->pick, before = c->before;
    const kit_row_opts_t o = c->o;
    char title[sizeof(c->title)];
    memcpy(title, c->title, sizeof(title));
    kit_editor_done();
    const cygm_set_err_t err = kit_commit(id, store, pick, before, title, &o);
    printf("KIT choice id=%u -> %ld%s\n", (unsigned)id, (long)pick, err ? " refused" : "");
    if (err != CYGM_SET_OK) {
        kit_toast("Could not change that", NULL, NULL);
    }
}

static void choice_click_cb(lv_event_t *e)
{
    kit_page_t *ed = lv_event_get_user_data(e);
    choice_t *c = ed->state;
    if (!c) {
        return;
    }
    c->pick = (int32_t)(intptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    kit_defer(choice_commit, ed);
}

void kit_choice_open(const char *title, cygm_setting_id_t id, const kit_store_t *store, const char *const *labels,
                     uint8_t n)
{
    const cygm_setting_desc_t *d = store->desc ? store->desc(id) : NULL;
    if (!d) {
        return;
    }
    kit_page_t *ed = kit_screen_new(title, NULL, KIT_ED_CHOICE, true);
    if (!ed) {
        return;
    }
    choice_t *c = lv_mem_alloc(sizeof(*c));
    if (!c) {
        lv_obj_del(ed->scr);
        return;
    }
    memset(c, 0, sizeof(*c));
    c->id = id;
    c->store = store;
    c->pick = d->min;
    c->o.labels = labels;
    c->o.n_labels = n;
    kit_text_cut(c->title, sizeof(c->title), title);
    ed->state = c;
    ed->on_delete = choice_delete;
    int32_t cur = d->min;
    store->get(id, &cur);
    c->before = cur;
    for (int32_t v = d->min; v <= d->max; v++) {
        const int32_t i = v - d->min;
        char name[24];
        if (labels && i < n) {
            snprintf(name, sizeof(name), "%s", labels[i]);
        } else {
            snprintf(name, sizeof(name), "%ld", (long)v);
        }
        lv_obj_t *row = ui_plain(ed->body);
        lv_obj_set_size(row, LV_PCT(100), KIT_ROW_H);
        ui_glass_card(row);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        kit_no_focus(row);
        lv_obj_set_user_data(row, (void *)(intptr_t)v);
        lv_obj_add_event_cb(row, choice_click_cb, LV_EVENT_CLICKED, ed);
        lv_obj_t *l = ui_label(row, &lv_font_montserrat_16, COLOR_TEXT_WHITE, name);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, KIT_ROW_INSET, 0);
        /* Radio mark: a ring, filled when this is the stored value. */
        lv_obj_t *ring = ui_plain(row);
        lv_obj_set_size(ring, 22, 22);
        lv_obj_align(ring, LV_ALIGN_RIGHT_MID, -16, 0);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(ring, 2, 0);
        lv_obj_set_style_border_color(ring, lv_color_hex(v == cur ? COLOR_ACCENT_BLUE : COLOR_TEXT_GRAY), 0);
        lv_obj_set_style_border_opa(ring, LV_OPA_COVER, 0);
        if (v == cur) {
            lv_obj_t *dot = ui_plain(ring);
            lv_obj_set_size(dot, 10, 10);
            lv_obj_center(dot);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(dot, lv_color_hex(COLOR_ACCENT_BLUE), 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        }
    }
    kit_editor_show(ed);
    printf("KIT choice open id=%u options=%ld\n", (unsigned)id, (long)(d->max - d->min + 1));
}

/* ---- time picker editor ---- */

typedef struct {
    cygm_setting_id_t id;
    const kit_store_t *store;
    int32_t h, m, mstep, before;
    char title[48];
    lv_obj_t *big, *hval, *mval;
    lv_obj_t *btn[4];                /* hour -, hour +, minute -, minute + */
    int held;                        /* index of the held button, -1 none */
    kit_repeat_t rep;
    lv_timer_t *timer;
} timepick_t;

static void time_show(timepick_t *t)
{
    char buf[16];
    const bool h24 = kit_clock_24h();
    kit_fmt_minutes(t->h * 60 + t->m, h24, buf, sizeof(buf));
    ui_set_text(t->big, buf);
    if (h24) {
        snprintf(buf, sizeof(buf), "%02ld", (long)t->h);
    } else {
        snprintf(buf, sizeof(buf), "%ld %s", (long)(t->h % 12 ? t->h % 12 : 12), t->h >= 12 ? "PM" : "AM");
    }
    ui_set_text(t->hval, buf);
    snprintf(buf, sizeof(buf), "%02ld", (long)t->m);
    ui_set_text(t->mval, buf);
}

static void time_step(timepick_t *t, int idx, int n)
{
    const int dir = (idx & 1) ? +1 : -1;
    for (int i = 0; i < n; i++) {
        if (idx < 2) {
            t->h = kit_step(t->h, dir, 0, 23, 1);
        } else {
            t->m = kit_step(t->m, dir, 0, 60 - t->mstep, t->mstep);
        }
    }
    time_show(t);
}

static void time_timer_cb(lv_timer_t *tm)
{
    timepick_t *t = tm->user_data;
    if (t->held >= 0) {
        const int n = kit_repeat_tick(&t->rep, lv_tick_get());
        if (n > 0) {
            time_step(t, t->held, n);
        }
    }
}

static void time_btn_cb(lv_event_t *e)
{
    kit_page_t *ed = lv_event_get_user_data(e);
    timepick_t *t = ed->state;
    if (!t) {
        return;
    }
    lv_obj_t *b = lv_event_get_target(e);
    int idx = -1;
    for (int i = 0; i < 4; i++) {
        if (t->btn[i] == b) {
            idx = i;
        }
    }
    if (idx < 0) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    const uint32_t now = lv_tick_get();
    if (code == LV_EVENT_PRESSED) {
        kit_repeat_press(&t->rep, true, now);
        t->held = idx;
    } else if (code == LV_EVENT_RELEASED) {
        if (t->held == idx) {
            const int n = kit_repeat_release(&t->rep, now);
            t->held = -1;
            if (n > 0) {
                time_step(t, idx, n);
            }
        }
    } else if (code == LV_EVENT_PRESS_LOST) {
        kit_repeat_lost(&t->rep);
        t->held = -1;
    }
}

static void time_delete(kit_page_t *p)
{
    timepick_t *t = p->state;
    if (t) {
        if (t->timer) {
            lv_timer_del(t->timer);
        }
        lv_mem_free(t);
    }
    p->state = NULL;
}

static void time_commit(void *arg)
{
    kit_page_t *ed = arg;
    if (ed != kit_editor_active() || !ed->state) {
        return;
    }
    timepick_t *t = ed->state;
    const int32_t v = t->h * 60 + t->m, before = t->before;
    const cygm_setting_id_t id = t->id;
    const kit_store_t *store = t->store;
    char title[sizeof(t->title)];
    memcpy(title, t->title, sizeof(title));
    kit_editor_done();
    const cygm_set_err_t err = kit_commit(id, store, v, before, title, NULL);
    printf("KIT time id=%u -> %ld%s\n", (unsigned)id, (long)v, err ? " refused" : "");
    if (err != CYGM_SET_OK) {
        kit_toast("Could not change that", NULL, NULL);
    }
}

static void time_save_cb(lv_event_t *e)
{
    kit_defer(time_commit, lv_event_get_user_data(e));
}

static lv_obj_t *time_row(kit_page_t *ed, timepick_t *t, lv_coord_t y, const char *name, int first, lv_obj_t **val)
{
    lv_obj_t *row = ui_plain(ed->body);
    lv_obj_set_pos(row, KIT_BODY_PAD, y);
    lv_obj_set_size(row, UI_W - 2 * KIT_BODY_PAD, KIT_ROW_H + 8);
    ui_glass_card(row);
    lv_obj_t *l = ui_label(row, &lv_font_montserrat_16, COLOR_TEXT_WHITE, name);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, KIT_ROW_INSET, 0);
    lv_obj_t *plus = kit_button(row, LV_SYMBOL_PLUS, &lv_font_montserrat_20, CYGM_BTN_BG, COLOR_TEXT_WHITE);
    lv_obj_set_size(plus, 64, 52);
    lv_obj_align(plus, LV_ALIGN_RIGHT_MID, -6, 0);
    *val = ui_label(row, &lv_font_montserrat_24, COLOR_TEXT_WHITE, "");
    lv_obj_set_width(*val, 100);
    lv_obj_set_style_text_align(*val, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(*val, LV_ALIGN_RIGHT_MID, -6 - 64 - 6, 0);
    lv_obj_t *minus = kit_button(row, LV_SYMBOL_MINUS, &lv_font_montserrat_20, CYGM_BTN_BG, COLOR_TEXT_WHITE);
    lv_obj_set_size(minus, 64, 52);
    lv_obj_align(minus, LV_ALIGN_RIGHT_MID, -6 - 64 - 6 - 100 - 6, 0);
    t->btn[first] = minus;
    t->btn[first + 1] = plus;
    for (int i = first; i < first + 2; i++) {
        lv_obj_add_event_cb(t->btn[i], time_btn_cb, LV_EVENT_PRESSED, ed);
        lv_obj_add_event_cb(t->btn[i], time_btn_cb, LV_EVENT_RELEASED, ed);
        lv_obj_add_event_cb(t->btn[i], time_btn_cb, LV_EVENT_PRESS_LOST, ed);
    }
    return row;
}

void kit_time_open(const char *title, cygm_setting_id_t id, const kit_store_t *store)
{
    const cygm_setting_desc_t *d = store->desc ? store->desc(id) : NULL;
    if (!d) {
        return;
    }
    kit_page_t *ed = kit_screen_new(title, NULL, KIT_ED_TIME, false);
    if (!ed) {
        return;
    }
    timepick_t *t = lv_mem_alloc(sizeof(*t));
    if (!t) {
        lv_obj_del(ed->scr);
        return;
    }
    memset(t, 0, sizeof(*t));
    t->id = id;
    t->store = store;
    t->held = -1;
    t->mstep = (d->step > 0 && d->step < 60) ? d->step : 1;
    int32_t v = d->def;
    store->get(id, &v);
    t->before = v;
    kit_text_cut(t->title, sizeof(t->title), title);
    if (v < 0) {
        v = 0;
    }
    v %= 24 * 60;
    t->h = v / 60;
    t->m = (v % 60) / t->mstep * t->mstep;
    ed->state = t;
    ed->on_delete = time_delete;

    t->big = ui_label(ed->body, &lv_font_montserrat_40, COLOR_TEXT_WHITE, "");
    lv_obj_align(t->big, LV_ALIGN_TOP_MID, 0, 6);
    time_row(ed, t, 58, "Hour", 0, &t->hval);
    time_row(ed, t, 58 + KIT_ROW_H + 8 + 6, "Minute", 2, &t->mval);
    lv_obj_t *save = kit_button(ed->body, "Save", &lv_font_montserrat_20, COLOR_BTN_BLUE, COLOR_TEXT_WHITE);
    lv_obj_set_size(save, 200, 52);
    lv_obj_align(save, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_add_event_cb(save, time_save_cb, LV_EVENT_CLICKED, ed);
    t->timer = lv_timer_create(time_timer_cb, 50, t);
    time_show(t);
    kit_editor_show(ed);
    printf("KIT time open id=%u value=%ld step=%ld\n", (unsigned)id, (long)v, (long)t->mstep);
}

/* ---- the "what changed" toast (SET-2) ---- */

/* A change made on a settings row, off a wizard page, waits here until the service reports it
 * applied (cygm_setting_last_change()); then "<title> changed to <value>." with Undo, which puts back
 * the value from before the first change of the burst. Allocated on first use (PSRAM). */
typedef struct {
    kit_change_t c;
    cygm_setting_desc_t d;
    kit_row_opts_t o;
    const kit_store_t *store;
    char title[48];
} change_state_t;

static change_state_t *s_ch;

static void change_undo(void *ctx)
{
    (void)ctx;
    if (!s_ch) {
        return;
    }
    s_ch->c.active = false;
    const cygm_set_err_t err = s_ch->store->set(s_ch->c.id, s_ch->c.undo_v);
    printf("KIT undo id=%u -> %ld%s\n", (unsigned)s_ch->c.id, (long)s_ch->c.undo_v, err ? " refused" : "");
    /* An Undo says what it did; it takes no taps itself (nothing to undo an undo with). */
    char v[48], msg[160];
    if (err == CYGM_SET_OK) {
        fmt_value(&s_ch->d, &s_ch->o, s_ch->c.undo_v, v, sizeof(v));
        snprintf(msg, sizeof(msg), "%s is back to %s.", s_ch->title, v);
    } else {
        snprintf(msg, sizeof(msg), "Could not undo %s.", s_ch->title);
    }
    kit_toast_tagged(msg, NULL, NULL, s_ch->c.id);
    kit_refresh_soon();
}

void kit_change_forget(void)
{
    if (s_ch) {
        lv_mem_free(s_ch);
        s_ch = NULL;
    }
}

void kit_change_poll(void)
{
    if (!s_ch || !s_ch->c.active) {
        return;
    }
    cygm_setting_change_t last = {0};
    const bool have = s_ch->store->last_change && s_ch->store->last_change(&last);
    const int r = kit_change_check(&s_ch->c, have, last.id, last.new_i, last.seq, last.saved, lv_tick_get());
    if (r == KIT_CH_NONE || r == KIT_CH_WAIT || r == KIT_CH_DROP) {
        return;
    }
    char v[48], msg[160];
    fmt_value(&s_ch->d, &s_ch->o, last.new_i, v, sizeof(v));
    if (r == KIT_CH_SHOW) {
        /* On the large stepper an Undo would lie over its + key: its rows say what changed, text only. */
        const kit_page_t *front = kit_front_page();
        const bool quiet = front && front->quiet_toasts;
        snprintf(msg, sizeof(msg), "%s changed to %s.", s_ch->title, v);
        kit_toast_tagged(msg, quiet ? NULL : change_undo, NULL, s_ch->c.id);
    } else if (r == KIT_CH_BACK) {
        snprintf(msg, sizeof(msg), "%s is back to %s.", s_ch->title, v);
        kit_toast_tagged(msg, NULL, NULL, s_ch->c.id);
    } else {
        snprintf(msg, sizeof(msg), "Could not save %s.", s_ch->title);
        kit_toast_tagged(msg, NULL, NULL, s_ch->c.id);
    }
    printf("KIT change toast id=%u result=%d\n", (unsigned)s_ch->c.id, r);
}

cygm_set_err_t kit_commit(cygm_setting_id_t id, const kit_store_t *store, int32_t v, int32_t before,
                          const char *title, const kit_row_opts_t *o)
{
    const cygm_setting_desc_t *d = store->last_change && store->desc ? store->desc(id) : NULL;
    const kit_page_t *top = kit_top_page();
    const bool arm = d && d->type != CYGM_ST_STR && !(d->flags & CYGM_SF_READONLY) && !(top && top->opts.wizard);
    if (arm && !s_ch) {
        s_ch = lv_mem_alloc(sizeof(*s_ch));
        if (s_ch) {
            memset(s_ch, 0, sizeof(*s_ch));
        }
    }
    if (arm && s_ch) {
        cygm_setting_change_t last = {0};
        const uint32_t seq0 = store->last_change(&last) ? last.seq : 0;
        const bool burst = s_ch->c.id == id && (s_ch->c.active || kit_toast_tag() == id);
        kit_change_begin(&s_ch->c, id, before, seq0, lv_tick_get(), burst);
        s_ch->store = store;
        s_ch->d = *d;
        memset(&s_ch->o, 0, sizeof(s_ch->o));
        if (o) {
            s_ch->o = *o;
        }
        kit_text_cut(s_ch->title, sizeof(s_ch->title), title);
    }
    const cygm_set_err_t err = store->set(id, v);
    if (arm && s_ch) {
        if (err != CYGM_SET_OK) {
            s_ch->c.active = false;
        } else {
            kit_change_poll();   /* the fake service applies at once */
        }
    }
    return err;
}
