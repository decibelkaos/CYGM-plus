/*
 * The 240x320 firmware's trend arrow (main.c there, trend_render), drawn straight into the draw
 * context instead of a canvas. Same geometry, same colours: green stable, orange single, red
 * double; a solid rounded head with a soft edge glow and a light outline, and a fading trail of
 * dots behind it. The sweep and the double-arrow wiggle of the old firmware are not ported: they
 * were timer-driven motion, and this stage keeps the screen static.
 */
#include "ui_trend.h"

#include <stdint.h>
#include "ui_theme.h"

#define ANGLE_NONE 999

/* The object's user data: the trend in the low 4 bits, the override ink (0 = the day colours) above. */
#define TREND_BITS 4u
#define TREND_MASK ((1u << TREND_BITS) - 1u)

/* Geometry in a 60-unit design space, scaled to the widget. Sizes are set against the ink's
 * bounding circle, not its box, because the glyph rotates and the box does not. */
#define TA_TIP         28
#define TA_D_TIP       25
#define TA_D_OFF       12
#define TA_HEAD_BACK   18
#define TA_HEAD_HALF   10
#define TA_HEAD_ROUND   3
#define TA_HEAD_GLOW    2
#define TA_DOT_R        4
#define TA_DOT_N        4
#define TA_DOT_FROM   (-24)
#define TA_DOT_STEP     9
#define TA_D_HEAD_BACK 15
#define TA_D_HEAD_HALF  8
#define TA_D_DOT_R      3
#define TA_D_DOT_FROM (-20)
#define TA_D_DOT_STEP   7
#define TA_GLOW_OPA    LV_OPA_40

static const lv_opa_t TA_DOT_OPA[TA_DOT_N] = {60, 105, 155, 205};
static const uint8_t TA_DOT_PCT[TA_DOT_N] = {45, 62, 80, 100};

typedef struct {
    int cx, cy;      /* centre, absolute px */
    int32_t c, s;    /* cos/sin of the angle, 1/32768 */
    int tip;
} geom_t;

/* The point `along` px down the axis and `across` px to its on-screen left. */
static lv_point_t pt(const geom_t *g, int along, int across)
{
    const int32_t x = (int32_t)g->cx * 32768 + (int32_t)along * g->c - (int32_t)across * g->s;
    const int32_t y = (int32_t)g->cy * 32768 - (int32_t)along * g->s - (int32_t)across * g->c;
    lv_point_t p;
    p.x = (lv_coord_t)((x >= 0) ? (x + 16384) / 32768 : -((16384 - x) / 32768));
    p.y = (lv_coord_t)((y >= 0) ? (y + 16384) / 32768 : -((16384 - y) / 32768));
    return p;
}

static void head_edges(lv_draw_ctx_t *ctx, const lv_point_t tri[3], lv_coord_t width, lv_color_t col,
                       lv_opa_t opa)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = col;
    d.opa = opa;
    d.width = width < 1 ? 1 : width;
    d.round_start = 1;
    d.round_end = 1;
    for (int i = 0; i < 3; i++) {
        lv_draw_line(ctx, &d, &tri[i], &tri[(i + 1) % 3]);
    }
}

/* Corners are rounded by stroking the perimeter with round caps; the same three segments give
 * the glow (wide, dim, behind) and the outline (thin, in front). A flat head has neither. */
static void head(lv_draw_ctx_t *ctx, const geom_t *g, int back, int half, int off, lv_color_t col,
                 int round_w, int glow_w, lv_color_t edge, bool flat)
{
    lv_point_t tri[3];
    tri[0] = pt(g, g->tip, off);
    tri[1] = pt(g, g->tip - back, off + half);
    tri[2] = pt(g, g->tip - back, off - half);
    if (!flat) {
        head_edges(ctx, tri, round_w + glow_w, col, TA_GLOW_OPA);
    }
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = col;
    r.bg_opa = LV_OPA_COVER;
    r.border_width = 0;
    r.shadow_width = 0;
    lv_draw_polygon(ctx, &r, tri, 3);
    head_edges(ctx, tri, round_w, col, LV_OPA_COVER);
    if (!flat) {
        head_edges(ctx, tri, 1, edge, LV_OPA_70);
    }
}

/* A dot is a one-unit round-capped line; a zero-length segment is culled before its caps. */
static void dot(lv_draw_ctx_t *ctx, const geom_t *g, int along, int off, int radius, lv_color_t col,
                lv_opa_t opa)
{
    if (radius < 1) {
        radius = 1;
    }
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = col;
    d.opa = opa;
    d.width = radius * 2;
    d.round_start = 1;
    d.round_end = 1;
    lv_point_t a = pt(g, along, off);
    lv_point_t b = pt(g, along + 1, off);
    if (a.x == b.x && a.y == b.y) {
        b.x++;
    }
    lv_draw_line(ctx, &d, &a, &b);
}

static int angle_of(cygm_trend_t t)
{
    switch (t) {
    case CYGM_TREND_DOUBLE_UP:
    case CYGM_TREND_SINGLE_UP: return 90;
    case CYGM_TREND_FORTY_FIVE_UP: return 45;
    case CYGM_TREND_FLAT: return 0;
    case CYGM_TREND_FORTY_FIVE_DOWN: return -45;
    case CYGM_TREND_SINGLE_DOWN:
    case CYGM_TREND_DOUBLE_DOWN: return -90;
    default: return ANGLE_NONE;
    }
}

/* override: 0 for the day drawing, else the one flat colour (no glow, no light outline). */
static void draw_arrow(lv_draw_ctx_t *ctx, const lv_area_t *box, cygm_trend_t trend, uint32_t override)
{
    const int sz = lv_area_get_width(box);
    uint32_t ink_hex;
    bool twin;
    switch (trend) {
    case CYGM_TREND_FLAT:
    case CYGM_TREND_FORTY_FIVE_UP:
    case CYGM_TREND_FORTY_FIVE_DOWN: ink_hex = 0x10B981; twin = false; break;
    case CYGM_TREND_SINGLE_UP:
    case CYGM_TREND_SINGLE_DOWN: ink_hex = COLOR_ORANGE; twin = false; break;
    default: ink_hex = COLOR_RED; twin = true; break;
    }
    if (override) {
        ink_hex = override;
    }
#define TA_S(v) ((v) * sz / 60)
    const int angle = angle_of(trend);
    geom_t g;
    g.cx = box->x1 + sz / 2;
    g.cy = box->y1 + sz / 2;
    g.c = lv_trigo_cos((int16_t)angle);
    g.s = lv_trigo_sin((int16_t)angle);
    g.tip = TA_S(twin ? TA_D_TIP : TA_TIP);
    const int off = twin ? TA_S(TA_D_OFF) : 0;
    const lv_color_t ink = lv_color_hex(ink_hex);
    int head_back = TA_S(twin ? TA_D_HEAD_BACK : TA_HEAD_BACK);
    int head_half = TA_S(twin ? TA_D_HEAD_HALF : TA_HEAD_HALF);
    const int dot_r = TA_S(twin ? TA_D_DOT_R : TA_DOT_R);
    const int dot_from = TA_S(twin ? TA_D_DOT_FROM : TA_DOT_FROM);
    const int dot_step = TA_S(twin ? TA_D_DOT_STEP : TA_DOT_STEP);
    if (head_back < 3) {
        head_back = 3;
    }
    if (head_half < 2) {
        head_half = 2;
    }
    int round_w = TA_S(TA_HEAD_ROUND);
    if (round_w < 2) {
        round_w = 2;
    }
    const lv_color_t edge = lv_color_hex(0xE8EDF2);
    for (int side = twin ? -1 : 0; side <= (twin ? 1 : 0); side += 2) {
        const int lane = side * off;
        for (int i = 0; i < TA_DOT_N; i++) {
            dot(ctx, &g, dot_from + i * dot_step, lane, (dot_r * TA_DOT_PCT[i]) / 100, ink, TA_DOT_OPA[i]);
        }
        head(ctx, &g, head_back, head_half, lane, ink, round_w, TA_S(TA_HEAD_GLOW), edge, override != 0);
    }
#undef TA_S
}

/* No direction to show: a ring with a glyph, so the slot never reads as "flat". */
static void draw_unknown(lv_draw_ctx_t *ctx, const lv_area_t *box, uint32_t rgb, const char *glyph)
{
    const int sz = lv_area_get_width(box);
    const lv_point_t c = {(lv_coord_t)(box->x1 + sz / 2), (lv_coord_t)(box->y1 + sz / 2)};
    lv_draw_arc_dsc_t a;
    lv_draw_arc_dsc_init(&a);
    a.color = lv_color_hex(rgb);
    a.width = 3;
    a.opa = LV_OPA_COVER;
    lv_draw_arc(ctx, &a, &c, (uint16_t)(sz * 2 / 5), 0, 360);
    lv_draw_label_dsc_t l;
    lv_draw_label_dsc_init(&l);
    l.font = &lv_font_montserrat_40;
    l.color = lv_color_hex(rgb);
    l.align = LV_TEXT_ALIGN_CENTER;
    const lv_coord_t lh = lv_font_get_line_height(l.font);
    lv_area_t t = {box->x1, (lv_coord_t)(c.y - lh / 2), box->x2, (lv_coord_t)(c.y + lh / 2)};
    lv_draw_label(ctx, &l, &t, glyph, NULL);
}

static void draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    const cygm_trend_t t = ui_trend_get(obj);
    const uint32_t ink = ui_trend_ink(obj);
    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    if (t == CYGM_TREND_NOT_COMPUTABLE) {
        draw_unknown(ctx, &box, ink ? ink : COLOR_TEXT_GRAY, "?");
    } else if (t == CYGM_TREND_RATE_OUT_OF_RANGE) {
        draw_unknown(ctx, &box, ink ? ink : COLOR_ORANGE, "!");
    } else if (angle_of(t) != ANGLE_NONE) {
        draw_arrow(ctx, &box, t, ink);
    }
}

int ui_trend_ink_height(int size)
{
#define TA_S(v) ((v) * size / 60)
    int round_w = TA_S(TA_HEAD_ROUND);
    if (round_w < 2) {
        round_w = 2;
    }
    int tail_r = TA_S(TA_DOT_R) * TA_DOT_PCT[0] / 100;
    if (tail_r < 1) {
        tail_r = 1;
    }
    /* Tip plus the glow stroke's round cap above the centre; the faintest tail dot below it. */
    return TA_S(TA_TIP) + (round_w + TA_S(TA_HEAD_GLOW)) / 2 - TA_S(TA_DOT_FROM) + tail_r;
#undef TA_S
}

int ui_trend_size_for_height(int ink_h)
{
    int size = ink_h;
    while (ui_trend_ink_height(size) < ink_h) {
        size++;
    }
    return size;
}

lv_obj_t *ui_trend_create(lv_obj_t *parent, int size)
{
    lv_obj_t *o = ui_plain(parent);
    lv_obj_set_size(o, size, size);
    lv_obj_set_user_data(o, (void *)(intptr_t)CYGM_TREND_NONE);
    lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    return o;
}

cygm_trend_t ui_trend_get(lv_obj_t *obj)
{
    return (cygm_trend_t)((uintptr_t)lv_obj_get_user_data(obj) & TREND_MASK);
}

uint32_t ui_trend_ink(lv_obj_t *obj)
{
    return (uint32_t)((uintptr_t)lv_obj_get_user_data(obj) >> TREND_BITS);
}

static void store(lv_obj_t *obj, cygm_trend_t trend, uint32_t ink)
{
    const uintptr_t v = ((uintptr_t)(ink & 0xFFFFFFu) << TREND_BITS) | ((uintptr_t)trend & TREND_MASK);
    if ((uintptr_t)lv_obj_get_user_data(obj) != v) {
        lv_obj_set_user_data(obj, (void *)v);
        lv_obj_invalidate(obj);
    }
}

void ui_trend_set(lv_obj_t *obj, cygm_trend_t trend)
{
    store(obj, trend, ui_trend_ink(obj));
}

void ui_trend_set_ink(lv_obj_t *obj, uint32_t rgb)
{
    store(obj, ui_trend_get(obj), rgb);
}

const char *ui_trend_name(cygm_trend_t t)
{
    switch (t) {
    case CYGM_TREND_NONE: return "none";
    case CYGM_TREND_DOUBLE_UP: return "double up";
    case CYGM_TREND_SINGLE_UP: return "up";
    case CYGM_TREND_FORTY_FIVE_UP: return "45 up";
    case CYGM_TREND_FLAT: return "flat";
    case CYGM_TREND_FORTY_FIVE_DOWN: return "45 down";
    case CYGM_TREND_SINGLE_DOWN: return "down";
    case CYGM_TREND_DOUBLE_DOWN: return "double down";
    case CYGM_TREND_NOT_COMPUTABLE: return "not computable";
    case CYGM_TREND_RATE_OUT_OF_RANGE: return "rate out of range";
    default: return "?";
    }
}
