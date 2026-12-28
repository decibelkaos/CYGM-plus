/*
 * Pages, the page stack, editor screens, the kit timer, idle return, and the overlays (toast, info
 * card, confirmation card). Spec D.3.
 *
 * A page is its own screen, loaded with lv_scr_load (no animation) and deleted when it closes.
 * At most KIT_DEPTH pages are stacked over the screen that was active when the first one opened
 * (the base, normally home); one editor screen (keyboard, keypad, choice list, time picker) may
 * sit above them. Closing never deletes the active screen: the screen underneath is loaded first.
 * Handlers of the kit's own buttons defer the close to the next timer pass (kit_defer), so no
 * screen is deleted inside an event of one of its children.
 */
#include "kit_internal.h"
#include "kit_widgets.h"

#include <stdio.h>
#include <string.h>

#include "board_config.h"
#include "cygm_model.h"
#include "ui.h"

#define PAGE_MAGIC 0x4B504147u

const kit_store_t kit_store_settings = {
    .get = cygm_setting_get_i,
    .set = cygm_setting_set_i,
    .seq = cygm_settings_seq,
    .desc = cygm_setting_desc,
    .last_change = cygm_setting_last_change,
};

static struct {
    kit_page_t *stack[KIT_DEPTH];
    int depth;
    kit_page_t *editor;
    lv_obj_t *editor_ret;         /* the screen the editor returns to */
    lv_obj_t *base;               /* the screen under the first page */
    lv_timer_t *timer;
    uint32_t activity;            /* lv_tick of the last open, close or console action */
    bool closing;                 /* kit_close_all() running */
    bool refresh;                 /* next tick refreshes every row */
    int units_force;              /* -1, or 0/1 forced by the gallery */
    bool mmol_last, h24_last;     /* last values read, kept over a cache lock miss */
    lv_obj_t *toast;
    uint16_t toast_tag;            /* the setting a "what changed" toast is about, 0 none */
    lv_timer_t *toast_timer;
    kit_open_fn undo;
    void *undo_ctx;
    lv_obj_t *modal;              /* info card or confirmation card backdrop */
    kit_hold_sm_t confirm;
    kit_open_fn confirm_fn;
    void *confirm_ctx;
    struct {
        kit_open_fn fn;
        void *ctx;
    } orphan[KIT_DEPTH + 1];      /* on_back of screens deleted outside the kit, run on the next tick */
    int n_orphan;
} K = {.units_force = -1};

/* Runs closed screens' callbacks with the kit closed to new pages: a callback cannot undo an
 * idle return or a return home after an alarm by opening the next page. */
static void run_callbacks(const kit_open_fn *fn, void *const *ctx, int n)
{
    K.closing = true;
    for (int i = 0; i < n; i++) {
        if (fn[i]) {
            fn[i](ctx[i]);
        }
    }
    K.closing = false;
}

/* ---- small helpers ---- */

void kit_no_focus(lv_obj_t *o)
{
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
}

bool kit_defer(void (*fn)(void *), void *arg)
{
    if (lv_async_call(fn, arg) != LV_RES_OK) {
        printf("KIT defer failed: no memory\n");
        return false;
    }
    return true;
}

bool kit_key_held(lv_obj_t *key)
{
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) {
        if (i->driver->type == LV_INDEV_TYPE_POINTER && i->proc.types.pointer.act_obj == key &&
            i->proc.state == LV_INDEV_STATE_PRESSED && !i->proc.wait_until_release) {
            return true;
        }
    }
    return false;
}

void kit_touch_activity(void)
{
    K.activity = lv_tick_get();
}

void kit_refresh_soon(void)
{
    K.refresh = true;
}

void kit_units_force(int mode)
{
    K.units_force = mode;
    K.refresh = true;
}

bool kit_units_mmol(void)
{
    if (K.units_force >= 0) {
        return K.units_force != 0;
    }
    int32_t v;
    if (cygm_setting_get_i(CYGM_SETTING_DISPLAY_UNITS_MMOL, &v)) {
        K.mmol_last = v != 0;
    }
    return K.mmol_last;
}

bool kit_clock_24h(void)
{
    int32_t v;
    if (cygm_setting_get_i(CYGM_SETTING_DISPLAY_CLOCK_24H, &v)) {
        K.h24_last = v != 0;
    }
    return K.h24_last;
}

void kit_style_button(lv_obj_t *o, uint32_t bg)
{
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(o, lv_color_mix(lv_color_hex(CYGM_EDGE), lv_color_hex(bg), CYGM_EDGE_OPA), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_radius(o, 8, 0);
}

lv_obj_t *kit_button(lv_obj_t *parent, const char *txt, const lv_font_t *font, uint32_t bg, uint32_t fg)
{
    lv_obj_t *b = ui_plain(parent);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    kit_no_focus(b);
    kit_style_button(b, bg);
    lv_obj_t *l = ui_label(b, font, fg, txt);
    lv_obj_center(l);
    return b;
}

void kit_set_dot_text(lv_obj_t *label, char *shown, size_t n, const char *txt)
{
    if (!label || !shown || !n || !txt || !strncmp(shown, txt, n)) {
        return;
    }
    snprintf(shown, n, "%s", txt);
    lv_label_set_text(label, txt);
}

/* ---- the stack ---- */

kit_page_t *kit_top_page(void)
{
    return K.depth ? K.stack[K.depth - 1] : NULL;
}

kit_page_t *kit_bottom_page(void)
{
    return K.depth ? K.stack[0] : NULL;
}

kit_page_t *kit_editor_active(void)
{
    return K.editor;
}

int kit_depth(void)
{
    return K.depth;
}

static kit_page_t *page_of_screen(lv_obj_t *scr);

static void tick_cb(lv_timer_t *t);

static void timer_start(void)
{
    if (!K.timer) {
        K.timer = lv_timer_create(tick_cb, KIT_TICK_MS, NULL);
    }
}

static void timer_stop(void)
{
    if (K.timer) {
        lv_timer_del(K.timer);
        K.timer = NULL;
    }
}

/* Removes p from the stack or the editor slot without touching its screen. */
static void forget(kit_page_t *p)
{
    if (K.editor == p) {
        K.editor = NULL;
        K.editor_ret = NULL;
        return;
    }
    for (int i = 0; i < K.depth; i++) {
        if (K.stack[i] == p) {
            for (int j = i; j < K.depth - 1; j++) {
                K.stack[j] = K.stack[j + 1];
            }
            K.depth--;
            K.stack[K.depth] = NULL;
            return;
        }
    }
}

static void screen_event_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_DELETE) {
        return;
    }
    kit_page_t *p = lv_event_get_user_data(e);
    if (!p->closing) {
        /* Someone else deleted it (ui_show_home() deletes the active screen; the alarm
         * takeover calls it once an alarm is acted on). The kit timer closes whatever is left of the
         * stack on its next pass and runs this page's on_back then, as Back would. */
        printf("KIT %s deleted outside the kit\n", p->editor ? "editor" : "page");
        if (K.n_orphan < KIT_DEPTH + 1) {
            K.orphan[K.n_orphan].fn = p->opts.on_back;
            K.orphan[K.n_orphan++].ctx = p->opts.ctx;
        }
        forget(p);
    }
    if (p->on_delete) {
        p->on_delete(p);
    }
    p->magic = 0;
    lv_mem_free(p);
}

static kit_page_t *page_of_screen(lv_obj_t *scr)
{
    if (!scr) {
        return NULL;
    }
    kit_page_t *p = lv_obj_get_event_user_data(scr, screen_event_cb);
    return (p && p->magic == PAGE_MAGIC) ? p : NULL;
}

static bool is_kit_screen(lv_obj_t *scr)
{
    return page_of_screen(scr) != NULL;
}

/* Loads the screen pages return to when the stack empties: the base if it still exists. */
static void load_base(void)
{
    if (K.base && lv_obj_is_valid(K.base) && !is_kit_screen(K.base)) {
        lv_scr_load(K.base);
    } else {
        ui_show_home();
    }
}

static void delete_screen(kit_page_t *p)
{
    p->closing = true;
    lv_obj_t *scr = p->scr;
    if (lv_obj_is_valid(scr)) {
        lv_obj_del(scr);
    }
}

static void stack_emptied(void)
{
    if (K.depth == 0 && !K.editor) {
        timer_stop();
        K.base = NULL;
        K.units_force = -1;
        kit_change_forget();
        kit_stepper_forget();
    }
}

/* ---- header and body ---- */

static void do_back(void *arg);
static void do_next(void *arg);
static void do_skip(void *arg);
static void do_header_action(void *arg);

static void header_btn_cb(lv_event_t *e)
{
    void (*fn)(void *) = lv_event_get_user_data(e);
    kit_page_t *p = page_of_screen(lv_obj_get_screen(lv_event_get_target(e)));
    if (p) {
        kit_defer(fn, p);
    }
}

static lv_obj_t *header_button(lv_obj_t *header, const char *txt, lv_coord_t x, lv_coord_t w, uint32_t bg,
                               uint32_t fg, void (*fn)(void *))
{
    lv_obj_t *b = ui_plain(header);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    kit_no_focus(b);
    lv_obj_set_pos(b, x, 0);
    lv_obj_set_size(b, w, KIT_HEADER_H);
    lv_obj_set_ext_click_area(b, KIT_HIT_EXT);
    lv_obj_t *face = b;
    if (bg) {
        /* A visible button sits 4 px inside its 44 px target. */
        face = ui_plain(b);
        lv_obj_set_size(face, w, KIT_HEADER_H - 8);
        lv_obj_center(face);
        kit_style_button(face, bg);
    }
    lv_obj_t *l = ui_label(face, &lv_font_montserrat_20, fg, txt);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, header_btn_cb, LV_EVENT_CLICKED, (void *)fn);
    return b;
}

static void header_action_press_cb(lv_event_t *e)
{
    lv_obj_t *icon = lv_event_get_user_data(e);
    ui_set_text_color(icon, lv_event_get_code(e) == LV_EVENT_PRESSED ? COLOR_TEXT_WHITE : COLOR_TEXT_GRAY);
}

/* The page's optional action at the right end of the header: grey, white while the finger is on it. */
static void header_action(lv_obj_t *header, const char *icon)
{
    lv_obj_t *b = header_button(header, icon, UI_W - KIT_BACK_W, KIT_BACK_W, 0, COLOR_TEXT_GRAY, do_header_action);
    lv_obj_t *l = lv_obj_get_child(b, 0);
    lv_obj_add_event_cb(b, header_action_press_cb, LV_EVENT_PRESSED, l);
    lv_obj_add_event_cb(b, header_action_press_cb, LV_EVENT_RELEASED, l);
    lv_obj_add_event_cb(b, header_action_press_cb, LV_EVENT_PRESS_LOST, l);
}

kit_page_t *kit_screen_new(const char *title, const kit_page_opts_t *o, uint8_t editor, bool scroll)
{
    kit_page_t *p = lv_mem_alloc(sizeof(*p));
    if (!p) {
        printf("KIT page alloc failed\n");
        return NULL;
    }
    memset(p, 0, sizeof(*p));
    p->magic = PAGE_MAGIC;
    p->editor = editor;
    if (o) {
        p->opts = *o;
    }

    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    kit_no_focus(scr);
    lv_obj_add_event_cb(scr, screen_event_cb, LV_EVENT_DELETE, p);
    p->scr = scr;

    /* The body first, so the header (created after it) wins where their hit areas overlap. */
    lv_obj_t *b = ui_plain(scr);
    lv_obj_set_pos(b, 0, KIT_HEADER_H);
    lv_obj_set_size(b, UI_W, UI_H - KIT_HEADER_H);
    if (scroll) {
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        /* Momentum and elastic are LVGL animations; a drag scrolls without either. */
        lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN);
        lv_obj_set_scroll_dir(b, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(b, LV_SCROLLBAR_MODE_AUTO);   /* drawn only where the content scrolls */
        lv_obj_set_style_pad_left(b, KIT_BODY_PAD, 0);
        lv_obj_set_style_pad_right(b, KIT_BODY_PAD_R, 0);
        lv_obj_set_style_pad_top(b, KIT_BODY_PAD, 0);
        lv_obj_set_style_pad_bottom(b, KIT_BODY_PAD, 0);
        lv_obj_set_style_pad_row(b, KIT_ROW_GAP, 0);
        lv_obj_set_layout(b, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_width(b, 4, LV_PART_SCROLLBAR);
        lv_obj_set_style_pad_right(b, 3, LV_PART_SCROLLBAR);
        lv_obj_set_style_pad_top(b, 4, LV_PART_SCROLLBAR);
        lv_obj_set_style_pad_bottom(b, 4, LV_PART_SCROLLBAR);
        lv_obj_set_style_radius(b, 2, LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_color(b, lv_color_hex(CYGM_EDGE), LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_SCROLLBAR);
    }
    kit_no_focus(b);
    p->body = b;

    lv_obj_t *h = ui_plain(scr);
    lv_obj_set_pos(h, 0, 0);
    lv_obj_set_size(h, UI_W, KIT_HEADER_H);
    lv_obj_set_style_border_side(h, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(h, 1, 0);
    lv_obj_set_style_border_color(h, lv_color_mix(lv_color_hex(CYGM_EDGE), lv_color_hex(COLOR_BG), CYGM_EDGE_OPA), 0);
    lv_obj_set_style_border_opa(h, LV_OPA_COVER, 0);
    p->header = h;

    lv_coord_t title_x = 12, title_r = UI_W - 8;
    if (p->opts.wizard) {
        header_button(h, "Next", UI_W - 4 - 88, 88, COLOR_BTN_BLUE, COLOR_TEXT_WHITE, do_next);
        header_button(h, "Skip", UI_W - 4 - 88 - 6 - 80, 80, CYGM_BTN_BG, COLOR_TEXT_WHITE, do_skip);
        title_r = UI_W - 4 - 88 - 6 - 80 - 8;
    } else {
        header_button(h, LV_SYMBOL_LEFT, 0, KIT_BACK_W, 0, COLOR_ACCENT_LIGHT, do_back);
        title_x = KIT_BACK_W + 4;
        if (p->opts.header_icon && p->opts.header_fn) {
            header_action(h, p->opts.header_icon);
            title_r = UI_W - KIT_BACK_W - 4;
        }
    }
    p->title = ui_label(h, &lv_font_montserrat_20, COLOR_TEXT_WHITE, title ? title : "");
    lv_label_set_long_mode(p->title, LV_LABEL_LONG_DOT);
    lv_obj_set_size(p->title, title_r - title_x, lv_font_montserrat_20.line_height);
    lv_obj_align(p->title, LV_ALIGN_LEFT_MID, title_x, 0);
    return p;
}

/* ---- opening and closing ---- */

lv_obj_t *kit_page_open(const char *title, const kit_page_opts_t *o)
{
    if (K.closing) {
        printf("KIT page not opened: the kit is closing\n");
        return NULL;
    }
    /* Refused before the editor closes: a page that cannot open never costs the editor its work. */
    if (K.depth >= KIT_DEPTH) {
        printf("KIT page not opened: stack full (%d)\n", KIT_DEPTH);
        return NULL;
    }
    if (K.editor) {
        kit_editor_close();
    }
    kit_dismiss_overlays();
    lv_obj_t *prev = lv_scr_act();
    kit_page_t *p = kit_screen_new(title, o, KIT_ED_NONE, !(o && o->no_scroll));
    if (!p) {
        return NULL;
    }
    if (K.depth == 0) {
        K.base = prev;
    }
    K.stack[K.depth++] = p;
    lv_scr_load(p->scr);
    timer_start();
    kit_touch_activity();
    printf("KIT page open depth=%d\n", K.depth);
    return p->body;
}

/* Pops the top page: loads what is under it, deletes it, then runs the callback. */
static void pop_top(kit_open_fn cb_sel(const kit_page_opts_t *))
{
    if (K.depth == 0) {
        return;
    }
    if (K.editor) {
        kit_editor_close();
    }
    kit_dismiss_overlays();
    kit_page_t *p = K.stack[--K.depth];
    K.stack[K.depth] = NULL;
    const kit_open_fn cb = cb_sel ? cb_sel(&p->opts) : NULL;
    void *ctx = p->opts.ctx;
    p->closing = true;
    if (K.depth > 0) {
        lv_scr_load(K.stack[K.depth - 1]->scr);
        K.refresh = true;
    } else {
        load_base();
    }
    delete_screen(p);
    stack_emptied();
    kit_touch_activity();
    printf("KIT page closed depth=%d\n", K.depth);
    if (cb) {
        cb(ctx);
    }
}

static kit_open_fn sel_back(const kit_page_opts_t *o) { return o->on_back; }
static kit_open_fn sel_next(const kit_page_opts_t *o) { return o->on_next; }
static kit_open_fn sel_skip(const kit_page_opts_t *o) { return o->on_skip; }

static void do_back(void *arg)
{
    kit_page_t *p = arg;
    const bool top = p == K.editor || (!K.editor && K.depth && p == K.stack[K.depth - 1]);
    if (!top) {
        return;
    }
    if (p->opts.back_guard && !p->opts.back_guard(p->opts.ctx)) {
        return;   /* the page asks first (a changed draft) and closes itself */
    }
    if (p == K.editor) {
        kit_editor_close();
    } else {
        pop_top(sel_back);
    }
}

static void do_next(void *arg)
{
    if (K.depth && arg == K.stack[K.depth - 1]) {
        pop_top(sel_next);
    }
}

static void do_skip(void *arg)
{
    if (K.depth && arg == K.stack[K.depth - 1]) {
        pop_top(sel_skip);
    }
}

static void do_header_action(void *arg)
{
    if (K.editor || !K.depth || arg != K.stack[K.depth - 1]) {
        return;
    }
    const kit_page_t *p = arg;
    if (p->opts.header_fn) {
        p->opts.header_fn(p->opts.header_ctx);
    }
}

void kit_page_close(void)
{
    pop_top(NULL);
}

void kit_editor_show(kit_page_t *ed)
{
    if (K.editor) {
        kit_editor_close();
    }
    kit_dismiss_overlays();
    K.editor_ret = lv_scr_act();
    if (K.depth == 0) {
        K.base = K.editor_ret;
    }
    K.editor = ed;
    lv_scr_load(ed->scr);
    timer_start();
    kit_touch_activity();
}

static void editor_end(bool call_back)
{
    kit_page_t *ed = K.editor;
    if (!ed) {
        return;
    }
    const kit_open_fn cb = ed->opts.on_back;
    void *ctx = ed->opts.ctx;
    lv_obj_t *ret = K.editor_ret;
    K.editor = NULL;
    K.editor_ret = NULL;
    ed->closing = true;
    kit_dismiss_overlays();
    if (ret && lv_obj_is_valid(ret) && ret != ed->scr) {
        lv_scr_load(ret);
    } else if (K.depth) {
        lv_scr_load(K.stack[K.depth - 1]->scr);
    } else {
        load_base();
    }
    K.refresh = true;
    delete_screen(ed);
    stack_emptied();
    kit_touch_activity();
    if (call_back && cb) {
        cb(ctx);
    }
}

void kit_editor_close(void)
{
    editor_end(true);
}

void kit_editor_done(void)
{
    editor_end(false);
}

void kit_close_all(void)
{
    kit_dismiss_overlays();
    kit_open_fn fn[2 * (KIT_DEPTH + 1)];
    void *ctx[2 * (KIT_DEPTH + 1)];
    int ncb = 0;
    for (int i = 0; i < K.n_orphan; i++) {
        fn[ncb] = K.orphan[i].fn;
        ctx[ncb++] = K.orphan[i].ctx;
    }
    K.n_orphan = 0;
    if (K.depth == 0 && !K.editor) {
        timer_stop();
        run_callbacks(fn, ctx, ncb);
        return;
    }
    K.closing = true;
    kit_page_t *all[KIT_DEPTH + 1];
    int n = 0;
    if (K.editor) {
        all[n++] = K.editor;
    }
    for (int i = K.depth - 1; i >= 0; i--) {
        all[n++] = K.stack[i];
    }
    for (int i = 0; i < n; i++) {
        fn[ncb] = all[i]->opts.on_back;
        ctx[ncb++] = all[i]->opts.ctx;
    }
    lv_obj_t *scrs[KIT_DEPTH + 1];
    for (int i = 0; i < n; i++) {
        all[i]->closing = true;
        scrs[i] = all[i]->scr;
    }
    K.editor = NULL;
    K.editor_ret = NULL;
    K.depth = 0;
    memset(K.stack, 0, sizeof(K.stack));
    /* Off the kit's screens before any is deleted: never delete the active screen. */
    load_base();
    for (int i = 0; i < n; i++) {
        if (lv_obj_is_valid(scrs[i])) {
            lv_obj_del(scrs[i]);
        }
    }
    ui_show_home();
    K.base = NULL;
    K.units_force = -1;
    kit_change_forget();
    kit_stepper_forget();
    timer_stop();
    kit_touch_activity();
    printf("KIT close all: %d screen(s) closed\n", n);
    run_callbacks(fn, ctx, ncb);
}

/* ---- the kit timer ---- */

/* ---- refreshers: other widgets redrawn on the kit timer ---- */

#define REFRESHER_MAGIC 0x4B524652u

typedef struct {
    uint32_t magic;
    kit_refresh_fn fn;
    void *ctx;
} refresher_t;

static void refresher_delete_cb(lv_event_t *e)
{
    refresher_t *f = lv_event_get_user_data(e);
    f->magic = 0;
    lv_mem_free(f);
}

void kit_add_refresher(lv_obj_t *o, kit_refresh_fn fn, void *ctx)
{
    refresher_t *f = lv_mem_alloc(sizeof(*f));
    if (!f) {
        return;
    }
    f->magic = REFRESHER_MAGIC;
    f->fn = fn;
    f->ctx = ctx;
    lv_obj_add_event_cb(o, refresher_delete_cb, LV_EVENT_DELETE, f);
}

static lv_obj_tree_walk_res_t refresh_walk(lv_obj_t *o, void *ud)
{
    struct kit_row *r = kit_row_of(o);
    if (r) {
        kit_row_refresh(r, *(bool *)ud);
    }
    refresher_t *f = lv_obj_get_event_user_data(o, refresher_delete_cb);
    if (f && f->magic == REFRESHER_MAGIC) {
        f->fn(f->ctx, *(bool *)ud);
    }
    return LV_OBJ_TREE_WALK_NEXT;
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    kit_page_t *top = K.editor ? K.editor : kit_top_page();
    if (!top || lv_scr_act() != top->scr) {
        /* Another screen was loaded over the kit, or deleted the kit's active screen (a test
         * card, "home" from the console, the return home after an alarm). The kit's screens are not
         * active, so they can go; every closed screen's on_back runs, the orphans' first. */
        kit_open_fn fn[2 * (KIT_DEPTH + 1)];
        void *ctx[2 * (KIT_DEPTH + 1)];
        int ncb = 0;
        for (int i = 0; i < K.n_orphan; i++) {
            fn[ncb] = K.orphan[i].fn;
            ctx[ncb++] = K.orphan[i].ctx;
        }
        K.n_orphan = 0;
        kit_page_t *all[KIT_DEPTH + 1];
        int n = 0;
        if (K.editor) {
            all[n++] = K.editor;
        }
        for (int i = K.depth - 1; i >= 0; i--) {
            all[n++] = K.stack[i];
        }
        for (int i = 0; i < n; i++) {
            fn[ncb] = all[i]->opts.on_back;
            ctx[ncb++] = all[i]->opts.ctx;
        }
        if (n || ncb) {
            printf("KIT pre-empted by another screen: %d screen(s) closed, %d deleted outside\n", n, ncb - n);
        }
        K.editor = NULL;
        K.editor_ret = NULL;
        K.depth = 0;
        memset(K.stack, 0, sizeof(K.stack));
        for (int i = 0; i < n; i++) {
            if (all[i]->scr != lv_scr_act()) {
                delete_screen(all[i]);
            }
        }
        kit_dismiss_overlays();
        stack_emptied();
        timer_stop();
        run_callbacks(fn, ctx, ncb);
        return;
    }

    kit_change_poll();
    kit_stepper_poll();
    bool force = K.refresh;
    K.refresh = false;
    lv_obj_tree_walk(top->scr, refresh_walk, &force);

    uint32_t idle = lv_disp_get_inactive_time(NULL);
    const uint32_t since = lv_tick_elaps(K.activity);
    if (since < idle) {
        idle = since;
    }
    const uint32_t limit = (K.editor && K.editor->editor == KIT_ED_KEYBOARD) ? KIT_IDLE_KB_MS
                           : top->opts.idle_ms                                 ? top->opts.idle_ms
                                                                               : KIT_IDLE_MS;
    if (idle >= limit) {
        cygm_snapshot_t s;
        if (!cygm_get_snapshot(&s)) {
            return;   /* try again next tick */
        }
        if (s.alarm_active) {
            return;   /* never during an alarm; the takeover covers the page */
        }
        printf("KIT idle return after %lu ms (limit %lu)\n", (unsigned long)idle, (unsigned long)limit);
        kit_close_all();
    }
}

/* ---- toast ---- */

static void toast_close(void)
{
    if (K.toast) {
        lv_obj_del(K.toast);   /* its DELETE handler clears the pointers and the timer */
    }
}

static void toast_event_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_DELETE && lv_event_get_target(e) == K.toast) {
        if (K.toast_timer) {
            lv_timer_del(K.toast_timer);
        }
        K.toast_timer = NULL;
        K.toast = NULL;
        K.toast_tag = 0;
        K.undo = NULL;
        K.undo_ctx = NULL;
    }
}

static void toast_timer_cb(lv_timer_t *t)
{
    (void)t;
    K.toast_timer = NULL;   /* a one-shot timer deletes itself after this returns */
    toast_close();
}

static void toast_undo(void *arg)
{
    (void)arg;
    const kit_open_fn fn = K.undo;
    void *ctx = K.undo_ctx;
    toast_close();
    printf("KIT toast undo\n");
    if (fn) {
        fn(ctx);
    }
}

static void toast_undo_cb(lv_event_t *e)
{
    (void)e;
    kit_defer(toast_undo, NULL);
}

uint16_t kit_toast_tag(void)
{
    return K.toast ? K.toast_tag : 0;
}

bool kit_toast_showing(void)
{
    return K.toast != NULL;
}

kit_page_t *kit_front_page(void)
{
    return K.editor ? K.editor : kit_top_page();
}

void kit_toast(const char *text, kit_open_fn undo, void *ctx)
{
    kit_toast_tagged(text, undo, ctx, 0);
}

void kit_toast_tagged(const char *text, kit_open_fn undo, void *ctx, uint16_t tag)
{
    /* On the large stepper an Undo would lie over the + key: every toast raised there is text only, the
     * screen's own (its header switch) included. */
    const kit_page_t *front = kit_front_page();
    if (undo && front && front->quiet_toasts) {
        printf("KIT toast: no Undo on the large stepper\n");
        undo = NULL;
        ctx = NULL;
    }
    toast_close();
    lv_obj_t *scr = lv_scr_act();
    if (!scr) {
        return;
    }
    /* On the active screen, not on the top layer: the alarm takeover lives there and must cover
     * the toast. Placed above the bottom KIT_ALARM_ZONE px. */
    /* Button colour with an accent edge, the width of a row, so it reads as an overlay on rows. */
    const lv_coord_t tw = UI_W - KIT_BODY_PAD - KIT_BODY_PAD_R;
    /* Only the Undo button takes a tap: the toast itself lets taps through to the row under it. */
    lv_obj_t *t = ui_plain(scr);
    kit_no_focus(t);
    lv_obj_set_pos(t, KIT_BODY_PAD, KIT_TOAST_Y);
    lv_obj_set_size(t, tw, KIT_TOAST_H);
    kit_style_button(t, CYGM_BTN_BG);
    lv_obj_set_style_border_color(t, lv_color_hex(COLOR_ACCENT_BLUE), 0);
    lv_obj_set_style_border_width(t, 2, 0);
    lv_obj_add_event_cb(t, toast_event_cb, LV_EVENT_DELETE, NULL);
    /* Up to two lines, so a long setting name and its value both show; dots only past the second line. */
    const lv_font_t *font = &lv_font_montserrat_16;
    const lv_coord_t lw = tw - 2 * KIT_ROW_INSET - (undo ? 100 : 0);
    lv_point_t sz;
    lv_txt_get_size(&sz, text ? text : "", font, 0, 0, lw, LV_TEXT_FLAG_NONE);
    lv_obj_t *l = ui_label(t, font, COLOR_TEXT_WHITE, text ? text : "");
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_size(l, lw, sz.y > font->line_height ? 2 * font->line_height : font->line_height);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, KIT_ROW_INSET, 0);
    if (undo) {
        lv_obj_t *b = kit_button(t, "Undo", &lv_font_montserrat_16, CYGM_PANEL_BG, COLOR_ACCENT_LIGHT);
        lv_obj_set_size(b, 96, UI_HIT_MIN);
        lv_obj_align(b, LV_ALIGN_RIGHT_MID, -3, 0);
        lv_obj_add_event_cb(b, toast_undo_cb, LV_EVENT_CLICKED, NULL);
    }
    K.toast = t;
    K.toast_tag = tag;
    K.undo = undo;
    K.undo_ctx = ctx;
    K.toast_timer = lv_timer_create(toast_timer_cb, undo ? KIT_TOAST_MS : KIT_TOAST_TEXT_MS, NULL);
    lv_timer_set_repeat_count(K.toast_timer, 1);
    printf("KIT toast undo=%d\n", undo != NULL);
}

/* ---- modal cards ---- */

static void modal_event_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_DELETE && lv_event_get_target(e) == K.modal) {
        K.modal = NULL;
        if (K.confirm.state == KIT_HS_CARD) {
            kit_hold_cancel(&K.confirm);
        }
        K.confirm_fn = NULL;
        K.confirm_ctx = NULL;
    }
}

static void modal_close(void *arg)
{
    (void)arg;
    if (K.modal) {
        lv_obj_del(K.modal);
    }
}

static void modal_close_cb(lv_event_t *e)
{
    (void)e;
    kit_defer(modal_close, NULL);
}

bool kit_overlay_up(void)
{
    return K.modal != NULL || K.toast != NULL;
}

void kit_dismiss_overlays(void)
{
    toast_close();
    modal_close(NULL);
}

/* A full-screen black backdrop that takes every tap, holding an opaque card. Black, not a dimmed
 * view of the page: a translucent scrim is a full-screen blend on every redraw of this panel. */
static uint32_t s_modal_gen;

lv_obj_t *kit_modal_open(uint32_t *gen)
{
    kit_dismiss_overlays();
    lv_obj_t *bd = ui_plain(lv_scr_act());
    lv_obj_add_flag(bd, LV_OBJ_FLAG_CLICKABLE);
    kit_no_focus(bd);
    lv_obj_set_pos(bd, 0, 0);
    lv_obj_set_size(bd, UI_W, UI_H);
    lv_obj_set_style_bg_color(bd, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(bd, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(bd, modal_event_cb, LV_EVENT_DELETE, NULL);
    K.modal = bd;
    s_modal_gen++;
    if (gen) {
        *gen = s_modal_gen;
    }
    return bd;
}

static void modal_close_gen(void *arg)
{
    if (K.modal && (uint32_t)(uintptr_t)arg == s_modal_gen) {
        lv_obj_del(K.modal);
    }
}

void kit_modal_close_later(uint32_t gen)
{
    kit_defer(modal_close_gen, (void *)(uintptr_t)gen);
}

static lv_obj_t *modal_card(const char *title, const char *body)
{
    lv_obj_t *bd = kit_modal_open(NULL);

    lv_obj_t *card = ui_plain(bd);
    ui_glass_card(card);
    lv_obj_set_width(card, 420);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, 16, 0);
    lv_obj_set_style_pad_row(card, 10, 0);
    lv_obj_set_layout(card, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *t = ui_label(card, &lv_font_montserrat_20, COLOR_TEXT_WHITE, title ? title : "");
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(t, LV_PCT(100));
    if (body && body[0]) {
        lv_obj_t *b = ui_label(card, &lv_font_montserrat_16, COLOR_TEXT_GRAY, body);
        lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(b, LV_PCT(100));
    }
    lv_obj_t *row = ui_plain(card);
    lv_obj_set_size(row, LV_PCT(100), UI_HIT_MIN);
    lv_obj_set_layout(row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 12, 0);
    return row;
}

void kit_info_card(const char *title, const char *body)
{
    lv_obj_t *row = modal_card(title, body);
    lv_obj_t *c = kit_button(row, "Close", &lv_font_montserrat_16, CYGM_BTN_BG, COLOR_TEXT_WHITE);
    lv_obj_set_size(c, 120, UI_HIT_MIN);
    lv_obj_add_event_cb(c, modal_close_cb, LV_EVENT_CLICKED, NULL);
    kit_touch_activity();
    printf("KIT info card up\n");
}

static void confirm_go(void *arg)
{
    (void)arg;
    const kit_open_fn fn = K.confirm_fn;
    void *ctx = K.confirm_ctx;
    K.confirm_fn = NULL;
    modal_close(NULL);
    printf("KIT confirm: confirmed\n");
    if (fn) {
        fn(ctx);
    }
}

static void confirm_go_cb(lv_event_t *e)
{
    (void)e;
    const uint32_t now = lv_tick_get();
    const uint32_t age = now - K.confirm.t_card;
    if (!kit_hold_confirm_tap(&K.confirm, now)) {
        printf("KIT confirm tap ignored at %lu ms (armed after %d ms)\n", (unsigned long)age, KIT_HOLD_ARM_MS);
        return;
    }
    kit_defer(confirm_go, NULL);
}

static void confirm_cancel_cb(lv_event_t *e)
{
    (void)e;
    kit_hold_cancel(&K.confirm);
    printf("KIT confirm: cancelled\n");
    kit_defer(modal_close, NULL);
}

void kit_confirm_card(const char *title, const char *go, const char *body, kit_open_fn fn, void *ctx)
{
    char def[96];
    if (!body) {
        snprintf(def, sizeof(def), "Tap %s to go ahead, or Cancel.", go ? go : "OK");
        body = def;
    }
    lv_obj_t *row = modal_card(title, body);
    lv_obj_t *c = kit_button(row, "Cancel", &lv_font_montserrat_16, CYGM_BTN_BG, COLOR_TEXT_WHITE);
    lv_obj_set_size(c, 120, UI_HIT_MIN);
    lv_obj_add_event_cb(c, confirm_cancel_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *g = kit_button(row, go ? go : "OK", &lv_font_montserrat_16, COLOR_BTN_RED, COLOR_TEXT_WHITE);
    lv_obj_set_size(g, 150, UI_HIT_MIN);
    lv_obj_add_event_cb(g, confirm_go_cb, LV_EVENT_CLICKED, NULL);
    kit_hold_init(&K.confirm, KIT_HOLD_FILL_MS);
    K.confirm.state = KIT_HS_CARD;
    K.confirm.t_card = lv_tick_get();
    K.confirm_fn = fn;
    K.confirm_ctx = ctx;
    kit_touch_activity();
    printf("KIT confirm card raised\n");
}

/* ---- the two-button card named by outcome ---- */

static struct {
    kit_open_fn yes, no;
    void *ctx;
    lv_obj_t *modal;       /* the card's backdrop while it is up */
    uintptr_t gen;         /* which card a deferred pick belongs to */
    bool picked;
} s_choice;

/* arg: the card's generation shifted left once, the low bit set for yes. A pick whose card was
 * replaced or dismissed meanwhile (idle return, pre-emption) does nothing. */
static void choice_pick(void *arg)
{
    const uintptr_t a = (uintptr_t)arg;
    const bool yes = a & 1u;
    if ((a >> 1) != s_choice.gen || !s_choice.modal || s_choice.modal != K.modal) {
        return;
    }
    const kit_open_fn fn = yes ? s_choice.yes : s_choice.no;
    void *ctx = s_choice.ctx;
    s_choice.yes = s_choice.no = NULL;
    s_choice.modal = NULL;
    modal_close(NULL);
    printf("KIT choice card: %s\n", yes ? "yes" : "no");
    if (fn) {
        fn(ctx);
    }
}

static void choice_btn_cb(lv_event_t *e)
{
    if (s_choice.picked) {
        return;   /* a second tap before the first is handled */
    }
    s_choice.picked = true;
    kit_defer(choice_pick, (void *)((s_choice.gen << 1) | (uintptr_t)lv_event_get_user_data(e)));
}

static lv_obj_t *choice_button(lv_obj_t *row, const char *txt, uint32_t bg)
{
    const lv_coord_t tw = lv_txt_get_width(txt, (uint32_t)strlen(txt), &lv_font_montserrat_16, 0, LV_TEXT_FLAG_NONE);
    lv_coord_t w = tw + 32;
    w = w < 120 ? 120 : w > 186 ? 186 : w;
    lv_obj_t *b = kit_button(row, "", &lv_font_montserrat_16, bg, COLOR_TEXT_WHITE);
    lv_obj_set_size(b, w, UI_HIT_MIN);
    lv_obj_t *l = lv_obj_get_child(b, 0);
    lv_label_set_text(l, txt);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, w - 16);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(l);
    return b;
}

void kit_choice_card(const char *title, const char *body, const char *yes, const char *no, kit_open_fn on_yes,
                     kit_open_fn on_no, void *ctx)
{
    kit_choice_card_ex(title, body, yes, no, on_yes, on_no, ctx, false);
}

void kit_choice_card_ex(const char *title, const char *body, const char *yes, const char *no, kit_open_fn on_yes,
                        kit_open_fn on_no, void *ctx, bool no_primary)
{
    lv_obj_t *row = modal_card(title, body);
    /* The accent marks the answer we would recommend; positions never change (no left, yes right). */
    lv_obj_t *n = choice_button(row, no ? no : "Cancel", no_primary ? COLOR_BTN_BLUE : CYGM_BTN_BG);
    lv_obj_add_event_cb(n, choice_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *y = choice_button(row, yes ? yes : "OK", no_primary ? CYGM_BTN_BG : COLOR_BTN_BLUE);
    lv_obj_add_event_cb(y, choice_btn_cb, LV_EVENT_CLICKED, (void *)1);
    s_choice.yes = on_yes;
    s_choice.no = on_no;
    s_choice.ctx = ctx;
    s_choice.modal = K.modal;
    s_choice.gen = (s_choice.gen + 1) & (UINTPTR_MAX >> 1);
    s_choice.picked = false;
    kit_touch_activity();
    printf("KIT choice card up%s\n", no_primary ? " (no is primary)" : "");
}

/* ---- the card whose one action is a hold that fires ---- */

#define HOLD_CARD_W     440
#define HOLD_CARD_BTN_H 64
#define HOLD_CARD_TRACK 110   /* the button's track: this much of the red over the black field */

static struct {
    lv_obj_t *card, *line, *label;
    kit_hold_card_t c;
    bool fired;
} s_hold_card;

static void hold_card_delete_cb(lv_event_t *e)
{
    (void)e;
    memset(&s_hold_card, 0, sizeof(s_hold_card));
}

/* From the hold's fill step, the finger still on the button. */
static void hold_card_fire(void *arg)
{
    (void)arg;
    if (!s_hold_card.card || s_hold_card.fired) {
        return;
    }
    s_hold_card.fired = true;
    if (s_hold_card.c.fired_button) {
        ui_set_text(s_hold_card.label, s_hold_card.c.fired_button);
    }
    if (s_hold_card.c.fired_line) {
        ui_set_text(s_hold_card.line, s_hold_card.c.fired_line);
    }
    printf("KIT hold card fired\n");
    if (s_hold_card.c.fn) {
        s_hold_card.c.fn(s_hold_card.c.ctx);
    }
}

void kit_hold_card(const kit_hold_card_t *c)
{
    if (!c) {
        return;
    }
    lv_obj_t *bd = kit_modal_open(NULL);
    lv_obj_t *card = ui_plain(bd);
    ui_glass_card(card);
    lv_obj_set_width(card, HOLD_CARD_W);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, 16, 0);
    lv_obj_set_style_pad_top(card, 8, 0);
    lv_obj_set_style_pad_row(card, 8, 0);
    lv_obj_set_layout(card, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_event_cb(card, hold_card_delete_cb, LV_EVENT_DELETE, NULL);

    /* Cancel shares the title's row, so the card stays well inside the 320 px screen. */
    lv_obj_t *top = ui_plain(card);
    lv_obj_set_size(top, LV_PCT(100), UI_HIT_MIN);
    lv_obj_t *t = ui_label(top, &lv_font_montserrat_20, COLOR_TEXT_WHITE, c->title ? c->title : "");
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *x = ui_plain(top);
    lv_obj_add_flag(x, LV_OBJ_FLAG_CLICKABLE);
    kit_no_focus(x);
    lv_obj_set_size(x, 96, UI_HIT_MIN);
    lv_obj_align(x, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_t *xl = ui_label(x, &lv_font_montserrat_16, COLOR_ACCENT_LIGHT, "Cancel");
    lv_obj_align(xl, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(x, modal_close_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *line = ui_label(card, &lv_font_montserrat_20, COLOR_TEXT_WHITE, c->line ? c->line : "");
    lv_label_set_long_mode(line, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(line, LV_PCT(100));
    if (c->note && c->note[0]) {
        lv_obj_t *n = ui_label(card, &lv_font_montserrat_20, COLOR_YELLOW, c->note);
        lv_label_set_long_mode(n, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(n, LV_PCT(100));
    }

    /* The fill runs in the button red over a darker red track; the label sits on top of both. */
    lv_obj_t *btn = ui_plain(card);
    lv_obj_set_size(btn, LV_PCT(100), HOLD_CARD_BTN_H);
    kit_style_button(btn, COLOR_BTN_RED);
    lv_obj_set_style_bg_color(btn, lv_color_mix(lv_color_hex(COLOR_BTN_RED), lv_color_hex(COLOR_BG), HOLD_CARD_TRACK), 0);
    lv_obj_t *fill = ui_plain(btn);
    lv_obj_set_pos(fill, 0, 0);
    lv_obj_set_size(fill, 0, LV_PCT(100));
    lv_obj_set_style_radius(fill, 8, 0);
    lv_obj_set_style_bg_color(fill, lv_color_hex(COLOR_BTN_RED), 0);
    lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
    lv_obj_t *label = ui_label(btn, &lv_font_montserrat_20, COLOR_TEXT_WHITE, c->button ? c->button : "");
    lv_obj_center(label);
    kit_hold_bind_mode(btn, fill, KIT_HOLD_FILL_MS, KIT_HOLD_FIRE, hold_card_fire, NULL, NULL, NULL);

    s_hold_card.card = card;
    s_hold_card.line = line;
    s_hold_card.label = label;
    s_hold_card.c = *c;
    s_hold_card.fired = false;
    kit_touch_activity();
    printf("KIT hold card up\n");
}
