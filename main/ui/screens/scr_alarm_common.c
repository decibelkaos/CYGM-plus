/*
 * Shared pieces of the alarm settings screens: reading the settings, pages with their own state
 * and timer, text cards, flow records, changes and toasts, the switch and Save the editors share,
 * the shared rows and the test-alarm tracker. Spec D.3; scr_alarm_ui.h.
 */
#include "scr_alarm_ui.h"

#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "board_config.h"
#include "scr_tone.h"

/* ---- settings ---- */

static bool get(cygm_setting_id_t id, int32_t *out)
{
    int32_t v;
    if (!id) {
        return true;   /* a setting the alarm does not have */
    }
    if (!cygm_setting_get_i(id, &v)) {
        return false;
    }
    *out = v;
    return true;
}

bool almui_read(almui_vals_t *v)
{
    bool ok = true;
    int32_t b = v->mmol;
    ok &= get(CYGM_SETTING_DISPLAY_UNITS_MMOL, &b);
    v->mmol = b != 0;
    b = v->h24;
    ok &= get(CYGM_SETTING_DISPLAY_CLOCK_24H, &b);
    v->h24 = b != 0;
    for (int t = 0; t < ALMUI_T_COUNT; t++) {
        const almui_tier_def_t *d = &almui_tiers[t];
        almui_tier_vals_t *tv = &v->tier[t];
        ok &= get(d->on, &tv->on);
        ok &= get(d->mgdl, &tv->mgdl);
        ok &= get(d->sound, &tv->sound);
        ok &= get(d->tone, &tv->tone);
        ok &= get(d->volume, &tv->volume);
        ok &= get(d->keep, &tv->keep);
        ok &= get(d->flash, &tv->flash);
    }
    ok &= get(CYGM_SETTING_ALARM_QUIET_ON, &v->quiet_on);
    ok &= get(CYGM_SETTING_ALARM_QUIET_START, &v->quiet_start);
    ok &= get(CYGM_SETTING_ALARM_QUIET_END, &v->quiet_end);
    ok &= get(CYGM_SETTING_ALARM_SNOOZE_MIN, &v->snooze_min);
    ok &= get(CYGM_SETTING_ALARM_REPEAT_AFTER_MIN, &v->repeat_min);
    ok &= get(CYGM_SETTING_ALARM_ESCALATE_ON, &v->esc_on);
    ok &= get(CYGM_SETTING_ALARM_ESCALATE_STEP_MIN, &v->esc_step);
    ok &= get(CYGM_SETTING_ALARM_ESCALATE_MAX, &v->esc_max);
    ok &= get(CYGM_SETTING_ALARM_GAP_ON, &v->gap_on);
    ok &= get(CYGM_SETTING_ALARM_GAP_MIN, &v->gap_min);
    ok &= get(CYGM_SETTING_ALARM_GAP_TONE, &v->gap_tone);
    ok &= get(CYGM_SETTING_ALARM_GAP_VOLUME, &v->gap_volume);
    ok &= get(CYGM_SETTING_ALARM_GAP_NIGHT_AUDIBLE_MIN, &v->gap_night);
    ok &= get(CYGM_SETTING_ALARM_PREDICT_ON, &v->predict_on);
    ok &= get(CYGM_SETTING_ALARM_PREDICT_HORIZON, &v->predict_horizon);
    ok &= get(CYGM_SETTING_ALARM_PREDICT_SOUND, &v->predict_sound);
    ok &= get(CYGM_SETTING_ALARM_PREDICT_TONE, &v->predict_tone);
    ok &= get(CYGM_SETTING_ALARM_PREDICT_VOLUME, &v->predict_volume);
    ok &= get(CYGM_SETTING_ALARM_UNATTENDED_ON, &v->unattended_on);
    return ok;
}

bool almui_fresh(almui_vals_t *v)
{
    static almui_vals_t snap;
    static bool started;
    if (!started) {
        almui_vals_defaults(&snap);
        started = true;
    }
    const bool ok = almui_read(&snap);
    *v = snap;
    return ok;
}

/* ---- the screens this track owns ---- */

#define ALMUI_OWNED 8
static const lv_obj_t *s_owned[ALMUI_OWNED];

static void owned_delete(lv_event_t *e)
{
    const lv_obj_t *scr = lv_event_get_user_data(e);
    for (int i = 0; i < ALMUI_OWNED; i++) {
        if (s_owned[i] == scr) {
            s_owned[i] = NULL;
        }
    }
}

void almui_own(lv_obj_t *body)
{
    if (!body) {
        return;
    }
    lv_obj_t *scr = lv_obj_get_screen(body);
    for (int i = 0; i < ALMUI_OWNED; i++) {
        if (!s_owned[i]) {
            s_owned[i] = scr;
            lv_obj_add_event_cb(body, owned_delete, LV_EVENT_DELETE, scr);
            return;
        }
    }
}

bool almui_owns(const lv_obj_t *scr)
{
    for (int i = 0; scr && i < ALMUI_OWNED; i++) {
        if (s_owned[i] == scr) {
            return true;
        }
    }
    return false;
}

/* ---- pages ---- */

static void page_timer_cb(lv_timer_t *t)
{
    almui_page_t *p = t->user_data;
    if (p->tick) {
        p->tick(p);
    }
}

static void page_delete_cb(lv_event_t *e)
{
    almui_page_t *p = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != p->body) {
        return;
    }
    if (p->timer) {
        lv_timer_del(p->timer);
        p->timer = NULL;
    }
    if (p->gone) {
        p->gone(p);
    }
    lv_mem_free(p);
}

almui_page_t *almui_page_open(const char *title, const kit_page_opts_t *o, size_t size, almui_page_fn tick,
                              almui_page_fn gone)
{
    almui_page_t *p = lv_mem_alloc(size);
    if (!p) {
        printf("ALMUI page alloc failed\n");
        return NULL;
    }
    memset(p, 0, size);
    almui_fresh(&p->vals);
    lv_obj_t *body = kit_page_open(title, o);
    if (!body) {
        lv_mem_free(p);
        return NULL;
    }
    p->body = body;
    p->tick = tick;
    p->gone = gone;
    almui_page_sync(p);
    almui_own(body);
    lv_obj_add_event_cb(body, page_delete_cb, LV_EVENT_DELETE, p);
    p->timer = lv_timer_create(page_timer_cb, ALMUI_TICK_MS, p);
    return p;
}

bool almui_page_sync(almui_page_t *p)
{
    const uint32_t seq = cygm_settings_seq();
    if (p->synced && seq == p->seq) {
        return false;
    }
    /* A read that misses keeps the field; the page is synced only once a read finds every setting. */
    if (almui_read(&p->vals)) {
        p->seq = seq;
        p->synced = true;
    }
    return true;
}

bool almui_page_active(const almui_page_t *p)
{
    return p && p->body && lv_obj_get_screen(p->body) == lv_scr_act();
}

lv_obj_t *almui_text_card(lv_obj_t *body, const lv_font_t *font, uint32_t rgb, const char *text)
{
    lv_obj_t *c = ui_plain(body);
    ui_glass_card(c);
    lv_obj_set_width(c, LV_PCT(100));
    lv_obj_set_height(c, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(c, 14, 0);
    lv_obj_set_style_pad_ver(c, 10, 0);
    lv_obj_t *l = ui_label(c, font, rgb, text);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, LV_PCT(100));
    return l;
}

void almui_info_card(lv_obj_t *body, const char *title, const char *text)
{
    lv_obj_t *c = ui_plain(body);
    ui_glass_card(c);
    lv_obj_set_width(c, LV_PCT(100));
    lv_obj_set_height(c, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(c, 14, 0);
    lv_obj_set_style_pad_ver(c, 10, 0);
    lv_obj_set_style_pad_row(c, 6, 0);
    lv_obj_set_layout(c, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_t *t = ui_label(c, &lv_font_montserrat_16, COLOR_TEXT_WHITE, title);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(t, LV_PCT(100));
    lv_obj_t *l = ui_label(c, &lv_font_montserrat_14, COLOR_TEXT_GRAY, text);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, LV_PCT(100));
}

void almui_heading(lv_obj_t *body, const char *text)
{
    lv_obj_t *h = ui_label(body, &lv_font_montserrat_14, COLOR_ACCENT_LIGHT, text);
    lv_obj_set_width(h, LV_PCT(100));
    lv_obj_set_style_pad_top(h, 6, 0);
    lv_obj_set_style_pad_left(h, 4, 0);
}

void almui_defer(void (*fn)(void *), void *arg)
{
    lv_async_call(fn, arg);
}

lv_obj_t *almui_button(lv_obj_t *parent, const char *txt, lv_coord_t w, lv_coord_t h, uint32_t bg, uint32_t fg)
{
    lv_obj_t *b = ui_plain(parent);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(b, lv_color_mix(lv_color_hex(CYGM_EDGE), lv_color_hex(bg), CYGM_EDGE_OPA), 0);
    lv_obj_set_style_border_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_t *l = ui_label(b, &lv_font_montserrat_16, fg, txt);
    lv_obj_center(l);
    return b;
}

/* ---- flows ---- */

void almui_flow_keep(almui_flow_t *f, const ui_flow_t *flow)
{
    memset(f, 0, sizeof(*f));
    if (flow) {
        f->flow = *flow;
        f->set = true;
    }
}

void almui_flow_exit(almui_flow_t *f, int result)
{
    if (!f->set) {
        return;
    }
    f->set = false;
    printf("ALMUI flow exit %d\n", result);
    if (f->flow.on_exit) {
        f->flow.on_exit(result, f->flow.ctx);
    }
}

static void flow_back(void *ctx) { almui_flow_exit(ctx, UI_FLOW_BACK); }
static void flow_next(void *ctx) { almui_flow_exit(ctx, UI_FLOW_NEXT); }
static void flow_skip(void *ctx) { almui_flow_exit(ctx, UI_FLOW_SKIP); }

kit_page_opts_t almui_flow_opts(almui_flow_t *f)
{
    return (kit_page_opts_t){
        .wizard = f->set && f->flow.wizard,
        .on_back = flow_back,
        .on_next = flow_next,
        .on_skip = flow_skip,
        .ctx = f,
    };
}

/* ---- the test alarm ---- */

void almui_test_start(almui_test_t *t, cygm_alarm_kind_t kind)
{
    t->kind = kind;
    t->reason = 0;
    t->misses = 0;
    t->t0 = lv_tick_get();
    t->ticket = cygm_alarm_test((int)kind);
    t->phase = t->ticket ? ALMUI_TEST_RUNNING : ALMUI_TEST_BUSY;
    printf("ALMUI test kind=%d ticket=%u%s\n", (int)kind, (unsigned)t->ticket, t->ticket ? "" : " (busy)");
}

bool almui_test_poll(almui_test_t *t)
{
    if (t->phase != ALMUI_TEST_RUNNING || !t->ticket) {
        return false;
    }
    cygm_op_status_t st;
    if (!cygm_op_status(t->ticket, &st)) {
        /* A lock miss, or the slot already holds a later ticket: after 2 s of misses the test
         * this page started is over, whatever its outcome was. */
        if (++t->misses < 8) {
            return false;
        }
        st.state = CYGM_OP_OK;
        st.reason = 0;
    } else {
        t->misses = 0;
    }
    if (st.state == CYGM_OP_OK) {
        t->phase = ALMUI_TEST_DONE;
    } else if (st.state == CYGM_OP_FAILED) {
        t->phase = ALMUI_TEST_FAILED;
        t->reason = st.reason;
    } else {
        return false;
    }
    printf("ALMUI test kind=%d ticket=%u %s reason=%u\n", (int)t->kind, (unsigned)t->ticket,
           t->phase == ALMUI_TEST_DONE ? "ended" : "failed", (unsigned)t->reason);
    return true;
}

/* ---- changes ---- */

static cygm_set_err_t write_group(const cygm_setting_id_t *ids, const int32_t *vals, size_t n)
{
    return n == 1 ? cygm_setting_set_i(ids[0], vals[0]) : cygm_settings_set_group(ids, vals, n);
}

/* A change's toast waits until the service reports the last setting of the group applied (the settings
 * service's last change, as the kit's rows wait), and says so if it was not saved. One at a time: a newer
 * change takes the place of one still waiting. */
#define CHANGE_WAIT_MS 3000

static struct {
    lv_timer_t       *timer;
    const lv_obj_t   *scr;     /* the screen the change was made on; the toast shows only there */
    cygm_setting_id_t id;      /* the last id written */
    int32_t           v;
    uint32_t          seq0;    /* the last change's seq before the write */
    uint32_t          t0;
    char              text[96];
} s_pend;

static void pend_end(const char *text)
{
    if (s_pend.timer) {
        lv_timer_del(s_pend.timer);
        s_pend.timer = NULL;
    }
    if (text && lv_scr_act() == s_pend.scr) {
        kit_toast(text, NULL, NULL);
    }
}

static void pend_tick(lv_timer_t *t)
{
    (void)t;
    cygm_setting_change_t c;
    if (cygm_setting_last_change(&c) && c.seq != s_pend.seq0 && c.id == s_pend.id) {
        printf("ALMUI change id=%u applied%s\n", (unsigned)c.id, c.saved && c.new_i == s_pend.v ? "" : " (not saved)");
        pend_end(c.saved && c.new_i == s_pend.v ? s_pend.text : "Could not save that change.");
        return;
    }
    if (lv_tick_elaps(s_pend.t0) >= CHANGE_WAIT_MS) {
        printf("ALMUI change id=%u not seen applied\n", (unsigned)s_pend.id);
        pend_end("Could not save that change.");
    }
}

bool almui_change(const char *text, const cygm_setting_id_t *ids, const int32_t *vals, size_t n)
{
    if (n == 0 || n > ALMUI_CHANGE_MAX) {
        return false;
    }
    bool same = true;
    for (size_t i = 0; i < n; i++) {
        int32_t old;
        same = same && cygm_setting_get_i(ids[i], &old) && old == vals[i];
    }
    if (same) {
        return true;   /* already so: nothing to write */
    }
    cygm_setting_change_t before;
    const uint32_t seq0 = cygm_setting_last_change(&before) ? before.seq : 0;
    const cygm_set_err_t err = write_group(ids, vals, n);
    printf("ALMUI change id=%u n=%u%s\n", (unsigned)ids[0], (unsigned)n, err ? " refused" : "");
    if (err != CYGM_SET_OK) {
        kit_toast("Could not save that change.", NULL, NULL);
        return false;
    }
    pend_end(NULL);
    s_pend.scr = lv_scr_act();
    s_pend.id = ids[n - 1];
    s_pend.v = vals[n - 1];
    s_pend.seq0 = seq0;
    s_pend.t0 = lv_tick_get();
    snprintf(s_pend.text, sizeof(s_pend.text), "%s", text);
    s_pend.timer = lv_timer_create(pend_tick, 50, NULL);
    return true;
}

bool almui_save(cygm_setting_id_t id, int32_t v)
{
    const cygm_set_err_t err = cygm_setting_set_i(id, v);
    printf("ALMUI saved id=%u -> %ld%s\n", (unsigned)id, (long)v, err ? " refused" : "");
    if (err != CYGM_SET_OK) {
        kit_toast("Could not save that change.", NULL, NULL);
        return false;
    }
    return true;
}

/* ---- the switch of an alarm ---- */

static bool switch_on_now(const almui_switch_t *s)
{
    almui_vals_t v;
    almui_fresh(&v);
    if (s->tier < ALMUI_T_COUNT) {
        return almui_tier_alerting(&v, s->tier);
    }
    switch (s->on) {
    case CYGM_SETTING_ALARM_GAP_ON: return v.gap_on != 0;
    case CYGM_SETTING_ALARM_PREDICT_ON: return v.predict_on != 0;
    case CYGM_SETTING_ALARM_ESCALATE_ON: return v.esc_on != 0;
    default: return true;
    }
}

static void switch_write(const almui_switch_t *s, bool on)
{
    char msg[64];
    snprintf(msg, sizeof(msg), "%s changed to %s.", s->name, on ? "On" : "Off");
    if (on && s->tier < ALMUI_T_COUNT) {
        /* On means alerting: a tier left at no sound or screen comes back with both. */
        const almui_tier_def_t *d = &almui_tiers[s->tier];
        almui_vals_t v;
        almui_fresh(&v);
        if (!v.tier[s->tier].sound && !v.tier[s->tier].flash) {
            const cygm_setting_id_t ids[3] = {d->on, d->sound, d->flash};
            const int32_t vals[3] = {1, 1, 1};
            almui_change(msg, ids, vals, 3);
            return;
        }
    }
    const int32_t val = on;
    almui_change(msg, &s->on, &val, 1);
}

static void switch_off_yes(void *ctx)
{
    switch_write(ctx, false);
}

bool almui_switch_get(void *ctx)
{
    return switch_on_now(ctx);
}

void almui_switch_set(bool on, void *ctx)
{
    const almui_switch_t *s = ctx;
    if (on || !s->off_text) {
        switch_write(s, on);
        return;
    }
    char title[48], body[200];
    snprintf(title, sizeof(title), "Turn off %s?", s->name);
    s->off_text(s, body, sizeof(body));
    printf("ALMUI asks before turning %s off\n", s->name);
    /* Keep on is the safe answer: the primary style, and what Back does. */
    kit_choice_card_ex(title, body, "Turn off", "Keep on", switch_off_yes, NULL, ctx, true);
}

/* ---- the rows the editors share ---- */

static void tone_value(char *out, size_t n, void *ctx)
{
    const almui_sound_t *s = ctx;
    int32_t tone = -1;
    if (!cygm_setting_get_i(s->tone, &tone)) {
        out[0] = '\0';
        return;
    }
    snprintf(out, n, "%s", almui_tone_name(tone));
}

static void tone_open(void *ctx)
{
    const almui_sound_t *s = ctx;
    char title[32];
    snprintf(title, sizeof(title), "%s tone", s->name);
    scr_tone_open(title, s->tone, s->volume, 100);
}

void almui_row_tone(lv_obj_t *body, const almui_sound_t *s)
{
    kit_row_nav(body, "Tone", tone_value, tone_open, (void *)s);
}

/* ---- chips that follow their setting ---- */

typedef struct {
    lv_obj_t   *row;
    lv_timer_t *timer;
    int8_t    (*selected)(void *ctx);
    void       *ctx;
} follow_t;

/* Every tick, not only when the settings moved: a pick the service refused lit a chip the store never took. */
static void follow_tick(lv_timer_t *t)
{
    follow_t *f = t->user_data;
    kit_chips_select(f->row, f->selected(f->ctx));
}

static void follow_delete(lv_event_t *e)
{
    follow_t *f = lv_event_get_user_data(e);
    lv_timer_del(f->timer);
    lv_mem_free(f);
}

void almui_chips_follow(lv_obj_t *row, int8_t (*selected)(void *ctx), void *ctx)
{
    follow_t *f = row ? lv_mem_alloc(sizeof(*f)) : NULL;
    if (!f) {
        return;
    }
    f->row = row;
    f->selected = selected;
    f->ctx = ctx;
    f->timer = lv_timer_create(follow_tick, ALMUI_TICK_MS, f);
    lv_obj_add_event_cb(row, follow_delete, LV_EVENT_DELETE, f);
}

typedef struct {
    cygm_setting_id_t id;
    uint8_t           n;
    int32_t           value[ALMUI_CHIPS_MAX];
    int32_t           last;   /* the value at the last read that succeeded */
    bool            (*pick)(int32_t v, void *ctx);   /* true when the value was stored */
    void             *ctx;
} presets_t;

static void free_on_delete(lv_event_t *e)
{
    lv_mem_free(lv_event_get_user_data(e));
}

static bool presets_pick(uint8_t i, void *ctx)
{
    presets_t *p = ctx;
    return i < p->n && p->pick(p->value[i], p->ctx);
}

static int8_t presets_selected(void *ctx)
{
    presets_t *p = ctx;
    cygm_setting_get_i(p->id, &p->last);   /* a miss keeps the last value read */
    for (int i = 0; i < p->n; i++) {
        if (p->value[i] == p->last) {
            return (int8_t)i;
        }
    }
    return -1;
}

lv_obj_t *almui_row_presets(lv_obj_t *body, const char *title, cygm_setting_id_t id, const int32_t *presets, int n,
                            void (*label)(int32_t v, char *buf, size_t n), bool (*pick)(int32_t v, void *ctx),
                            void *ctx)
{
    presets_t *p = lv_mem_alloc(sizeof(*p));
    if (!p) {
        return NULL;
    }
    memset(p, 0, sizeof(*p));
    p->last = presets[0];
    const cygm_setting_desc_t *d = cygm_setting_desc(id);
    if (d) {
        p->last = d->def;
    }
    cygm_setting_get_i(id, &p->last);
    almui_chips_t c;
    almui_chips_build(presets, n, p->last, label, &c);
    const char *labels[ALMUI_CHIPS_MAX];
    for (int i = 0; i < c.n; i++) {
        labels[i] = c.label[i];
        p->value[i] = c.value[i];
    }
    p->id = id;
    p->n = (uint8_t)c.n;
    p->pick = pick;
    p->ctx = ctx;
    lv_obj_t *row = kit_row_chips(body, title, labels, p->n, c.selected, presets_pick, p);
    if (!row) {
        lv_mem_free(p);
        return NULL;
    }
    lv_obj_add_event_cb(row, free_on_delete, LV_EVENT_DELETE, p);
    almui_chips_follow(row, presets_selected, p);
    return row;
}

static const int32_t k_volume_presets[] = {20, 40, 60, 80, 100};

static void percent_label(int32_t v, char *buf, size_t n)
{
    snprintf(buf, n, "%ld%%", (long)v);
}

static bool volume_pick(int32_t v, void *ctx)
{
    const almui_sound_t *s = ctx;
    char msg[48];
    snprintf(msg, sizeof(msg), "Volume changed to %ld%%.", (long)v);
    if (!almui_change(msg, &s->volume, &v, 1)) {
        return false;
    }
    int32_t tone = 0;
    cygm_setting_get_i(s->tone, &tone);
    audio_preview_play((alarm_tone_t)tone, (uint8_t)v);   /* silent in the simulator; DEFERRED on the board */
    printf("ALMUI preview play tone=%ld vol=%ld (volume chip)\n", (long)tone, (long)v);
    return true;
}

void almui_row_volume(lv_obj_t *body, const almui_sound_t *s)
{
    almui_row_presets(body, "Volume", s->volume, k_volume_presets,
                      (int)(sizeof(k_volume_presets) / sizeof(k_volume_presets[0])), percent_label, volume_pick,
                      (void *)s);
}

/* Runs the test alarm for each kind in turn; the row's state goes with the row. */
typedef struct {
    cygm_alarm_kind_t kinds[ALMUI_TEST_KINDS];
    uint8_t           n, at;
    almui_test_t      test;
    lv_timer_t       *timer;
} test_row_t;

static void test_say(const test_row_t *r)
{
    char line[160];
    if (r->test.phase == ALMUI_TEST_RUNNING && r->n > 1) {
        snprintf(line, sizeof(line), "Testing the %s alarm (%u of %u) for 30 s. Snooze stops the tests.",
                 almui_kind_name(r->test.kind), (unsigned)(r->at + 1), (unsigned)r->n);
    } else {
        almui_test_text(r->test.phase, r->test.kind, r->test.reason, line, sizeof(line));
    }
    kit_toast(line, NULL, NULL);
}

static void test_tick(lv_timer_t *t)
{
    test_row_t *r = t->user_data;
    if (!almui_test_poll(&r->test)) {
        return;
    }
    const bool answered = lv_tick_elaps(r->test.t0) < ALMUI_TEST_ANSWERED_MS;
    if (r->test.phase == ALMUI_TEST_DONE && r->n > 1 && answered) {
        printf("ALMUI test run stopped: test %u of %u answered\n", (unsigned)(r->at + 1), (unsigned)r->n);
        kit_toast("The tests stopped: Snooze ends the run.", NULL, NULL);
    } else if (r->test.phase == ALMUI_TEST_DONE && r->at + 1 < r->n) {
        r->at++;
        almui_test_start(&r->test, r->kinds[r->at]);
        test_say(r);
        if (r->test.phase == ALMUI_TEST_RUNNING) {
            return;
        }
    } else if (r->test.phase == ALMUI_TEST_DONE && r->n > 1) {
        kit_toast("All the tests have finished.", NULL, NULL);
    } else {
        test_say(r);
    }
    lv_timer_pause(r->timer);
}

static void test_press(void *ctx)
{
    test_row_t *r = ctx;
    if (r->test.phase == ALMUI_TEST_RUNNING) {
        kit_toast("A test is already playing. Wait for it to finish.", NULL, NULL);
        return;
    }
    r->at = 0;
    almui_test_start(&r->test, r->kinds[0]);
    test_say(r);
    if (r->test.phase == ALMUI_TEST_RUNNING) {
        lv_timer_resume(r->timer);
    }
}

static void test_row_delete(lv_event_t *e)
{
    test_row_t *r = lv_event_get_user_data(e);
    if (r->timer) {
        lv_timer_del(r->timer);
    }
    lv_mem_free(r);
}

void almui_row_test(lv_obj_t *body, const char *title, const cygm_alarm_kind_t *kinds, uint8_t n)
{
    if (n == 0 || n > ALMUI_TEST_KINDS) {
        return;
    }
    test_row_t *r = lv_mem_alloc(sizeof(*r));
    if (!r) {
        return;
    }
    memset(r, 0, sizeof(*r));
    memcpy(r->kinds, kinds, n * sizeof(kinds[0]));
    r->n = n;
    lv_obj_t *row = kit_row_action(body, title, test_press, r, KIT_HOLD_NONE);
    if (!row) {
        lv_mem_free(r);
        return;
    }
    r->timer = lv_timer_create(test_tick, 500, r);
    lv_timer_pause(r->timer);
    lv_obj_add_event_cb(row, test_row_delete, LV_EVENT_DELETE, r);
}
