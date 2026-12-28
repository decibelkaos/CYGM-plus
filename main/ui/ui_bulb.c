/*
 * The bulb, drawn straight into the draw context in a 22-unit design space scaled to the widget, as
 * ui_wxicon.c draws the weather: a globe (centre 11,10, radius 5), a neck of two short uprights under it
 * (x 9 and 13, y 15-19) closed by a base line at y 19, and when lit three short rays above the globe
 * (up, up-left, up-right). Lit: the globe filled; off: its 2 px outline only, and no rays.
 */
#include "ui_bulb.h"

#include "ui_theme.h"

/* The object's user data: the colour in the low 24 bits, LIT, and SET once ui_bulb_set() ran. */
#define LIT (1u << 24)
#define SET (1u << 25)

#define S(sz, v) (((v) * (sz) + 11) / 22)

static void line(lv_draw_ctx_t *ctx, const lv_area_t *a, int sz, int x1, int y1, int x2, int y2, lv_color_t c)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = c;
    d.width = (lv_coord_t)(sz / 11 < 2 ? 2 : sz / 11);
    d.round_start = 1;
    d.round_end = 1;
    const lv_point_t p1 = {(lv_coord_t)(a->x1 + S(sz, x1)), (lv_coord_t)(a->y1 + S(sz, y1))};
    const lv_point_t p2 = {(lv_coord_t)(a->x1 + S(sz, x2)), (lv_coord_t)(a->y1 + S(sz, y2))};
    lv_draw_line(ctx, &d, &p1, &p2);
}

static void draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    const uint32_t v = (uint32_t)(uintptr_t)lv_obj_get_user_data(obj);
    if (!(v & SET)) {
        return;
    }
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    const int sz = lv_area_get_width(&a);
    const lv_color_t c = lv_color_hex(v & 0xFFFFFFu);
    const bool lit = (v & LIT) != 0;

    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.radius = LV_RADIUS_CIRCLE;
    r.bg_color = c;
    r.bg_opa = lit ? LV_OPA_COVER : LV_OPA_TRANSP;
    r.border_color = c;
    r.border_width = lit ? 0 : 2;
    r.border_opa = LV_OPA_COVER;
    r.shadow_width = 0;
    const lv_area_t globe = {(lv_coord_t)(a.x1 + S(sz, 6)), (lv_coord_t)(a.y1 + S(sz, 5)), (lv_coord_t)(a.x1 + S(sz, 16)),
                             (lv_coord_t)(a.y1 + S(sz, 15))};
    lv_draw_rect(ctx, &r, &globe);

    line(ctx, &a, sz, 9, 15, 9, 19, c);
    line(ctx, &a, sz, 13, 15, 13, 19, c);
    line(ctx, &a, sz, 9, 19, 13, 19, c);
    if (lit) {
        line(ctx, &a, sz, 11, 3, 11, 1, c);
        line(ctx, &a, sz, 6, 5, 4, 3, c);
        line(ctx, &a, sz, 16, 5, 18, 3, c);
    }
}

lv_obj_t *ui_bulb_create(lv_obj_t *parent, int size)
{
    lv_obj_t *o = ui_plain(parent);
    lv_obj_set_size(o, size, size);
    lv_obj_set_user_data(o, NULL);
    lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    return o;
}

void ui_bulb_set(lv_obj_t *obj, bool lit, uint32_t rgb)
{
    const uint32_t v = (rgb & 0xFFFFFFu) | (lit ? LIT : 0) | SET;
    if ((uint32_t)(uintptr_t)lv_obj_get_user_data(obj) != v) {
        lv_obj_set_user_data(obj, (void *)(uintptr_t)v);
        lv_obj_invalidate(obj);
    }
}

bool ui_bulb_lit(lv_obj_t *obj)
{
    return ((uint32_t)(uintptr_t)lv_obj_get_user_data(obj) & LIT) != 0;
}

uint32_t ui_bulb_rgb(lv_obj_t *obj)
{
    return (uint32_t)(uintptr_t)lv_obj_get_user_data(obj) & 0xFFFFFFu;
}
