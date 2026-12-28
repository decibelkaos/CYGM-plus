/*
 * Chips (kit_widgets.h): a card with the title above one line of single-select chips. Up to six share the
 * line equally (about 69 px each with six); more wrap to another line of the same widths. Each chip is a
 * target at least 64 x 48 px and its label is cut with dots at the chip's width. The selected chip has the
 * button blue and a white edge; selected < 0 highlights none. A pick calls on_pick; the screen applies the
 * change and raises its toast, and the tapped chip is highlighted only when the screen says it was stored.
 */
#include "kit_internal.h"
#include "kit_widgets.h"

#include <stdio.h>
#include <string.h>

#define CHIPS_MAGIC 0x4B434850u
#define CHIPS_MAX   12
#define CHIP_MIN_W  64
#define CHIP_GAP    6
#define CHIPS_PAD   8           /* the card's side padding around the chips */
#define CHIPS_PER_LINE 6

typedef struct {
    uint32_t magic;
    lv_obj_t *chip[CHIPS_MAX];
    uint8_t n;
    int8_t sel;
    bool (*on_pick)(uint8_t index, void *ctx);
    void *ctx;
} chips_t;

static void chips_delete_cb(lv_event_t *e)
{
    chips_t *c = lv_event_get_user_data(e);
    c->magic = 0;
    lv_mem_free(c);
}

static chips_t *chips_of(lv_obj_t *row)
{
    chips_t *c = row ? lv_obj_get_event_user_data(row, chips_delete_cb) : NULL;
    return (c && c->magic == CHIPS_MAGIC) ? c : NULL;
}

static void chip_look(lv_obj_t *chip, bool on)
{
    ui_set_bg(chip, on ? COLOR_BTN_BLUE : CYGM_BTN_BG, LV_OPA_COVER);
    const lv_color_t edge = on ? lv_color_hex(COLOR_TEXT_WHITE)
                               : lv_color_mix(lv_color_hex(CYGM_EDGE), lv_color_hex(CYGM_BTN_BG), CYGM_EDGE_OPA);
    if (lv_obj_get_style_border_color(chip, 0).full != edge.full) {
        lv_obj_set_style_border_color(chip, edge, 0);
    }
    const lv_coord_t bw = on ? 2 : 1;
    if (lv_obj_get_style_border_width(chip, 0) != bw) {
        lv_obj_set_style_border_width(chip, bw, 0);
    }
}

void kit_chips_select(lv_obj_t *row, int8_t selected)
{
    chips_t *c = chips_of(row);
    if (!c) {
        return;
    }
    c->sel = selected;
    for (uint8_t i = 0; i < c->n; i++) {
        chip_look(c->chip[i], i == selected);
    }
}

static void chip_click_cb(lv_event_t *e)
{
    lv_obj_t *chip = lv_event_get_target(e);
    lv_obj_t *row = lv_event_get_user_data(e);
    chips_t *c = chips_of(row);
    if (!c) {
        return;
    }
    const uint8_t i = (uint8_t)(uintptr_t)lv_obj_get_user_data(chip);
    printf("KIT chip %u picked\n", (unsigned)i);
    const bool stored = c->on_pick ? c->on_pick(i, c->ctx) : true;
    /* The screen may have rebuilt the page in its callback. */
    if (!lv_obj_is_valid(row) || !(c = chips_of(row))) {
        return;
    }
    if (stored) {
        kit_chips_select(row, (int8_t)i);
    } else {
        printf("KIT chip %u not stored: the highlight stays on %d\n", (unsigned)i, (int)c->sel);
    }
}

lv_obj_t *kit_row_chips(lv_obj_t *body, const char *title, const char *const *labels, uint8_t n, int8_t selected,
                        bool (*on_pick)(uint8_t index, void *ctx), void *ctx)
{
    if (!body) {
        return NULL;
    }
    if (n > CHIPS_MAX) {
        n = CHIPS_MAX;
    }
    chips_t *c = lv_mem_alloc(sizeof(*c));
    if (!c) {
        printf("KIT chips alloc failed\n");
        return NULL;
    }
    memset(c, 0, sizeof(*c));
    c->magic = CHIPS_MAGIC;
    c->n = n;
    c->on_pick = on_pick;
    c->ctx = ctx;

    lv_obj_t *row = ui_plain(body);
    ui_glass_card(row);
    kit_no_focus(row);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(row, CHIPS_PAD, 0);
    lv_obj_set_style_pad_ver(row, 8, 0);
    lv_obj_set_style_pad_row(row, 6, 0);
    lv_obj_set_layout(row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_event_cb(row, chips_delete_cb, LV_EVENT_DELETE, c);

    /* The title lines up with the other rows' titles; the chips use the card's full width. */
    lv_obj_t *t = ui_label(row, &lv_font_montserrat_16, COLOR_TEXT_WHITE, title ? title : "");
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_size(t, LV_PCT(100), lv_font_montserrat_16.line_height);
    lv_obj_set_style_pad_left(t, KIT_ROW_INSET - CHIPS_PAD, 0);

    /* Up to CHIPS_PER_LINE chips share one line equally; more wrap to further lines of the same widths. */
    lv_obj_t *line = ui_plain(row);
    lv_obj_set_width(line, LV_PCT(100));
    lv_obj_update_layout(row);
    const lv_coord_t lw = lv_obj_get_content_width(line);
    const uint8_t per = n < CHIPS_PER_LINE ? (n ? n : 1) : CHIPS_PER_LINE;
    lv_coord_t w = (lw - (per - 1) * CHIP_GAP) / per;
    if (w < CHIP_MIN_W) {
        w = CHIP_MIN_W;
    }
    const uint8_t lines = (uint8_t)((n + per - 1) / per);
    lv_obj_set_height(line, lines ? lines * UI_HIT_MIN + (lines - 1) * CHIP_GAP : 0);
    for (uint8_t i = 0; i < n; i++) {
        const char *txt = labels && labels[i] ? labels[i] : "";
        lv_obj_t *chip = kit_button(line, txt, &lv_font_montserrat_16, CYGM_BTN_BG, COLOR_TEXT_WHITE);
        lv_obj_set_size(chip, w, UI_HIT_MIN);
        lv_obj_set_pos(chip, (lv_coord_t)((i % per) * (w + CHIP_GAP)), (lv_coord_t)((i / per) * (UI_HIT_MIN + CHIP_GAP)));
        /* A label longer than its chip is cut with dots, never drawn past the edge. */
        lv_obj_t *l = lv_obj_get_child(chip, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_size(l, w - 8, lv_font_montserrat_16.line_height);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
        lv_obj_set_user_data(chip, (void *)(uintptr_t)i);
        lv_obj_add_event_cb(chip, chip_click_cb, LV_EVENT_CLICKED, row);
        c->chip[i] = chip;
    }
    kit_chips_select(row, selected);
    return row;
}
