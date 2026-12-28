/*
 * The large stepper editor (kit_widgets.h): a page with the value between two 96 x 64 keys, a 32 px bar
 * for the screen's range drawing, a live sentence, Default and Save, then the screen's extras. The value
 * changes only on Save. A tap moves one step; a hold repeats after 0.5 s every 150 ms and from 1.5 s in
 * fast steps snapped to their multiples (kit_accel_*, kit_stepper_step). Bounds are asked again on every
 * press. Glucose follows the units setting; in mmol/L the cursor is the displayed tenth and a draft back
 * on the starting tenth stores the starting mg/dL exactly (kit_glucose_store).
 *
 * The value is a field unless the editor is a clock time (wrap) or the screen opts out: tapping it opens the kit's
 * keypad as a modal over this same screen (no screen of its own, so it works from the editor slot too). A typed
 * value only moves the draft, through the same bounds, refusal text and mmol/L rules as the keys.
 *
 * Below three pages the editor is a page of the stack. With three pages open it is hosted in the editor
 * slot above the stack instead (same layout, keys, Back question and toast), so a stepper opens from any
 * depth without raising KIT_DEPTH; it is refused only when another editor holds the slot.
 */
#include "kit_internal.h"
#include "kit_widgets.h"

#include <stdio.h>
#include <string.h>

#include "board_config.h"

#define STEPPER_MAGIC 0x4B535450u
#define KEY_W         96
#define KEY_H         64
#define VALUE_ROW_H   72
#define BAR_H         32
#define ACTION_W      150
#define ACTION_H      52
#define REPEAT_TICK   25
#define GLYPH_ROOM    30            /* the keyboard glyph's strip at the field's right */

typedef struct {
    uint32_t magic;
    kit_stepper_req_t r;
    char title[48];
    kit_page_t *page;
    bool mmol;
    int32_t start;                 /* the stored value the editor opened with */
    int32_t cursor;
    int32_t lo, hi, min_v, max_v;  /* cursor and stored bounds as of the last press */
    bool refused;
    char refused_txt[128];
    lv_obj_t *minus, *plus, *num, *unit, *bar, *sentence, *def_btn, *save_btn, *sw, *sw_word;
    lv_obj_t *field, *glyph, *hint;   /* the tappable value (NULL without the keypad) */
    kit_accel_t accel;
    int held_dir;
    lv_obj_t *held_key;
    lv_timer_t *timer;
} stepper_t;

/* A Save waiting until its setting is seen applied: then "<title> set to <value>." or "Could not save". */
static struct {
    kit_change_t c;
    const kit_store_t *store;
    int32_t v;
    char ok[128], fail[96];
} s_cf;

/* ---- the draft ---- */

static void bounds(stepper_t *s)
{
    s->min_v = s->r.min_of ? s->r.min_of(s->r.ctx) : s->r.min;
    s->max_v = s->r.max_of ? s->r.max_of(s->r.ctx) : s->r.max;
    if (s->max_v < s->min_v) {
        s->max_v = s->min_v;
    }
    if (s->r.glucose) {
        kit_glucose_bounds(s->min_v, s->max_v, s->mmol, &s->lo, &s->hi);
    } else {
        s->lo = s->min_v;
        s->hi = s->max_v;
    }
}

static int32_t cursor_of(const stepper_t *s, int32_t v)
{
    return s->r.glucose ? kit_glucose_cursor(v, s->mmol) : v;
}

static int32_t stored(const stepper_t *s)
{
    if (!s->r.glucose) {
        return s->cursor;
    }
    /* A tenth that shows the factory value stores it exactly, as the starting tenth stores the start. */
    if (s->mmol && s->r.def != KIT_NO_DEFAULT && s->cursor == cursor_of(s, s->r.def) &&
        s->cursor != cursor_of(s, s->start) && s->r.def >= s->min_v && s->r.def <= s->max_v) {
        return s->r.def;
    }
    return kit_glucose_store(s->cursor, s->mmol, s->start, s->min_v, s->max_v);
}

static bool dirty(const stepper_t *s)
{
    return kit_draft_dirty(stored(s), s->start);
}

/* The value as the editor shows it: number and unit, or the screen's own format. */
static void fmt(const stepper_t *s, int32_t v, char *num, size_t nn, char *unit, size_t un)
{
    unit[0] = '\0';
    if (s->r.format) {
        s->r.format(v, num, nn, s->r.ctx);
    } else if (s->r.glucose) {
        kit_fmt_glucose((int)v, s->mmol, num, nn);
        snprintf(unit, un, "%s", s->mmol ? "mmol/L" : "mg/dL");
    } else {
        snprintf(num, nn, "%ld", (long)v);
        snprintf(unit, un, "%s", s->r.unit ? s->r.unit : "");
    }
}

static void fmt_full(const stepper_t *s, int32_t v, char *out, size_t n)
{
    char num[32], unit[16];
    fmt(s, v, num, sizeof(num), unit, sizeof(unit));
    const char *sep = (unit[0] && unit[0] != ' ' && !s->r.format) ? " " : "";
    snprintf(out, n, "%s%s%s", num, sep, unit);
}

static void action_look(lv_obj_t *b, bool enabled, uint32_t on_bg)
{
    ui_set_bg(b, enabled ? on_bg : CYGM_PANEL_BG, LV_OPA_COVER);
    ui_set_text_color(lv_obj_get_child(b, 0), enabled ? COLOR_TEXT_WHITE : COLOR_TEXT_GRAY);
}

static void show(stepper_t *s)
{
    const int32_t v = stored(s);
    char num[32], unit[16];
    fmt(s, v, num, sizeof(num), unit, sizeof(unit));
    ui_set_text(s->num, num);
    ui_set_text(s->unit, unit);
    /* The number and its unit centred together between the keys. */
    lv_obj_update_layout(s->num);
    const lv_coord_t nw = lv_obj_get_width(s->num), uw = unit[0] ? lv_obj_get_width(s->unit) + 8 : 0;
    const lv_coord_t room = lv_obj_get_width(lv_obj_get_parent(s->num)) - (s->glyph ? GLYPH_ROOM : 0);
    const lv_coord_t x = (room - nw - uw) / 2;
    lv_obj_set_pos(s->num, x, (VALUE_ROW_H - lv_font_montserrat_40.line_height) / 2);
    lv_obj_set_pos(s->unit, x + nw + 8, (VALUE_ROW_H - lv_font_montserrat_40.line_height) / 2 +
                                            lv_font_montserrat_40.base_line - lv_font_montserrat_20.base_line +
                                            lv_font_montserrat_40.line_height - lv_font_montserrat_20.line_height);
    ui_set_hidden(s->unit, !unit[0]);
    if (s->hint) {
        ui_set_hidden(s->hint, dirty(s));
    }
    char line[128] = "";
    if (s->refused) {
        snprintf(line, sizeof(line), "%s", s->refused_txt);
    } else if (s->r.sentence) {
        s->r.sentence(v, line, sizeof(line), s->r.ctx);
    }
    ui_set_text(s->sentence, line);
    ui_set_text_color(s->sentence, s->refused ? COLOR_ORANGE : COLOR_TEXT_GRAY);
    if (s->r.on_draft) {
        s->r.on_draft(v, s->bar, s->r.ctx);
    }
    action_look(s->save_btn, dirty(s), COLOR_BTN_BLUE);
    if (s->def_btn) {
        action_look(s->def_btn, s->cursor != cursor_of(s, s->r.def), CYGM_BTN_BG);
    }
}

/* Why a value past a bound is refused: the screen's words ("Highest allowed: 170, because High is 180"), or
 * "Highest/Lowest allowed: <v>". */
static void refusal_text(const stepper_t *s, bool at_max, char *out, size_t n)
{
    const int32_t bound = at_max ? s->max_v : s->min_v;
    if (s->r.refused) {
        s->r.refused(bound, at_max, out, n, s->r.ctx);
    } else {
        char v[64];
        fmt_full(s, bound, v, sizeof(v));
        snprintf(out, n, "%s allowed: %s", at_max ? "Highest" : "Lowest", v);
    }
}

/* One step; false when refused at a bound (the reason replaces the sentence). */
static bool step(stepper_t *s, int dir, bool fast)
{
    const int32_t st = s->r.glucose ? KIT_GLU_STEP : s->r.step;
    const int32_t sf = s->r.glucose ? KIT_GLU_FAST : (s->r.step_fast > 0 ? s->r.step_fast : st);
    const kit_stepped_t res = kit_stepper_step(s->cursor, dir, fast, st, sf, s->lo, s->hi, s->r.wrap);
    if (res.refused) {
        refusal_text(s, res.at_max, s->refused_txt, sizeof(s->refused_txt));
        s->refused = true;
        printf("KIT stepper refused at the %s bound\n", res.at_max ? "upper" : "lower");
        show(s);
        return false;
    }
    s->cursor = res.cursor;
    s->refused = false;
    show(s);
    return true;
}

/* ---- keys ---- */

static void stop_repeat(stepper_t *s)
{
    if (s->timer) {
        lv_timer_del(s->timer);
        s->timer = NULL;
    }
}

static void repeat_cb(lv_timer_t *t)
{
    stepper_t *s = t->user_data;
    if (!kit_key_held(s->held_key)) {
        /* Released, slid off, or the alarm takeover holds the finger: no step nobody can see. The draft keeps
         * what was shown before; it is stored only by Save, so nothing is lost and nothing unseen is kept. */
        kit_accel_lost(&s->accel);
        stop_repeat(s);
        printf("KIT stepper repeat stopped: the key is no longer held\n");
        return;
    }
    uint32_t fast = 0;
    uint32_t slow = kit_accel_tick(&s->accel, lv_tick_get(), &fast);
    while (slow--) {
        if (!step(s, s->held_dir, false)) {
            kit_accel_lost(&s->accel);
            stop_repeat(s);
            return;
        }
    }
    while (fast--) {
        if (!step(s, s->held_dir, true)) {
            kit_accel_lost(&s->accel);
            stop_repeat(s);
            return;
        }
    }
}

static void key_cb(lv_event_t *e)
{
    stepper_t *s = lv_event_get_user_data(e);
    const int dir = lv_event_get_target(e) == s->plus ? +1 : -1;
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        bounds(s);   /* neighbours may have moved since the last press */
        kit_accel_press(&s->accel, lv_tick_get());
        s->held_dir = dir;
        s->held_key = lv_event_get_target(e);
        stop_repeat(s);
        s->timer = lv_timer_create(repeat_cb, REPEAT_TICK, s);
    } else if (code == LV_EVENT_RELEASED) {
        stop_repeat(s);
        if (kit_accel_release(&s->accel)) {
            step(s, dir, false);
        }
    } else if (code == LV_EVENT_PRESS_LOST) {
        stop_repeat(s);
        kit_accel_lost(&s->accel);
    }
}

static lv_obj_t *key(stepper_t *s, lv_obj_t *parent, const char *sym)
{
    lv_obj_t *k = kit_button(parent, sym, &lv_font_montserrat_28, CYGM_BTN_BG, COLOR_TEXT_WHITE);
    lv_obj_set_size(k, KEY_W, KEY_H);
    /* A hold on a key never scrolls the page. */
    lv_obj_clear_flag(k, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_event_cb(k, key_cb, LV_EVENT_PRESSED, s);
    lv_obj_add_event_cb(k, key_cb, LV_EVENT_RELEASED, s);
    lv_obj_add_event_cb(k, key_cb, LV_EVENT_PRESS_LOST, s);
    return k;
}

/* ---- the keypad over the value ---- */

static uint8_t int_digits(const stepper_t *s)
{
    if (s->r.glucose) {
        return s->mmol ? 2 : 3;
    }
    const int32_t a = s->max_v < 0 ? -s->max_v : s->max_v, b = s->min_v < 0 ? -s->min_v : s->min_v;
    return kit_int_digits(a > b ? a : b);
}

/* The keypad's OK: a value inside the current bounds and on the step grid becomes the draft (never stored);
 * anything else keeps the keypad open with the reason. */
static bool typed_ok(const char *text, char *msg, size_t n, void *ctx)
{
    stepper_t *s = ctx;
    if (!s || s->magic != STEPPER_MAGIC) {
        return true;
    }
    bounds(s);   /* the neighbours as they are now */
    int32_t c = 0;
    const int32_t st = s->r.glucose ? 1 : (s->r.step > 0 ? s->r.step : 1);
    kit_typed_t t = kit_typed_parse(text, s->r.glucose, s->mmol, int_digits(s), &c);
    if (t == KIT_TYPED_OK) {
        t = kit_typed_check(c, s->lo, s->hi, st, 0);
    }
    if (t != KIT_TYPED_OK) {
        switch (kit_typed_say(t)) {
        case KIT_SAY_BOUND:
            refusal_text(s, t == KIT_TYPED_ABOVE, msg, n);
            break;
        case KIT_SAY_STEP:
            snprintf(msg, n, "Use steps of %ld.", (long)st);
            break;
        default: {
            char a[32], ua[16], b[32], ub[16];
            fmt(s, s->min_v, a, sizeof(a), ua, sizeof(ua));
            fmt(s, s->max_v, b, sizeof(b), ub, sizeof(ub));
            snprintf(msg, n, "Type a value from %s to %s%s%s.", a, b, (ub[0] && ub[0] != ' ') ? " " : "", ub);
            break;
        }
        }
        return false;
    }
    s->cursor = c;
    s->refused = false;
    show(s);
    printf("KIT stepper typed: draft %ld\n", (long)stored(s));
    return true;
}

static void field_cb(lv_event_t *e)
{
    stepper_t *s = lv_event_get_user_data(e);
    if (!s || s->magic != STEPPER_MAGIC) {
        return;
    }
    bounds(s);
    char cur[32], unit[16], lo[32], ul[16], hi[32], uh[16], range[112];
    fmt(s, stored(s), cur, sizeof(cur), unit, sizeof(unit));
    fmt(s, s->min_v, lo, sizeof(lo), ul, sizeof(ul));
    fmt(s, s->max_v, hi, sizeof(hi), uh, sizeof(uh));
    const char *u = unit[0] == ' ' ? unit + 1 : unit;
    snprintf(range, sizeof(range), "From %s to %s%s%s", lo, hi, u[0] ? " " : "", u);
    const kit_numpad_req_t np = {
        .title = s->title, .initial = s->r.format ? "" : cur, .unit = s->r.format ? "" : u, .range = range,
        .glucose = s->r.glucose, .mmol = s->mmol, .max_int = int_digits(s), .ok = typed_ok, .ctx = s,
    };
    kit_numpad_open(&np);
}

/* ---- Default, Save, Back ---- */

/* The stepper is still the screen in front: the editor in the slot, or the top page with no editor. */
static bool live(const kit_page_t *p)
{
    const kit_page_t *ed = kit_editor_active();
    return p && (ed ? p == ed : p == kit_top_page());
}

/* Closes the stepper without on_back: the slot returns to the page under it, a page pops. */
static void stepper_close(kit_page_t *p)
{
    if (p == kit_editor_active()) {
        kit_editor_done();
    } else {
        kit_page_close();
    }
}

bool kit_stepper_confirm_pending(void)
{
    return s_cf.c.active;
}

void kit_stepper_forget(void)
{
    if (s_cf.c.active) {
        printf("KIT stepper save confirmation dropped: no page left\n");
    }
    s_cf.c.active = false;
}

void kit_stepper_poll(void)
{
    if (!s_cf.c.active) {
        return;
    }
    cygm_setting_change_t last = {0};
    const bool have = s_cf.store->last_change && s_cf.store->last_change(&last);
    const int res = kit_change_check(&s_cf.c, have, last.id, last.new_i, last.seq, last.saved, lv_tick_get());
    if (res == KIT_CH_NONE || res == KIT_CH_WAIT) {
        return;
    }
    bool ok = res == KIT_CH_SHOW || res == KIT_CH_BACK;
    if (res == KIT_CH_DROP) {
        /* Not seen as the last change in time (a group may report another of its ids): believe the cache. */
        int32_t now;
        ok = s_cf.store->get(s_cf.c.id, &now) && now == s_cf.v;
    }
    printf("KIT stepper save %s id=%u\n", ok ? "applied" : "not applied", (unsigned)s_cf.c.id);
    kit_toast(ok ? s_cf.ok : s_cf.fail, NULL, NULL);
}

static void do_save(void *arg)
{
    kit_page_t *p = arg;
    if (!live(p) || !p->state) {
        return;
    }
    stepper_t *s = p->state;
    if (s->magic != STEPPER_MAGIC || !dirty(s) || !s->r.on_save) {
        return;
    }
    const int32_t v = stored(s), start = s->start;
    const cygm_setting_id_t id = s->r.setting;
    const kit_store_t *st = NULL;
    if (id) {
        st = kit_gallery_store_of(id);
        if (!st) {
            st = &kit_store_settings;
        }
    }
    cygm_setting_change_t last = {0};
    const uint32_t seq0 = (st && st->last_change && st->last_change(&last)) ? last.seq : 0;
    if (!s->r.on_save(v, s->r.ctx)) {
        printf("KIT stepper save refused by the screen\n");
        return;
    }
    char val[64], ok[128], fail[96];
    fmt_full(s, v, val, sizeof(val));
    snprintf(ok, sizeof(ok), "%s set to %s.", s->title, val);
    snprintf(fail, sizeof(fail), "Could not save %s.", s->title);
    printf("KIT stepper saved %ld\n", (long)v);
    stepper_close(p);   /* frees s */
    /* Text only: an Undo here would lie over the next control (the + key, the tile below); the stepper's own
     * Back question and the value on the page below cover a change of mind. */
    if (!st) {
        kit_toast(ok, NULL, NULL);
        return;
    }
    s_cf.store = st;
    s_cf.v = v;
    memcpy(s_cf.ok, ok, sizeof(s_cf.ok));
    memcpy(s_cf.fail, fail, sizeof(s_cf.fail));
    kit_change_begin(&s_cf.c, id, start, seq0, lv_tick_get(), false);
    kit_stepper_poll();   /* a store that applies at once is confirmed now */
    if (s_cf.c.active && !kit_front_page()) {
        kit_stepper_forget();   /* no kit page, no kit timer: nothing would show it */
    }
}

static void do_discard(void *arg)
{
    if (live(arg)) {
        printf("KIT stepper discarded\n");
        stepper_close(arg);
    }
}

static void save_cb(lv_event_t *e)
{
    stepper_t *s = lv_event_get_user_data(e);
    if (dirty(s)) {
        kit_defer(do_save, s->page);
    }
}

static void default_cb(lv_event_t *e)
{
    stepper_t *s = lv_event_get_user_data(e);
    bounds(s);
    int32_t c = cursor_of(s, s->r.def);
    c = c < s->lo ? s->lo : c > s->hi ? s->hi : c;
    s->cursor = c;
    s->refused = false;
    show(s);
}

/* Back: no change closes at once; a changed draft asks first. */
static bool back_guard(void *ctx)
{
    stepper_t *s = ctx;
    if (!dirty(s)) {
        return true;
    }
    char body[200];
    char na[32], ua[16], nb[32], ub[16];
    fmt(s, s->start, na, sizeof(na), ua, sizeof(ua));
    fmt(s, stored(s), nb, sizeof(nb), ub, sizeof(ub));
    if (!s->r.format && !strcmp(ua, ub)) {
        /* "Low: 180 to 181 mg/dL": the unit once, at the end. */
        snprintf(body, sizeof(body), "%s: %s to %s%s%s", s->title, na, nb, (ub[0] && ub[0] != ' ') ? " " : "", ub);
    } else {
        char fa[64], fb[64];
        fmt_full(s, s->start, fa, sizeof(fa));
        fmt_full(s, stored(s), fb, sizeof(fb));
        snprintf(body, sizeof(body), "%s: %s to %s", s->title, fa, fb);
    }
    kit_choice_card("Save changes?", body, "Save", "Discard", do_save, do_discard, s->page);
    return false;
}

/* ---- header switch ---- */

static void switch_cb(lv_event_t *e)
{
    stepper_t *s = lv_event_get_user_data(e);
    if (s->r.switch_get && s->r.switch_set) {
        s->r.switch_set(!s->r.switch_get(s->r.ctx), s->r.ctx);
    }
}

static void refresh(void *ctx, bool force)
{
    (void)force;
    stepper_t *s = ctx;
    if (s->sw && s->r.switch_get) {
        const bool on = s->r.switch_get(s->r.ctx);
        ui_set_text(s->sw_word, on ? "On" : "Off");
        if (lv_obj_has_state(s->sw, LV_STATE_CHECKED) != on) {
            if (on) {
                lv_obj_add_state(s->sw, LV_STATE_CHECKED);
            } else {
                lv_obj_clear_state(s->sw, LV_STATE_CHECKED);
            }
            show(s);   /* the sentence says what the switch means */
        }
    }
}

static void page_delete(kit_page_t *p)
{
    stepper_t *s = p->state;
    if (s) {
        stop_repeat(s);
        s->magic = 0;
        lv_mem_free(s);
    }
    p->state = NULL;
}

lv_obj_t *kit_stepper_open(const kit_stepper_req_t *r)
{
    if (!r) {
        return NULL;
    }
    stepper_t *s = lv_mem_alloc(sizeof(*s));
    if (!s) {
        printf("KIT stepper alloc failed\n");
        return NULL;
    }
    memset(s, 0, sizeof(*s));
    s->magic = STEPPER_MAGIC;
    s->r = *r;
    kit_text_cut(s->title, sizeof(s->title), r->title);
    s->r.title = s->title;
    s->mmol = r->glucose && kit_units_mmol();
    s->start = r->value;
    const kit_page_opts_t o = {.back_guard = back_guard, .ctx = s};
    kit_page_t *p = NULL;
    lv_obj_t *body = NULL;
    if (kit_depth() < KIT_DEPTH) {
        body = kit_page_open(s->title, &o);
        p = body ? kit_top_page() : NULL;
    } else if (kit_editor_active()) {
        printf("KIT stepper not opened: the editor slot is taken\n");
    } else {
        p = kit_screen_new(s->title, &o, KIT_ED_STEPPER, true);
        if (p) {
            kit_editor_show(p);
            body = p->body;
        }
    }
    if (!body) {
        lv_mem_free(s);
        return NULL;
    }
    s->page = p;
    p->state = s;
    p->on_delete = page_delete;
    p->quiet_toasts = true;
    bounds(s);
    s->cursor = cursor_of(s, s->start);

    /* Header: the switch or the fixed word, at the right. */
    if (r->has_switch || r->fixed_state) {
        lv_obj_set_width(p->title, UI_W - (KIT_BACK_W + 4) - 100);
    }
    if (r->has_switch) {
        lv_obj_t *hit = ui_plain(p->header);
        lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
        kit_no_focus(hit);
        lv_obj_set_size(hit, 96, KIT_HEADER_H);
        lv_obj_set_ext_click_area(hit, KIT_HIT_EXT);
        lv_obj_align(hit, LV_ALIGN_RIGHT_MID, -4, 0);
        /* The word beside the switch: its position alone does not say on or off. */
        s->sw_word = ui_label(hit, &lv_font_montserrat_16, COLOR_TEXT_WHITE, "");
        lv_obj_align(s->sw_word, LV_ALIGN_LEFT_MID, 2, 0);
        s->sw = lv_switch_create(hit);
        kit_style_switch(s->sw);
        lv_obj_clear_flag(s->sw, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CHECKABLE);
        kit_no_focus(s->sw);
        lv_obj_align(s->sw, LV_ALIGN_RIGHT_MID, -4, 0);
        lv_obj_add_event_cb(hit, switch_cb, LV_EVENT_CLICKED, s);
    } else if (r->fixed_state) {
        lv_obj_t *w = ui_label(p->header, &lv_font_montserrat_16, COLOR_TEXT_GRAY, r->fixed_state);
        lv_obj_align(w, LV_ALIGN_RIGHT_MID, -12, 0);
    }

    /* The value row. */
    lv_obj_t *row = ui_plain(body);
    lv_obj_set_size(row, LV_PCT(100), VALUE_ROW_H);
    s->minus = key(s, row, LV_SYMBOL_MINUS);
    lv_obj_align(s->minus, LV_ALIGN_LEFT_MID, 0, 0);
    s->plus = key(s, row, LV_SYMBOL_PLUS);
    lv_obj_align(s->plus, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_t *mid = ui_plain(row);
    lv_obj_set_size(mid, UI_W - KIT_BODY_PAD - KIT_BODY_PAD_R - 2 * KEY_W - 16, VALUE_ROW_H);
    lv_obj_align(mid, LV_ALIGN_CENTER, 0, 0);
    s->num = ui_label(mid, &lv_font_montserrat_40, COLOR_TEXT_WHITE, "");
    s->unit = ui_label(mid, &lv_font_montserrat_20, COLOR_TEXT_GRAY, "");
    if (!r->wrap && !r->no_keypad) {
        /* The value is a field: an edge of 3:1 or more and a keyboard glyph say it can be typed into. */
        s->field = mid;
        lv_obj_add_flag(mid, LV_OBJ_FLAG_CLICKABLE);
        kit_no_focus(mid);
        lv_obj_set_style_border_color(mid, lv_color_hex(COLOR_TEXT_GRAY), 0);
        lv_obj_set_style_border_width(mid, 2, 0);
        lv_obj_set_style_border_opa(mid, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(mid, 10, 0);
        lv_obj_add_event_cb(mid, field_cb, LV_EVENT_CLICKED, s);
        lv_font_glyph_dsc_t g;
        if (lv_font_get_glyph_dsc(&lv_font_montserrat_16, &g, 0xF11C, 0) && g.adv_w > 0) {
            s->glyph = ui_label(mid, &lv_font_montserrat_16, COLOR_TEXT_GRAY, LV_SYMBOL_KEYBOARD);
            lv_obj_align(s->glyph, LV_ALIGN_RIGHT_MID, -10, 0);
        } else {
            s->hint = ui_label(mid, &lv_font_montserrat_12, COLOR_TEXT_GRAY, "tap to type");
            lv_obj_align(s->hint, LV_ALIGN_BOTTOM_MID, 0, -2);
        }
    }

    if (r->has_bar) {
        s->bar = ui_plain(body);
        lv_obj_set_size(s->bar, LV_PCT(100), BAR_H);
    }
    s->sentence = ui_label(body, &lv_font_montserrat_16, COLOR_TEXT_GRAY, "");
    lv_label_set_long_mode(s->sentence, LV_LABEL_LONG_DOT);
    lv_obj_set_size(s->sentence, LV_PCT(100), 2 * lv_font_montserrat_16.line_height);

    lv_obj_t *keys = ui_plain(body);
    lv_obj_set_size(keys, LV_PCT(100), ACTION_H + 4);
    if (r->def != KIT_NO_DEFAULT) {
        s->def_btn = kit_button(keys, "Default", &lv_font_montserrat_20, CYGM_BTN_BG, COLOR_TEXT_WHITE);
        lv_obj_set_size(s->def_btn, ACTION_W, ACTION_H);
        lv_obj_align(s->def_btn, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_add_event_cb(s->def_btn, default_cb, LV_EVENT_CLICKED, s);
    }
    s->save_btn = kit_button(keys, "Save", &lv_font_montserrat_20, COLOR_BTN_BLUE, COLOR_TEXT_WHITE);
    lv_obj_set_size(s->save_btn, ACTION_W, ACTION_H);
    lv_obj_align(s->save_btn, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(s->save_btn, save_cb, LV_EVENT_CLICKED, s);

    if (r->build_extras) {
        r->build_extras(body, r->ctx);
    }
    kit_add_refresher(row, refresh, s);
    refresh(s, true);
    show(s);
    printf("KIT stepper open glucose=%d mmol=%d bounds=%ld-%ld in=%s keypad=%d\n", r->glucose, s->mmol,
           (long)s->min_v, (long)s->max_v, p->editor ? "slot" : "page", s->field != NULL);
    return body;
}
