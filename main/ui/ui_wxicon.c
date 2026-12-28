/*
 * The 240x320 firmware's mini weather icon (home_screen.c there, draw_mini_weather_icon), drawn
 * straight into the draw context. Geometry is in its 20-unit design space, scaled to the widget.
 * At card size the clear-day sun gets the 8 rays of that firmware's large icon (main.c there,
 * wx_sun), standing still. The crescent is cut with the colour the icon sits on, kept in the
 * object's own background colour, which is never drawn (its opacity stays 0).
 */
#include "ui_wxicon.h"

#include <stdint.h>
#include "ui_theme.h"

#define RAYS_MIN_SIZE 40   /* below this the rays would be sub-pixel */

typedef struct {
    lv_draw_ctx_t *ctx;
    lv_coord_t x0, y0;
    int sz;
} pen_t;

#define S(p, v) ((v) * (p)->sz / 20)

static void disc(const pen_t *p, int x, int y, int w, int h, lv_color_t c)
{
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_opa = LV_OPA_COVER;
    r.radius = LV_RADIUS_CIRCLE;
    r.bg_color = c;
    const lv_area_t a = {(lv_coord_t)(p->x0 + S(p, x)), (lv_coord_t)(p->y0 + S(p, y)),
                         (lv_coord_t)(p->x0 + S(p, x + w) - 1), (lv_coord_t)(p->y0 + S(p, y + h) - 1)};
    lv_draw_rect(p->ctx, &r, &a);
}

static void stroke(const pen_t *p, int x1, int y1, int x2, int y2, uint32_t rgb)
{
    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.width = (lv_coord_t)(S(p, 2) < 2 ? 2 : S(p, 2));
    l.round_start = 1;
    l.round_end = 1;
    l.color = lv_color_hex(rgb);
    const lv_point_t a = {(lv_coord_t)(p->x0 + S(p, x1)), (lv_coord_t)(p->y0 + S(p, y1))};
    const lv_point_t b = {(lv_coord_t)(p->x0 + S(p, x2)), (lv_coord_t)(p->y0 + S(p, y2))};
    lv_draw_line(p->ctx, &l, &a, &b);
}

/* Three overlapping discs on a flat base, shaded underneath. */
static void cloud(const pen_t *p, int x, int y)
{
    const lv_color_t light = lv_color_hex(0xC9D3E6);
    disc(p, x, y + 4, 16, 6, lv_color_hex(0x8FA0C2));
    disc(p, x, y + 3, 15, 6, light);
    disc(p, x + 1, y + 1, 7, 7, light);
    disc(p, x + 6, y - 1, 8, 8, light);
}

static void tri(const pen_t *p, const lv_point_t in[3], uint32_t rgb)
{
    lv_point_t pts[3];
    for (int i = 0; i < 3; i++) {
        pts[i].x = (lv_coord_t)(p->x0 + S(p, in[i].x));
        pts[i].y = (lv_coord_t)(p->y0 + S(p, in[i].y));
    }
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = lv_color_hex(rgb);
    r.bg_opa = LV_OPA_COVER;
    lv_draw_polygon(p->ctx, &r, pts, 3);
}

/* Disc and rays in the large icon's proportions: radius 9, rays from 13 to 18 of a half-size 20. */
static void sun_with_rays(const pen_t *p)
{
    const int c = p->sz / 2, r = p->sz * 9 / 40, r_in = p->sz * 13 / 40, r_out = p->sz * 18 / 40;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_COVER;
    d.radius = LV_RADIUS_CIRCLE;
    d.bg_color = lv_color_hex(COLOR_YELLOW);
    const lv_area_t a = {(lv_coord_t)(p->x0 + c - r), (lv_coord_t)(p->y0 + c - r), (lv_coord_t)(p->x0 + c + r),
                         (lv_coord_t)(p->y0 + c + r)};
    lv_draw_rect(p->ctx, &d, &a);
    lv_draw_line_dsc_t l;
    lv_draw_line_dsc_init(&l);
    l.color = lv_color_hex(COLOR_YELLOW);
    l.width = (lv_coord_t)(p->sz / 24 < 2 ? 2 : p->sz / 24);
    l.round_start = 1;
    l.round_end = 1;
    for (int i = 0; i < 8; i++) {
        const int32_t cs = lv_trigo_cos((int16_t)(i * 45)), sn = lv_trigo_sin((int16_t)(i * 45));
        const lv_point_t q1 = {(lv_coord_t)(p->x0 + c + r_in * cs / LV_TRIGO_SIN_MAX),
                               (lv_coord_t)(p->y0 + c + r_in * sn / LV_TRIGO_SIN_MAX)};
        const lv_point_t q2 = {(lv_coord_t)(p->x0 + c + r_out * cs / LV_TRIGO_SIN_MAX),
                               (lv_coord_t)(p->y0 + c + r_out * sn / LV_TRIGO_SIN_MAX)};
        lv_draw_line(p->ctx, &l, &q1, &q2);
    }
}

static void draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    const intptr_t v = (intptr_t)lv_obj_get_user_data(obj);
    if (v < 0) {
        return;
    }
    const int cond = (int)(v & 0xFF);
    const bool night = (v & 0x100) != 0;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    const pen_t p = {lv_event_get_draw_ctx(e), a.x1, a.y1, lv_area_get_width(&a)};
    const lv_color_t moon = lv_color_hex(0xE8ECF5);
    switch (cond) {
    case WX_CLEAR:
        if (night) {
            disc(&p, 4, 4, 12, 12, moon);
            disc(&p, 8, 2, 11, 11, lv_obj_get_style_bg_color(obj, LV_PART_MAIN));
        } else if (p.sz >= RAYS_MIN_SIZE) {
            sun_with_rays(&p);
        } else {
            disc(&p, 5, 5, 10, 10, lv_color_hex(COLOR_YELLOW));
        }
        break;
    case WX_PARTLY_CLOUDY:
        disc(&p, 2, 1, 9, 9, night ? moon : lv_color_hex(COLOR_YELLOW));
        cloud(&p, 3, 8);
        break;
    case WX_RAIN:
    case WX_FREEZING_RAIN: {
        cloud(&p, 2, 2);
        const uint32_t c = cond == WX_FREEZING_RAIN ? 0xFFFFFF : COLOR_ACCENT_LIGHT;
        stroke(&p, 6, 14, 5, 17, c);
        stroke(&p, 10, 14, 9, 17, c);
        stroke(&p, 14, 14, 13, 17, c);
        break;
    }
    case WX_SNOW: {
        const lv_color_t w = lv_color_hex(0xFFFFFF);
        cloud(&p, 2, 2);
        disc(&p, 4, 14, 3, 3, w);
        disc(&p, 9, 16, 3, 3, w);
        disc(&p, 14, 14, 3, 3, w);
        break;
    }
    case WX_THUNDERSTORM: {
        cloud(&p, 2, 2);
        /* Two convex halves: the v8 polygon fill does not handle concave shapes. */
        static const lv_point_t upper[3] = {{12, 10}, {7, 16}, {11, 16}};
        static const lv_point_t lower[3] = {{9, 14}, {13, 14}, {8, 20}};
        tri(&p, upper, COLOR_YELLOW);
        tri(&p, lower, COLOR_YELLOW);
        break;
    }
    case WX_FOG:
        stroke(&p, 3, 5, 17, 5, 0xC9D3E6);
        stroke(&p, 5, 10, 15, 10, 0xC9D3E6);
        stroke(&p, 3, 15, 17, 15, 0xC9D3E6);
        break;
    default:
        cloud(&p, 2, 5);
        break;
    }
}

bool ui_wx_night(const cygm_weather_t *w, const cygm_snapshot_t *s)
{
    if (!s->time_valid) {
        return false;
    }
    if (w->sunrise > 0 && w->sunset > 0) {
        return s->now < w->sunrise || s->now >= w->sunset;
    }
    const time_t local = s->now + s->utc_offset_s;
    struct tm tm;
    gmtime_r(&local, &tm);
    return tm.tm_hour < 6 || tm.tm_hour >= 19;
}

lv_obj_t *ui_wxicon_create(lv_obj_t *parent, int size, lv_color_t ground)
{
    lv_obj_t *o = ui_plain(parent);
    lv_obj_set_size(o, size, size);
    lv_obj_set_style_bg_color(o, ground, LV_PART_MAIN);
    lv_obj_set_user_data(o, (void *)(intptr_t)-1);
    lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    return o;
}

void ui_wxicon_set(lv_obj_t *obj, int condition, bool night)
{
    const intptr_t v = condition < 0 ? -1 : (intptr_t)(condition | (night ? 0x100 : 0));
    if ((intptr_t)lv_obj_get_user_data(obj) != v) {
        lv_obj_set_user_data(obj, (void *)v);
        lv_obj_invalidate(obj);
    }
}
