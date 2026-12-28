/*
 * The keyboard and keypad screens (spec D.4, UI-3, UI-4).
 *
 * Keyboard: a full screen above the page stack. Header with Back and a "23/63" counter; a text
 * field with the cursor, an eye toggle for secrets (hidden on every open) and cursor keys; four
 * key rows at 48 px pitch from the maps in kit_logic.c, in USER_1..USER_4. The
 * kit owns the text (no textarea, whose cursor blink and password reveal are animations): one
 * label shows bullets, the last typed character in clear for 1 s on an lv_timer. OK commits
 * through on_ok(); Back and idle return discard. The buffer is wiped once the callback returns
 * and the text is never logged, only its length.
 *
 * Shift (kit_kb_apply): one tap shows the upper map for one letter, a second tap within 400 ms
 * locks it, a tap on a locked shift unlocks. The shift key is redrawn on the upper map: an accent
 * ring for one letter, a blue fill for the lock. While a character key is held one preview above
 * it shows the character large; it is moved and retexted, never recreated, and hidden on release.
 *
 * Keypad (for glucose and other number rows): digits, backspace, "." in mmol/L only, OK and
 * Cancel; the range in the user's unit under the field; an out-of-range OK turns the field red
 * and stays open. Glucose is stored in mg/dL through kit_tenths_to_mgdl().
 */
#include "kit_internal.h"

#include <stdio.h>
#include <string.h>

#include "board_config.h"

#define KB_ROWS_Y      (UI_H - KIT_HEADER_H - 192)   /* the keys fill the bottom 192 px */
#define KB_H           192
#define FIELD_X        6
#define FIELD_Y        6
#define FIELD_H        48
#define FIELD_BTN      48
#define FIELD_PAD      10
#define REVEAL_MS      1000
#define BULLET         "\xE2\x80\xA2"                 /* LV_SYMBOL_BULLET */

/* Every map has the same 32 keys in the same places (kit_logic.c): ten, nine, then a mode key,
 * seven letters and backspace, then a mode key, space, "." and OK. Widths keep every key at 48 px
 * or more across 480 px: row three is 3 + 7 x 2 + 3 units, row four 2 + 5 + 1 + 2. Characters
 * fire on release and never repeat; backspace fires on press and repeats while held. */
#define KEY(w)  (LV_BTNMATRIX_CTRL_CLICK_TRIG | LV_BTNMATRIX_CTRL_NO_REPEAT | (w))
#define SPEC(w) (LV_BTNMATRIX_CTRL_CLICK_TRIG | LV_BTNMATRIX_CTRL_NO_REPEAT | LV_BTNMATRIX_CTRL_CHECKED | (w))
#define KB_KEYS 32
static const lv_btnmatrix_ctrl_t KB_CTRL[KB_KEYS] = {
    KEY(1), KEY(1), KEY(1), KEY(1), KEY(1), KEY(1), KEY(1), KEY(1), KEY(1), KEY(1),
    KEY(1), KEY(1), KEY(1), KEY(1), KEY(1), KEY(1), KEY(1), KEY(1), KEY(1),
    SPEC(3), KEY(2), KEY(2), KEY(2), KEY(2), KEY(2), KEY(2), KEY(2), LV_BTNMATRIX_CTRL_CHECKED | 3,
    SPEC(2), KEY(5), KEY(1), SPEC(2),
};

typedef struct {
    kit_text_t text;
    char disp[KIT_TEXT_MAX * 3 + 1];   /* the field's text: a bullet is three bytes */
    char seg[KIT_TEXT_MAX * 3 + 1];    /* scratch for width measurements */
    bool secret, shown;
    int reveal;                        /* index shown in clear, -1 none */
    uint16_t view;                     /* first character in the field */
    kit_kb_state_t kbs;                /* the map shown and the shift state */
    uint16_t shift_btn;                /* the shift key's index on the upper map */
    uint16_t preview_btn;              /* the key the preview shows, LV_BTNMATRIX_BTN_NONE when hidden */
    char preview[2];                   /* the preview's text: static, so LVGL keeps no copy */
    lv_coord_t avail;                  /* text width the field has */
    uint16_t min_len;                  /* OK refused below this */
    bool short_refused;                /* the last OK was refused: the hint is red */
    lv_obj_t *kb, *label, *cursor, *counter, *eye_label, *hint, *bubble, *bubble_label;
    lv_timer_t *reveal_timer;
    void (*on_ok)(const char *text, void *ctx);
    void *ctx;
} kbd_t;

static kbd_t *kbd(void)
{
    kit_page_t *ed = kit_editor_active();
    return (ed && ed->editor == KIT_ED_KEYBOARD) ? ed->state : NULL;
}

/* Display bytes of characters [a, b) into out; returns their length. */
static size_t seg(const kbd_t *k, uint16_t a, uint16_t b, char *out)
{
    size_t n = 0;
    for (uint16_t i = a; i < b && i < k->text.len; i++) {
        if (k->secret && !k->shown && (int)i != k->reveal) {
            memcpy(out + n, BULLET, 3);
            n += 3;
        } else {
            out[n++] = k->text.buf[i];
        }
    }
    out[n] = '\0';
    return n;
}

static lv_coord_t seg_w(kbd_t *k, uint16_t a, uint16_t b)
{
    const size_t n = seg(k, a, b, k->seg);
    return lv_txt_get_width(k->seg, (uint32_t)n, &lv_font_montserrat_20, 0, LV_TEXT_FLAG_NONE);
}

static void field_show(kbd_t *k)
{
    const uint16_t cur = k->text.cur, len = k->text.len;
    if (k->view > cur) {
        k->view = cur;
    }
    while (k->view < cur && seg_w(k, k->view, cur) > k->avail) {
        k->view++;
    }
    while (k->view > 0 && seg_w(k, k->view - 1, len) <= k->avail) {
        k->view--;
    }
    seg(k, k->view, len, k->disp);
    /* Static text: LVGL keeps no copy of what is typed, so a secret is never left in freed memory. */
    lv_label_set_text_static(k->label, k->disp);
    const lv_coord_t cx = (lv_coord_t)(FIELD_PAD + seg_w(k, k->view, cur));
    lv_obj_set_x(k->cursor, cx);
    char c[16];
    snprintf(c, sizeof(c), "%u/%u", (unsigned)len, (unsigned)k->text.max);
    ui_set_text(k->counter, c);
    ui_set_text_color(k->counter, len >= k->text.max ? COLOR_ORANGE : COLOR_TEXT_GRAY);
    if (k->eye_label) {
        ui_set_text(k->eye_label, k->shown ? LV_SYMBOL_EYE_OPEN : LV_SYMBOL_EYE_CLOSE);
    }
    if (k->hint) {
        ui_set_text_color(k->hint, k->short_refused ? COLOR_RED : COLOR_TEXT_GRAY);
    }
}

/* Shows the map the state holds (lv_keyboard_set_mode does nothing for the map already shown). */
static void show_map(kbd_t *k)
{
    lv_keyboard_set_mode(k->kb, (lv_keyboard_mode_t)(LV_KEYBOARD_MODE_USER_1 + k->kbs.map));
}

/* The shift key on the upper map: a 2 px accent ring and white text for one letter, the blue button fill
 * for the lock. The lower map's shift key keeps the mode-key look. */
static void shift_draw_cb(lv_event_t *e)
{
    const kbd_t *k = ((kit_page_t *)lv_event_get_user_data(e))->state;
    lv_obj_draw_part_dsc_t *d = lv_event_get_draw_part_dsc(e);
    if (!k || k->kbs.shift == KIT_SHIFT_OFF || k->kbs.map != KIT_KB_UPPER || d->class_p != &lv_btnmatrix_class ||
        d->type != LV_BTNMATRIX_DRAW_PART_BTN || d->id != k->shift_btn) {
        return;
    }
    d->rect_dsc->border_color = lv_color_hex(COLOR_ACCENT_LIGHT);
    d->rect_dsc->border_width = 2;
    d->rect_dsc->border_opa = LV_OPA_COVER;
    d->label_dsc->color = lv_color_hex(COLOR_TEXT_WHITE);
    if (k->kbs.shift == KIT_SHIFT_LOCK) {
        d->rect_dsc->bg_color = lv_color_hex(COLOR_BTN_BLUE);
    }
}

static void preview_hide(kbd_t *k)
{
    if (k->preview_btn == LV_BTNMATRIX_BTN_NONE) {
        return;
    }
    k->preview_btn = LV_BTNMATRIX_BTN_NONE;
    ui_set_hidden(k->bubble, true);
    memset(k->preview, 0, sizeof(k->preview));
}

/* The preview over key `id` of the shown map, or none for a key that has no preview. */
static void preview_show(kbd_t *k, uint16_t id)
{
    if (id == k->preview_btn) {
        return;
    }
    const lv_btnmatrix_t *m = (const lv_btnmatrix_t *)k->kb;
    const kit_key_t key = id < m->btn_cnt ? kit_kb_key(lv_btnmatrix_get_btn_text(k->kb, id)) : (kit_key_t){0};
    if (!kit_kb_previews(key)) {
        preview_hide(k);
        return;
    }
    lv_obj_t *body = lv_obj_get_parent(k->bubble);
    const lv_coord_t ox = k->kb->coords.x1 - body->coords.x1, oy = k->kb->coords.y1 - body->coords.y1;
    const lv_area_t *a = &m->button_areas[id];
    int x, y;
    kit_bubble_place(ox + a->x1, oy + a->y1, ox + a->x2, oy + a->y2, lv_obj_get_width(body), lv_obj_get_height(body),
                     &x, &y);
    if (lv_obj_get_style_x(k->bubble, 0) != x || lv_obj_get_style_y(k->bubble, 0) != y) {
        lv_obj_set_pos(k->bubble, (lv_coord_t)x, (lv_coord_t)y);
    }
    k->preview[0] = key.ch;
    k->preview[1] = '\0';
    lv_label_set_text_static(k->bubble_label, k->preview);
    ui_set_hidden(k->bubble, false);
    k->preview_btn = id;
}

/* Pressed and pressing: the preview follows the key under the finger. Released or lost: it goes. */
static void preview_cb(lv_event_t *e)
{
    kbd_t *k = ((kit_page_t *)lv_event_get_user_data(e))->state;
    if (!k || !k->bubble) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        preview_show(k, lv_btnmatrix_get_selected_btn(k->kb));
    } else {
        preview_hide(k);
    }
}

/* Zeroes what LVGL holds of the text (the label's own copy) and the kit's buffers. */
static void wipe(kbd_t *k)
{
    if (k->label) {
        char *t = lv_label_get_text(k->label);
        if (t) {
            memset(t, 0, strlen(t));
        }
    }
    kit_text_wipe(&k->text);
    memset(k->disp, 0, sizeof(k->disp));
    memset(k->seg, 0, sizeof(k->seg));
    memset(k->preview, 0, sizeof(k->preview));
}

static void kbd_delete(kit_page_t *p)
{
    kbd_t *k = p->state;
    if (k) {
        if (k->reveal_timer) {
            lv_timer_del(k->reveal_timer);
        }
        wipe(k);
        lv_mem_free(k);
    }
    p->state = NULL;
}

static void reveal_cb(lv_timer_t *t)
{
    kbd_t *k = t->user_data;
    lv_timer_pause(t);
    if (k->reveal >= 0) {
        k->reveal = -1;
        field_show(k);
    }
}

static void kb_ok(void *arg)
{
    kit_page_t *ed = arg;
    if (ed != kit_editor_active() || !ed->state) {
        return;
    }
    kbd_t *k = ed->state;
    ed->state = NULL;   /* detached: kit_editor_done() deletes the screen without freeing it */
    if (k->reveal_timer) {
        lv_timer_del(k->reveal_timer);
        k->reveal_timer = NULL;
    }
    char *t = lv_label_get_text(k->label);
    if (t) {
        memset(t, 0, strlen(t));
    }
    k->label = NULL;
    kit_editor_done();
    printf("KIT keyboard ok len=%u\n", (unsigned)k->text.len);
    if (k->on_ok) {
        k->on_ok(k->text.buf, k->ctx);
    }
    wipe(k);
    lv_mem_free(k);
}

static void key_cb(lv_event_t *e)
{
    kit_page_t *ed = lv_event_get_user_data(e);
    kbd_t *k = ed->state;
    if (!k) {
        return;
    }
    lv_obj_t *kb = lv_event_get_target(e);
    const uint16_t id = lv_btnmatrix_get_selected_btn(kb);
    if (id == LV_BTNMATRIX_BTN_NONE) {
        return;
    }
    const kit_key_t key = kit_kb_key(lv_btnmatrix_get_btn_text(kb, id));
    const uint8_t shift = k->kbs.shift;
    if (kit_kb_apply(&k->kbs, key, lv_tick_get())) {
        show_map(k);
    } else if (k->kbs.shift != shift) {
        lv_obj_invalidate(k->kb);   /* one letter to locked: the same map, the shift key redrawn */
    }
    switch (key.kind) {
    case KIT_KEY_CHAR:
        if (kit_text_insert(&k->text, key.ch)) {
            k->reveal = (k->secret && !k->shown) ? (int)k->text.cur - 1 : -1;
            if (k->reveal >= 0) {
                lv_timer_reset(k->reveal_timer);
                lv_timer_resume(k->reveal_timer);
            }
        }
        break;
    case KIT_KEY_BACKSPACE:
        kit_text_backspace(&k->text);
        k->reveal = -1;
        break;
    case KIT_KEY_MODE:
        return;
    case KIT_KEY_OK:
        if (k->text.len < k->min_len) {
            k->short_refused = true;
            printf("KIT keyboard OK refused: len=%u under %u\n", (unsigned)k->text.len, (unsigned)k->min_len);
            field_show(k);
            return;
        }
        kit_defer(kb_ok, ed);
        return;
    default:
        return;
    }
    k->short_refused = false;
    field_show(k);
}

static void eye_cb(lv_event_t *e)
{
    kbd_t *k = ((kit_page_t *)lv_event_get_user_data(e))->state;
    if (k) {
        k->shown = !k->shown;
        k->reveal = -1;
        field_show(k);
    }
}

static void cursor_cb(lv_event_t *e)
{
    kbd_t *k = ((kit_page_t *)lv_event_get_user_data(e))->state;
    if (!k) {
        return;
    }
    lv_obj_t *b = lv_event_get_target(e);
    if ((intptr_t)lv_obj_get_user_data(b) < 0) {
        kit_text_left(&k->text);
    } else {
        kit_text_right(&k->text);
    }
    k->reveal = -1;
    field_show(k);
}

static void style_matrix(lv_obj_t *m, const lv_font_t *font)
{
    lv_obj_remove_style_all(m);
    lv_obj_set_style_bg_color(m, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(m, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(m, 2, 0);
    lv_obj_set_style_pad_row(m, 4, 0);
    lv_obj_set_style_pad_column(m, 4, 0);
    const lv_color_t btn = lv_color_hex(CYGM_BTN_BG);
    lv_obj_set_style_bg_color(m, btn, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(m, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_border_color(m, lv_color_mix(lv_color_hex(CYGM_EDGE), btn, CYGM_EDGE_OPA), LV_PART_ITEMS);
    lv_obj_set_style_border_opa(m, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_border_width(m, 1, LV_PART_ITEMS);
    lv_obj_set_style_radius(m, 6, LV_PART_ITEMS);
    lv_obj_set_style_text_color(m, lv_color_hex(COLOR_TEXT_WHITE), LV_PART_ITEMS);
    lv_obj_set_style_text_font(m, font, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(m, lv_color_hex(CYGM_PANEL_BG), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(m, lv_color_hex(COLOR_ACCENT_LIGHT), LV_PART_ITEMS | LV_STATE_CHECKED);
    kit_no_focus(m);
}

static lv_obj_t *field_button(lv_obj_t *parent, lv_coord_t x, const char *sym, lv_event_cb_t cb, kit_page_t *ed,
                              intptr_t tag)
{
    lv_obj_t *b = kit_button(parent, sym, &lv_font_montserrat_20, CYGM_BTN_BG, COLOR_TEXT_WHITE);
    lv_obj_set_pos(b, x, FIELD_Y);
    lv_obj_set_size(b, FIELD_BTN, FIELD_BTN);
    lv_obj_set_user_data(b, (void *)tag);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ed);
    return b;
}

void kit_keyboard_open(const kit_text_req_t *r)
{
    if (!r) {
        return;
    }
    for (int m = 0; m < KIT_KB_MAPS; m++) {
        if (kit_kb_key_count(m) != KB_KEYS) {
            printf("KIT keyboard: map %d has %u keys, the control map %d\n", m, (unsigned)kit_kb_key_count(m), KB_KEYS);
            return;
        }
    }
    const kit_page_opts_t o = {.on_back = r->on_cancel, .ctx = r->ctx};
    kit_page_t *ed = kit_screen_new(r->title, &o, KIT_ED_KEYBOARD, false);
    if (!ed) {
        return;
    }
    kbd_t *k = lv_mem_alloc(sizeof(*k));
    if (!k) {
        lv_obj_del(ed->scr);
        return;
    }
    memset(k, 0, sizeof(*k));
    kit_text_init(&k->text, r->initial, r->max_len);
    k->min_len = r->min_len > k->text.max ? k->text.max : r->min_len;
    k->secret = r->secret;
    k->reveal = -1;
    k->on_ok = r->on_ok;
    k->ctx = r->ctx;
    ed->state = k;
    ed->on_delete = kbd_delete;

    k->counter = ui_label(ed->header, &lv_font_montserrat_16, COLOR_TEXT_GRAY, "");
    lv_obj_align(k->counter, LV_ALIGN_RIGHT_MID, -10, 0);
    lv_obj_set_width(ed->title, UI_W - (KIT_BACK_W + 4) - 90);

    const int nbtn = k->secret ? 3 : 2;
    const lv_coord_t fw = UI_W - 2 * FIELD_X - nbtn * (FIELD_BTN + 4);
    lv_obj_t *f = ui_plain(ed->body);
    lv_obj_set_pos(f, FIELD_X, FIELD_Y);
    lv_obj_set_size(f, fw, FIELD_H);
    kit_style_button(f, CYGM_PANEL_BG);
    k->avail = fw - 2 * FIELD_PAD - 2;
    k->label = ui_label(f, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "");
    lv_label_set_long_mode(k->label, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(k->label, fw - FIELD_PAD - 2);
    lv_obj_align(k->label, LV_ALIGN_LEFT_MID, FIELD_PAD, 0);
    k->cursor = ui_plain(f);
    lv_obj_set_size(k->cursor, 2, 26);
    lv_obj_set_style_bg_color(k->cursor, lv_color_hex(COLOR_ACCENT_LIGHT), 0);
    lv_obj_set_style_bg_opa(k->cursor, LV_OPA_COVER, 0);
    lv_obj_set_y(k->cursor, (FIELD_H - 26) / 2 - 1);

    lv_coord_t bx = FIELD_X + fw + 4;
    if (k->secret) {
        lv_obj_t *eye = field_button(ed->body, bx, LV_SYMBOL_EYE_CLOSE, eye_cb, ed, 0);
        k->eye_label = lv_obj_get_child(eye, 0);
        bx += FIELD_BTN + 4;
    }
    field_button(ed->body, bx, LV_SYMBOL_LEFT, cursor_cb, ed, -1);
    field_button(ed->body, bx + FIELD_BTN + 4, LV_SYMBOL_RIGHT, cursor_cb, ed, 1);
    if (k->min_len) {
        /* Between the field and the keys; red after an OK that was too short. */
        char h[40];
        snprintf(h, sizeof(h), "At least %u character%s", (unsigned)k->min_len, k->min_len == 1 ? "" : "s");
        k->hint = ui_label(ed->body, &lv_font_montserrat_14, COLOR_TEXT_GRAY, h);
        lv_obj_set_pos(k->hint, FIELD_X + FIELD_PAD, FIELD_Y + FIELD_H + 6);
    }

    k->kb = lv_keyboard_create(ed->body);
    style_matrix(k->kb, &lv_font_montserrat_20);
    lv_obj_set_pos(k->kb, 0, KB_ROWS_Y);
    lv_obj_set_size(k->kb, UI_W, KB_H);
    for (int m = 0; m < KIT_KB_MAPS; m++) {
        lv_keyboard_set_map(k->kb, (lv_keyboard_mode_t)(LV_KEYBOARD_MODE_USER_1 + m), (const char **)kit_kb_map[m],
                            KB_CTRL);
    }
    /* The stock handler knows only its own mode keys and writes into a textarea; this one does
     * every key against the kit's buffer. */
    lv_obj_remove_event_cb(k->kb, lv_keyboard_def_event_cb);
    lv_obj_add_event_cb(k->kb, key_cb, LV_EVENT_VALUE_CHANGED, ed);
    lv_obj_add_event_cb(k->kb, shift_draw_cb, LV_EVENT_DRAW_PART_BEGIN, ed);
    static const lv_event_code_t PREVIEW_EVENTS[] = {LV_EVENT_PRESSED, LV_EVENT_PRESSING, LV_EVENT_RELEASED,
                                                     LV_EVENT_PRESS_LOST};
    for (size_t i = 0; i < sizeof(PREVIEW_EVENTS) / sizeof(PREVIEW_EVENTS[0]); i++) {
        lv_obj_add_event_cb(k->kb, preview_cb, PREVIEW_EVENTS[i], ed);
    }
    kit_kb_init(&k->kbs);
    k->shift_btn = (uint16_t)kit_kb_shift_key(KIT_KB_UPPER);
    show_map(k);

    /* Created after the keys, so it draws over them; not clickable, so a press goes through to the key. */
    k->bubble = ui_plain(ed->body);
    lv_obj_set_size(k->bubble, KIT_BUBBLE_W, KIT_BUBBLE_H);
    lv_obj_set_style_bg_color(k->bubble, ui_card_color(), 0);
    lv_obj_set_style_bg_opa(k->bubble, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(k->bubble, lv_color_hex(COLOR_ACCENT_LIGHT), 0);
    lv_obj_set_style_border_opa(k->bubble, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(k->bubble, 1, 0);
    lv_obj_set_style_radius(k->bubble, 8, 0);
    k->bubble_label = ui_label(k->bubble, &lv_font_montserrat_40, COLOR_TEXT_WHITE, "");
    lv_label_set_text_static(k->bubble_label, k->preview);
    lv_obj_center(k->bubble_label);
    lv_obj_add_flag(k->bubble, LV_OBJ_FLAG_HIDDEN);
    k->preview_btn = LV_BTNMATRIX_BTN_NONE;

    k->reveal_timer = lv_timer_create(reveal_cb, REVEAL_MS, k);
    lv_timer_pause(k->reveal_timer);
    field_show(k);
    kit_editor_show(ed);
    printf("KIT keyboard open max=%u min=%u secret=%d initial_len=%u\n", (unsigned)k->text.max, (unsigned)k->min_len,
           k->secret, (unsigned)k->text.len);
}

lv_obj_t *kit_keyboard_matrix(void)
{
    kbd_t *k = kbd();
    return k ? k->kb : NULL;
}

int kit_keyboard_map(void)
{
    kbd_t *k = kbd();
    return k ? k->kbs.map : -1;
}

int kit_keyboard_shift(void)
{
    kbd_t *k = kbd();
    return k ? k->kbs.shift : -1;
}

lv_obj_t *kit_keyboard_bubble(void)
{
    kbd_t *k = kbd();
    return k ? k->bubble : NULL;
}

void kit_keyboard_debug(int map, bool shown)
{
    kbd_t *k = kbd();
    if (k) {
        kit_kb_show(&k->kbs, map);
        show_map(k);
        lv_obj_invalidate(k->kb);   /* the shift look may change on the map already shown */
        k->shown = shown && k->secret;
        field_show(k);
    }
}

/* ---- keypad ---- */

static const char *const KP_MAP[] = {
    "1", "2", "3", KIT_SYM_BACKSPACE, "\n",
    "4", "5", "6", ".", "\n",
    "7", "8", "9", "0", "\n",
    "Cancel", "OK", "",
};
#define KP_DOT 7   /* index of "." among the keys */
static const lv_btnmatrix_ctrl_t KP_CTRL[] = {
    KEY(1), KEY(1), KEY(1), 1,
    KEY(1), KEY(1), KEY(1), KEY(1),
    KEY(1), KEY(1), KEY(1), KEY(1),
    SPEC(2), SPEC(2),
};

typedef struct {
    kit_num_t num;
    int32_t min, max, pick;
    bool glucose, mmol, refused;
    cygm_setting_id_t id;
    const kit_store_t *store;
    int32_t before;
    char title[48];
    lv_obj_t *field, *value, *unit, *err;
} kpd_t;

static kpd_t *kpd(void)
{
    kit_page_t *ed = kit_editor_active();
    return (ed && ed->editor == KIT_ED_KEYPAD) ? ed->state : NULL;
}

static void kp_show(kpd_t *k)
{
    ui_set_text(k->value, k->num.buf);
    const uint32_t ink = k->refused ? COLOR_TEXT_RED : COLOR_TEXT_WHITE;
    ui_set_text_color(k->value, ink);
    const lv_color_t edge = k->refused ? lv_color_hex(COLOR_RED)
                                       : lv_color_mix(lv_color_hex(CYGM_EDGE), lv_color_hex(CYGM_PANEL_BG), CYGM_EDGE_OPA);
    if (lv_obj_get_style_border_color(k->field, 0).full != edge.full) {
        lv_obj_set_style_border_color(k->field, edge, 0);
    }
    const lv_coord_t bw = k->refused ? 2 : 1;
    if (lv_obj_get_style_border_width(k->field, 0) != bw) {
        lv_obj_set_style_border_width(k->field, bw, 0);
    }
    ui_set_hidden(k->err, !k->refused);
}

static void kp_delete(kit_page_t *p)
{
    lv_mem_free(p->state);
    p->state = NULL;
}

static void kp_commit(void *arg)
{
    kit_page_t *ed = arg;
    if (ed != kit_editor_active() || !ed->state) {
        return;
    }
    kpd_t *k = ed->state;
    const int32_t v = k->pick, before = k->before;
    const cygm_setting_id_t id = k->id;
    const kit_store_t *store = k->store;
    char title[sizeof(k->title)];
    memcpy(title, k->title, sizeof(title));
    kit_editor_done();
    printf("KIT keypad ok value=%ld\n", (long)v);
    const cygm_set_err_t err = kit_commit(id, store, v, before, title, NULL);
    if (err != CYGM_SET_OK) {
        printf("KIT keypad set id=%u refused: err %d\n", (unsigned)id, (int)err);
        kit_toast("Could not change that", NULL, NULL);
    }
    kit_refresh_soon();
}

static void kp_cancel(void *arg)
{
    if (arg == kit_editor_active()) {
        printf("KIT keypad cancel\n");
        kit_editor_close();
    }
}

/* OK: a value inside the range closes the keypad (deferred); outside it the field turns red. */
static void kp_try_ok(kit_page_t *ed, kpd_t *k)
{
    int32_t v;
    if (!kit_num_value(&k->num, k->min, k->max, &v)) {
        k->refused = true;
        kp_show(k);
        printf("KIT keypad OK refused: entry outside %ld-%ld\n", (long)k->min, (long)k->max);
        return;
    }
    k->pick = v;
    kit_defer(kp_commit, ed);
}

static void kp_key(kit_page_t *ed, kpd_t *k, const char *txt)
{
    if (!strcmp(txt, "OK")) {
        kp_try_ok(ed, k);
        return;
    }
    if (!strcmp(txt, "Cancel")) {
        kit_defer(kp_cancel, ed);
        return;
    }
    const char key = !strcmp(txt, KIT_SYM_BACKSPACE) ? '\b' : txt[0];
    if (kit_num_key(&k->num, key)) {
        k->refused = false;
    }
    kp_show(k);
}

static void kp_cb(lv_event_t *e)
{
    kit_page_t *ed = lv_event_get_user_data(e);
    kpd_t *k = ed->state;
    if (!k) {
        return;
    }
    lv_obj_t *m = lv_event_get_target(e);
    const uint16_t id = lv_btnmatrix_get_selected_btn(m);
    const char *txt = id == LV_BTNMATRIX_BTN_NONE ? NULL : lv_btnmatrix_get_btn_text(m, id);
    if (txt) {
        kp_key(ed, k, txt);
    }
}

void kit_keypad_open_store(const kit_num_req_t *r, cygm_setting_id_t id, const kit_store_t *store)
{
    if (!r || !store) {
        return;
    }
    kit_page_t *ed = kit_screen_new(r->title, NULL, KIT_ED_KEYPAD, false);
    if (!ed) {
        return;
    }
    kpd_t *k = lv_mem_alloc(sizeof(*k));
    if (!k) {
        lv_obj_del(ed->scr);
        return;
    }
    memset(k, 0, sizeof(*k));
    k->min = r->min;
    k->max = r->max;
    k->glucose = r->glucose;
    k->mmol = r->glucose && kit_units_mmol();
    k->id = id;
    k->store = store;
    k->before = r->initial;
    kit_text_cut(k->title, sizeof(k->title), r->title);
    kit_num_init(&k->num, k->glucose, k->mmol, r->initial);
    ed->state = k;
    ed->on_delete = kp_delete;

    const lv_coord_t lw = 196;
    k->field = ui_plain(ed->body);
    lv_obj_set_pos(k->field, 8, 10);
    lv_obj_set_size(k->field, lw, 64);
    kit_style_button(k->field, CYGM_PANEL_BG);
    k->value = ui_label(k->field, &lv_font_montserrat_28, COLOR_TEXT_WHITE, "");
    lv_obj_align(k->value, LV_ALIGN_LEFT_MID, 12, 0);
    const char *unit = !k->glucose ? "" : k->mmol ? "mmol/L" : "mg/dL";
    k->unit = ui_label(k->field, &lv_font_montserrat_16, COLOR_TEXT_GRAY, unit);
    lv_obj_align(k->unit, LV_ALIGN_RIGHT_MID, -10, 2);

    char lo[12], hi[12], range[64];
    if (k->glucose) {
        kit_fmt_glucose((int)k->min, k->mmol, lo, sizeof(lo));
        kit_fmt_glucose((int)k->max, k->mmol, hi, sizeof(hi));
    } else {
        snprintf(lo, sizeof(lo), "%ld", (long)k->min);
        snprintf(hi, sizeof(hi), "%ld", (long)k->max);
    }
    snprintf(range, sizeof(range), "From %s to %s%s%s", lo, hi, unit[0] ? " " : "", unit);
    lv_obj_t *rl = ui_label(ed->body, &lv_font_montserrat_16, COLOR_TEXT_GRAY, range);
    lv_label_set_long_mode(rl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(rl, lw);
    lv_obj_set_pos(rl, 8, 84);
    k->err = ui_label(ed->body, &lv_font_montserrat_16, COLOR_RED, "Out of range. Change it and press OK.");
    lv_label_set_long_mode(k->err, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(k->err, lw);
    lv_obj_set_pos(k->err, 8, 140);

    lv_obj_t *m = lv_btnmatrix_create(ed->body);
    style_matrix(m, &lv_font_montserrat_24);
    lv_obj_set_pos(m, 212, 2);
    lv_obj_set_size(m, UI_W - 212 - 2, UI_H - KIT_HEADER_H - 4);
    lv_btnmatrix_set_map(m, (const char **)KP_MAP);
    lv_btnmatrix_set_ctrl_map(m, KP_CTRL);
    if (!k->mmol) {
        lv_btnmatrix_set_btn_ctrl(m, KP_DOT, LV_BTNMATRIX_CTRL_HIDDEN);
    }
    lv_obj_add_event_cb(m, kp_cb, LV_EVENT_VALUE_CHANGED, ed);
    kp_show(k);
    kit_editor_show(ed);
    printf("KIT keypad open range=%ld-%ld glucose=%d mmol=%d\n", (long)k->min, (long)k->max, k->glucose, k->mmol);
}

void kit_keypad_debug(const char *keys, bool press_ok)
{
    kpd_t *k = kpd();
    kit_page_t *ed = kit_editor_active();
    if (!k || !keys) {
        return;
    }
    for (const char *p = keys; *p; p++) {
        const char s[2] = {*p == 'b' ? '\b' : *p, 0};
        kp_key(ed, k, *p == 'b' ? KIT_SYM_BACKSPACE : s);
    }
    if (press_ok) {
        kp_try_ok(ed, k);
    }
}

/* ---- the keypad as a modal over an editor (kit_numpad_open) ---- */

#define NUMPAD_MAGIC 0x4B4E5044u

typedef struct {
    uint32_t magic;
    kit_num_t num;
    uint32_t gen;
    bool refused, done;
    lv_obj_t *field, *value, *err;
    bool (*ok)(const char *text, char *msg, size_t n, void *ctx);
    void (*cancel)(void *ctx);
    void *ctx;
} numpad_t;

static void np_show(numpad_t *np)
{
    ui_set_text(np->value, np->num.buf);
    ui_set_text_color(np->value, np->refused ? COLOR_TEXT_RED : COLOR_TEXT_WHITE);
    const lv_color_t edge = np->refused ? lv_color_hex(COLOR_RED)
                                        : lv_color_mix(lv_color_hex(CYGM_EDGE), lv_color_hex(CYGM_PANEL_BG), CYGM_EDGE_OPA);
    if (lv_obj_get_style_border_color(np->field, 0).full != edge.full) {
        lv_obj_set_style_border_color(np->field, edge, 0);
    }
    const lv_coord_t bw = np->refused ? 2 : 1;
    if (lv_obj_get_style_border_width(np->field, 0) != bw) {
        lv_obj_set_style_border_width(np->field, bw, 0);
    }
    ui_set_hidden(np->err, !np->refused);
}

static void np_delete_cb(lv_event_t *e)
{
    numpad_t *np = lv_event_get_user_data(e);
    np->magic = 0;
    lv_mem_free(np);
}

static void np_cb(lv_event_t *e)
{
    numpad_t *np = lv_event_get_user_data(e);
    if (!np || np->magic != NUMPAD_MAGIC || np->done) {
        return;
    }
    lv_obj_t *m = lv_event_get_target(e);
    const uint16_t id = lv_btnmatrix_get_selected_btn(m);
    const char *txt = id == LV_BTNMATRIX_BTN_NONE ? NULL : lv_btnmatrix_get_btn_text(m, id);
    if (!txt) {
        return;
    }
    if (!strcmp(txt, "OK")) {
        char msg[160] = "";
        if (np->ok && !np->ok(np->num.buf, msg, sizeof(msg), np->ctx)) {
            np->refused = true;
            ui_set_text(np->err, msg);
            np_show(np);
            printf("KIT numpad OK refused: %s\n", msg);
            return;
        }
        np->done = true;
        printf("KIT numpad ok\n");
        kit_modal_close_later(np->gen);
        return;
    }
    if (!strcmp(txt, "Cancel")) {
        np->done = true;
        printf("KIT numpad cancel\n");
        if (np->cancel) {
            np->cancel(np->ctx);
        }
        kit_modal_close_later(np->gen);
        return;
    }
    const char key = !strcmp(txt, KIT_SYM_BACKSPACE) ? '\b' : txt[0];
    if (kit_num_key(&np->num, key)) {
        np->refused = false;
    }
    np_show(np);
}

bool kit_numpad_open(const kit_numpad_req_t *r)
{
    if (!r) {
        return false;
    }
    numpad_t *np = lv_mem_alloc(sizeof(*np));
    if (!np) {
        printf("KIT numpad alloc failed\n");
        return false;
    }
    memset(np, 0, sizeof(*np));
    np->magic = NUMPAD_MAGIC;
    np->ok = r->ok;
    np->cancel = r->cancel;
    np->ctx = r->ctx;
    kit_num_init_text(&np->num, r->glucose, r->mmol, r->initial, r->max_int);
    lv_obj_t *bd = kit_modal_open(&np->gen);
    lv_obj_add_event_cb(bd, np_delete_cb, LV_EVENT_DELETE, np);

    /* The same layout as the keypad screen, without its header: the name, the field, the range, the reason. */
    const lv_coord_t lw = 196;
    lv_obj_t *t = ui_label(bd, &lv_font_montserrat_20, COLOR_TEXT_WHITE, r->title ? r->title : "");
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_size(t, lw, lv_font_montserrat_20.line_height);
    lv_obj_set_pos(t, 10, 10);
    np->field = ui_plain(bd);
    lv_obj_set_pos(np->field, 8, 44);
    lv_obj_set_size(np->field, lw, 64);
    kit_style_button(np->field, CYGM_PANEL_BG);
    np->value = ui_label(np->field, &lv_font_montserrat_28, COLOR_TEXT_WHITE, "");
    lv_obj_align(np->value, LV_ALIGN_LEFT_MID, 12, 0);
    lv_obj_t *u = ui_label(np->field, &lv_font_montserrat_16, COLOR_TEXT_GRAY, r->unit ? r->unit : "");
    lv_obj_align(u, LV_ALIGN_RIGHT_MID, -10, 2);
    lv_obj_t *rl = ui_label(bd, &lv_font_montserrat_16, COLOR_TEXT_GRAY, r->range ? r->range : "");
    lv_label_set_long_mode(rl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(rl, lw);
    lv_obj_set_pos(rl, 8, 116);
    np->err = ui_label(bd, &lv_font_montserrat_16, COLOR_RED, "");
    lv_label_set_long_mode(np->err, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(np->err, lw);
    lv_obj_set_pos(np->err, 8, 164);

    lv_obj_t *m = lv_btnmatrix_create(bd);
    style_matrix(m, &lv_font_montserrat_24);
    lv_obj_set_pos(m, 212, 2);
    lv_obj_set_size(m, UI_W - 212 - 2, UI_H - 4);
    lv_btnmatrix_set_map(m, (const char **)KP_MAP);
    lv_btnmatrix_set_ctrl_map(m, KP_CTRL);
    if (!np->num.mmol) {
        lv_btnmatrix_set_btn_ctrl(m, KP_DOT, LV_BTNMATRIX_CTRL_HIDDEN);
    }
    lv_obj_add_event_cb(m, np_cb, LV_EVENT_VALUE_CHANGED, np);
    np_show(np);
    kit_touch_activity();
    printf("KIT numpad open: %s\n", r->range ? r->range : "");
    return true;
}
