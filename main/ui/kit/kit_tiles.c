/*
 * Tiles (kit_widgets.h): a two-column grid in a page body. With eight tiles or fewer the tile height
 * is chosen so that all of them fit the body without scrolling; the grid is laid out again on every
 * kit_tile(). A tile's status line comes from its status function on the kit's 250 ms redraw; a tile in
 * the attention tone gets the attention colour on its status and its edge, and the status words say why
 * (the caller writes them: colour is never the only signal).
 */
#include "kit_internal.h"
#include "kit_widgets.h"

#include <stdio.h>
#include <string.h>

#include "board_config.h"

#define TILE_MAGIC  0x4B54494Cu
#define TILE_GAP    6
#define TILE_MIN_H  56
#define TILE_INSET  12

typedef struct {
    uint32_t magic;
    lv_obj_t *obj, *title, *status;
    char shown[64];                  /* the status last set (the label may hold a dotted cut) */
    kit_tile_status_fn status_fn;
    kit_open_fn open;
    void *ctx;
} tile_t;

static void tile_delete_cb(lv_event_t *e)
{
    tile_t *t = lv_event_get_user_data(e);
    t->magic = 0;
    lv_mem_free(t);
}

static tile_t *tile_of(lv_obj_t *o)
{
    tile_t *t = lv_obj_get_event_user_data(o, tile_delete_cb);
    return (t && t->magic == TILE_MAGIC) ? t : NULL;
}

static void tile_refresh(void *ctx, bool force)
{
    (void)force;
    tile_t *t = ctx;
    if (!t->status_fn) {
        return;
    }
    char buf[64] = "";
    const kit_tile_tone_t tone = t->status_fn(buf, sizeof(buf), t->ctx);
    buf[sizeof(buf) - 1] = '\0';
    kit_set_dot_text(t->status, t->shown, sizeof(t->shown), buf);
    const bool att = tone == KIT_TILE_ATTENTION;
    ui_set_text_color(t->status, att ? COLOR_ORANGE : COLOR_TEXT_GRAY);
    const lv_color_t edge = att ? lv_color_hex(COLOR_ORANGE)
                                : lv_color_mix(lv_color_hex(CYGM_EDGE), ui_card_color(), CYGM_EDGE_OPA);
    if (lv_obj_get_style_border_color(t->obj, 0).full != edge.full) {
        lv_obj_set_style_border_color(t->obj, edge, 0);
    }
    const lv_coord_t bw = att ? 2 : 1;
    if (lv_obj_get_style_border_width(t->obj, 0) != bw) {
        lv_obj_set_style_border_width(t->obj, bw, 0);
    }
}

static void tile_click_cb(lv_event_t *e)
{
    tile_t *t = lv_event_get_user_data(e);
    if (t->open) {
        t->open(t->ctx);
    }
}

/* Sizes every tile in the body: two columns, rows filling the height left under anything placed before the
 * first tile (a kit_note()) when they fit. */
static void layout(lv_obj_t *body)
{
    lv_obj_update_layout(body);
    const lv_coord_t cw = lv_obj_get_content_width(body);
    lv_coord_t ch = lv_obj_get_content_height(body);
    uint32_t n = 0;
    bool seen_tile = false;
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(body); i++) {
        lv_obj_t *c = lv_obj_get_child(body, (int32_t)i);
        if (tile_of(c)) {
            n++;
            seen_tile = true;
        } else if (!seen_tile && !lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) {
            ch -= lv_obj_get_height(c) + TILE_GAP;
        }
    }
    const lv_coord_t rows = (lv_coord_t)((n + 1) / 2);
    lv_coord_t h = rows ? (ch - (rows - 1) * TILE_GAP) / rows : TILE_MIN_H;
    if (n > 8) {
        h = TILE_MIN_H + 8;
    } else if (h < TILE_MIN_H) {
        h = TILE_MIN_H;   /* they do not fit: the body scrolls by the difference */
    }
    const lv_coord_t w = (cw - TILE_GAP) / 2;
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(body); i++) {
        tile_t *t = tile_of(lv_obj_get_child(body, (int32_t)i));
        if (!t) {
            continue;
        }
        lv_obj_set_size(t->obj, w, h);
        lv_obj_set_size(t->title, w - 2 * TILE_INSET, lv_font_montserrat_16.line_height);
        lv_obj_set_size(t->status, w - 2 * TILE_INSET, lv_font_montserrat_14.line_height);
        const lv_coord_t block = lv_font_montserrat_16.line_height + 4 + lv_font_montserrat_14.line_height;
        const lv_coord_t y0 = (h - block) / 2;
        lv_obj_set_pos(t->title, TILE_INSET, y0);
        lv_obj_set_pos(t->status, TILE_INSET, y0 + lv_font_montserrat_16.line_height + 4);
    }
}

lv_obj_t *kit_note(lv_obj_t *body, const char *text)
{
    if (!body) {
        return NULL;
    }
    const char *t = text ? text : "";
    const lv_font_t *f = &lv_font_montserrat_14;
    lv_obj_update_layout(body);
    lv_point_t sz;
    lv_txt_get_size(&sz, t, f, 0, 0, lv_obj_get_content_width(body), LV_TEXT_FLAG_NONE);
    lv_obj_t *l = ui_label(body, f, COLOR_TEXT_GRAY, t);
    /* Up to two lines; LONG_DOT cuts only a label whose height is fixed. */
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_size(l, LV_PCT(100), sz.y > f->line_height ? 2 * f->line_height : f->line_height);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

lv_obj_t *kit_tile(lv_obj_t *body, const char *title, kit_tile_status_fn status, kit_open_fn open, void *ctx)
{
    if (!body) {
        return NULL;
    }
    tile_t *t = lv_mem_alloc(sizeof(*t));
    if (!t) {
        printf("KIT tile alloc failed\n");
        return NULL;
    }
    memset(t, 0, sizeof(*t));
    t->magic = TILE_MAGIC;
    t->status_fn = status;
    t->open = open;
    t->ctx = ctx;
    /* The body's column of rows becomes a wrapping row of tiles. */
    if (lv_obj_get_style_flex_flow(body, 0) != LV_FLEX_FLOW_ROW_WRAP) {
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_row(body, TILE_GAP, 0);
        lv_obj_set_style_pad_column(body, TILE_GAP, 0);
    }
    lv_obj_t *o = ui_plain(body);
    ui_glass_card(o);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    kit_no_focus(o);
    lv_obj_add_event_cb(o, tile_delete_cb, LV_EVENT_DELETE, t);
    lv_obj_add_event_cb(o, tile_click_cb, LV_EVENT_CLICKED, t);
    t->obj = o;
    t->title = ui_label(o, &lv_font_montserrat_16, COLOR_TEXT_WHITE, title ? title : "");
    lv_label_set_long_mode(t->title, LV_LABEL_LONG_DOT);
    t->status = ui_label(o, &lv_font_montserrat_14, COLOR_TEXT_GRAY, "");
    lv_label_set_long_mode(t->status, LV_LABEL_LONG_DOT);
    kit_add_refresher(o, tile_refresh, t);
    layout(body);
    tile_refresh(t, true);
    return o;
}
