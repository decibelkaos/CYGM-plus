#include "ui_theme.h"

#include <stdio.h>
#include <string.h>
#include "kit_logic.h"

uint32_t ui_zone_rgb(int v, const cygm_thresholds_t *t)
{
    /* A tier that is switched off reports a threshold of 0, which is "no line here", not a line at
     * zero: without the > 0 tests a unit with High off drew every reading orange. */
    if ((t->urgent_low > 0 && v <= t->urgent_low) || (t->urgent_high > 0 && v >= t->urgent_high)) {
        return COLOR_RED;
    }
    if (t->low > 0 && v <= t->low) {
        return COLOR_YELLOW;
    }
    if (t->high > 0 && v >= t->high) {
        return COLOR_ORANGE;
    }
    return COLOR_GREEN;
}

/* The one conversion lives in kit_logic.c, which has no LVGL so the host suite can test it. */
void ui_fmt_glucose(int mgdl, bool mmol, char *buf, size_t n)
{
    kit_fmt_glucose(mgdl, mmol, buf, n);
}

lv_obj_t *ui_plain(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, uint32_t rgb, const char *txt)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(rgb), 0);
    lv_label_set_text(l, txt);
    return l;
}

lv_color_t ui_card_color(void)
{
    return lv_color_mix(lv_color_hex(CYGM_CARD_BG), lv_color_hex(COLOR_BG), CYGM_CARD_OPA);
}

/* Cards only ever sit on the black field, so their 235 and 140 opacities are mixed in here once:
 * the same pixels, but an opaque fill per redraw instead of a blend into the PSRAM frame
 * buffer (about 0.29 us/px blended on this board). */
void ui_glass_card(lv_obj_t *obj)
{
    const lv_color_t card = ui_card_color();
    lv_obj_set_style_bg_color(obj, card, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(obj, lv_color_mix(lv_color_hex(CYGM_EDGE), card, CYGM_EDGE_OPA), 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_radius(obj, 10, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
}

void ui_set_text(lv_obj_t *label, const char *txt)
{
    if (strcmp(lv_label_get_text(label), txt) != 0) {
        lv_label_set_text(label, txt);
    }
}

void ui_set_text_color(lv_obj_t *obj, uint32_t rgb)
{
    const lv_color_t c = lv_color_hex(rgb);
    if (lv_obj_get_style_text_color(obj, 0).full != c.full) {
        lv_obj_set_style_text_color(obj, c, 0);
    }
}

void ui_set_bg(lv_obj_t *obj, uint32_t rgb, lv_opa_t opa)
{
    const lv_color_t c = lv_color_hex(rgb);
    if (lv_obj_get_style_bg_color(obj, 0).full != c.full) {
        lv_obj_set_style_bg_color(obj, c, 0);
    }
    if (lv_obj_get_style_bg_opa(obj, 0) != opa) {
        lv_obj_set_style_bg_opa(obj, opa, 0);
    }
}

void ui_set_hidden(lv_obj_t *obj, bool hidden)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) != hidden) {
        if (hidden) {
            lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
        }
    }
}
