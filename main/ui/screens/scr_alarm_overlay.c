/*
 * The overlay drawn on the active page's screen, above the kit's three-page stack: a full-screen
 * panel with a header and a scrolling list (the tone picker). It is a child of the page's screen, so
 * a page deleted by Back, an idle return or the alarm screen's return home takes it along; its state
 * is freed on LV_EVENT_DELETE. Nothing is deleted inside an event: a close is deferred and checks a
 * generation number, so a stale one never touches a newer overlay.
 */
#include "scr_alarm_ui.h"

#include <stdio.h>
#include <string.h>

#include "board_config.h"

#define OV_HEADER_H 44
#define OV_ROW_H    56
#define OV_PAD      6
#define OV_PAD_R    12

typedef struct {
    void (*on_gone)(void *ctx);
    void *ctx;
} ov_state_t;

static lv_obj_t *s_ov;
static uint32_t s_ov_gen;

static void ov_delete_cb(lv_event_t *e)
{
    ov_state_t *st = lv_event_get_user_data(e);
    if (lv_event_get_target(e) == s_ov) {
        s_ov = NULL;
    }
    if (st->on_gone) {
        st->on_gone(st->ctx);
    }
    lv_mem_free(st);
}

static void ov_close_cb(void *arg)
{
    if (s_ov && (uint32_t)(uintptr_t)arg == s_ov_gen) {
        lv_obj_del(s_ov);
    }
}

void almui_ov_close(void)
{
    if (s_ov) {
        almui_defer(ov_close_cb, (void *)(uintptr_t)s_ov_gen);
    }
}

bool almui_ov_up(void)
{
    return s_ov != NULL;
}

static void ov_back_cb(lv_event_t *e)
{
    (void)e;
    printf("ALMUI overlay back\n");
    almui_ov_close();
}

lv_obj_t *almui_ov_open(const char *title, void (*on_gone)(void *ctx), void *ctx)
{
    if (s_ov) {
        lv_obj_del(s_ov);
    }
    ov_state_t *st = lv_mem_alloc(sizeof(*st));
    if (!st) {
        if (on_gone) {
            on_gone(ctx);
        }
        return NULL;
    }
    st->on_gone = on_gone;
    st->ctx = ctx;

    lv_obj_t *root = ui_plain(lv_scr_act());
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_size(root, UI_W, UI_H);
    lv_obj_set_style_bg_color(root, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    s_ov = root;
    s_ov_gen++;
    lv_obj_add_event_cb(root, ov_delete_cb, LV_EVENT_DELETE, st);

    /* The body first, so the header (created after it) wins where their hit areas overlap. */
    lv_obj_t *b = ui_plain(root);
    lv_obj_set_pos(b, 0, OV_HEADER_H);
    lv_obj_set_size(b, UI_W, UI_H - OV_HEADER_H);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    /* Momentum and elastic are LVGL animations; a drag scrolls without either. */
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN |
                             LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_set_scroll_dir(b, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(b, LV_SCROLLBAR_MODE_AUTO);   /* the tone list always scrolls, so it shows */
    lv_obj_set_style_pad_left(b, OV_PAD, 0);
    lv_obj_set_style_pad_right(b, OV_PAD_R, 0);
    lv_obj_set_style_pad_top(b, OV_PAD, 0);
    lv_obj_set_style_pad_bottom(b, OV_PAD, 0);
    lv_obj_set_style_pad_row(b, 4, 0);
    lv_obj_set_layout(b, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_width(b, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(b, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_top(b, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_bottom(b, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(b, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(b, lv_color_hex(CYGM_EDGE), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_SCROLLBAR);

    lv_obj_t *h = ui_plain(root);
    lv_obj_set_pos(h, 0, 0);
    lv_obj_set_size(h, UI_W, OV_HEADER_H);
    lv_obj_set_style_border_side(h, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(h, 1, 0);
    lv_obj_set_style_border_color(h, lv_color_mix(lv_color_hex(CYGM_EDGE), lv_color_hex(COLOR_BG), CYGM_EDGE_OPA), 0);
    lv_obj_set_style_border_opa(h, LV_OPA_COVER, 0);
    lv_obj_t *back = ui_plain(h);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(back, LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_set_pos(back, 0, 0);
    lv_obj_set_size(back, 48, OV_HEADER_H);
    lv_obj_set_ext_click_area(back, 4);
    lv_obj_t *bl = ui_label(back, &lv_font_montserrat_20, COLOR_ACCENT_LIGHT, LV_SYMBOL_LEFT);
    lv_obj_center(bl);
    lv_obj_add_event_cb(back, ov_back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *t = ui_label(h, &lv_font_montserrat_20, COLOR_TEXT_WHITE, title ? title : "");
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_size(t, UI_W - 52 - 8, lv_font_montserrat_20.line_height);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 52, 0);
    return b;
}

lv_obj_t *almui_ov_row(lv_obj_t *body, const char *label)
{
    lv_obj_t *row = ui_plain(body);
    lv_obj_set_size(row, LV_PCT(100), OV_ROW_H);
    ui_glass_card(row);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_t *l = ui_label(row, &lv_font_montserrat_16, COLOR_TEXT_WHITE, label);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_size(l, 250, lv_font_montserrat_16.line_height);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 14, 0);
    return row;
}
