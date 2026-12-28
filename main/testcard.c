#include "testcard.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "board_config.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "touch.h"
#include "version.h"

#include "cygm_fonts.h"

/* Colour tokens of the existing firmware (main/shared_state.h and main/ui/cygm_theme.h there). */
#define COLOR_GREEN         0x22C55E
#define COLOR_YELLOW        0xFACC15
#define COLOR_ORANGE        0xF59E0B
#define COLOR_RED           0xEF4444
#define COLOR_ACCENT_BLUE   0x3B82F6
#define COLOR_ACCENT_LIGHT  0x60A5FA
#define COLOR_TEXT_GRAY     0x9CA3AF
#define COLOR_TEXT_DIM      0x6B7280
#define CYGM_CARD_BG        0x1B2A4E
#define CYGM_PANEL_BG       0x16244A
#define CYGM_BTN_BG         0x25386A
#define CYGM_EDGE           0x4B66A6

#define CARD1_BG            0x282828

typedef struct {
    char name[28];
    int16_t x, y, w, h;
    char extra[56];
} region_t;

#define MAX_REGIONS 80
static region_t s_reg[MAX_REGIONS];
static int s_nreg;
static region_t s_top_reg[8];
static int s_ntop;
static uint32_t s_page_bg;

static int s_page;
static lv_obj_t *s_scr;
static lv_obj_t *s_vbar, *s_hbar;
static lv_obj_t *s_marker[4];
static lv_timer_t *s_tear_timer;
static lv_color_t *s_canvas_buf[3];

/* touch test state */
typedef struct {
    const char *name;
    int16_t cx, cy;
    lv_obj_t *obj;
    bool hit;
} target_t;
static target_t s_targets[5];
static lv_obj_t *s_touch_status;

static void reg_add(region_t *arr, int *n, int max, const char *name, int x, int y, int w, int h,
                    const char *fmt, ...)
{
    if (*n >= max) {
        return;
    }
    region_t *r = &arr[(*n)++];
    snprintf(r->name, sizeof(r->name), "%s", name);
    r->x = (int16_t)x;
    r->y = (int16_t)y;
    r->w = (int16_t)w;
    r->h = (int16_t)h;
    r->extra[0] = 0;
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(r->extra, sizeof(r->extra), fmt, ap);
        va_end(ap);
    }
}

#define REG(name, x, y, w, h, ...) reg_add(s_reg, &s_nreg, MAX_REGIONS, name, x, y, w, h, __VA_ARGS__)

static lv_obj_t *plain(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t *rect(lv_obj_t *parent, int x, int y, int w, int h, uint32_t rgb)
{
    lv_obj_t *o = plain(parent);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(rgb), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t fg, int x, int y, const char *txt)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(fg), 0);
    lv_label_set_text(l, txt);
    lv_obj_set_pos(l, x, y);
    lv_obj_update_layout(l);
    return l;
}

static lv_obj_t *new_screen(uint32_t bg)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    s_page_bg = bg;
    return scr;
}

static lv_obj_t *canvas_pattern(lv_obj_t *parent, int idx, int x, int y, int kind)
{
    const int n = 64;
    if (!s_canvas_buf[idx]) {
        s_canvas_buf[idx] = heap_caps_malloc(LV_CANVAS_BUF_SIZE_TRUE_COLOR(n, n), MALLOC_CAP_SPIRAM);
    }
    lv_color_t *buf = s_canvas_buf[idx];
    for (int py = 0; py < n; py++) {
        for (int px = 0; px < n; px++) {
            bool white;
            if (kind == 0) {
                white = ((px + py) & 1) == 0;
            } else if (kind == 1) {
                white = (py & 1) == 0;
            } else {
                white = (px & 1) == 0;
            }
            buf[py * n + px] = white ? lv_color_white() : lv_color_black();
        }
    }
    lv_obj_t *c = lv_canvas_create(parent);
    lv_canvas_set_buffer(c, buf, n, n, LV_IMG_CF_TRUE_COLOR);
    lv_obj_set_pos(c, x, y);
    return c;
}

/* ---- page 1: colour and geometry ---- */

static void ramp(lv_obj_t *scr, const char *name, int y, int h, char ch)
{
    const int x0 = 40, step = 13;
    for (int i = 0; i < 32; i++) {
        const uint8_t v = (uint8_t)((i * 255) / 31);
        const uint32_t rgb = ch == 'r' ? ((uint32_t)v << 16) : ch == 'g' ? ((uint32_t)v << 8)
                             : ch == 'b' ? v : (((uint32_t)v << 16) | ((uint32_t)v << 8) | v);
        rect(scr, x0 + i * step, y, step, h, rgb);
    }
    REG(name, x0, y, 32 * step, h, "ramp=%c steps=32", ch == 'k' ? 'k' : ch);
}

static void grad_bar(lv_obj_t *scr, const char *name, int y, lv_dither_mode_t mode, const char *tag)
{
    lv_obj_t *o = plain(scr);
    lv_obj_set_pos(o, 40, y);
    lv_obj_set_size(o, 416, 14);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_grad_color(o, lv_color_hex(CYGM_CARD_BG), 0);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_HOR, 0);
    lv_obj_set_style_bg_dither_mode(o, mode, 0);
    label(scr, &lv_font_montserrat_10, 0xFFFFFF, 6, y + 1, tag);
    REG(name, 40, y, 416, 14, "grad=%s from=000000 to=%06X", tag, CYGM_CARD_BG);
}

static void build_card1(lv_obj_t *scr)
{
    rect(scr, 0, 0, UI_W, 1, 0xFFFFFF);
    rect(scr, 0, UI_H - 1, UI_W, 1, 0xFFFFFF);
    rect(scr, 0, 0, 1, UI_H, 0xFFFFFF);
    rect(scr, UI_W - 1, 0, 1, UI_H, 0xFFFFFF);
    REG("border.top", 0, 0, UI_W, 1, "rgb=FFFFFF");
    REG("border.bottom", 0, UI_H - 1, UI_W, 1, "rgb=FFFFFF");
    REG("border.left", 0, 0, 1, UI_H, "rgb=FFFFFF");
    REG("border.right", UI_W - 1, 0, 1, UI_H, "rgb=FFFFFF");

    lv_obj_t *t = label(scr, &lv_font_montserrat_12, 0xFFFFFF, 40, 5, "CYGM 3.5  test card 1/5  colour + geometry  " CYGM_VERSION_STRING);
    REG("text.title", 40, 5, lv_obj_get_width(t), lv_obj_get_height(t), "text bg=%06X", CARD1_BG);

    /* An F reads wrong under any mirror or flip. */
    rect(scr, 6, 24, 6, 34, 0xFFFF00);
    rect(scr, 6, 24, 24, 6, 0xFFFF00);
    rect(scr, 6, 38, 16, 6, 0xFFFF00);
    REG("f.stem", 6, 24, 6, 34, "rgb=FFFF00");
    REG("f.top", 6, 24, 24, 6, "rgb=FFFF00");
    REG("f.mid", 6, 38, 16, 6, "rgb=FFFF00");
    REG("f.void", 14, 46, 16, 12, "rgb=%06X", CARD1_BG);

    ramp(scr, "ramp.grey", 22, 22, 'k');
    ramp(scr, "ramp.r", 46, 12, 'r');
    ramp(scr, "ramp.g", 60, 12, 'g');
    ramp(scr, "ramp.b", 74, 12, 'b');

    grad_bar(scr, "grad.none", 92, LV_DITHER_NONE, "none");
    grad_bar(scr, "grad.ordered", 108, LV_DITHER_ORDERED, "ord");
    grad_bar(scr, "grad.errdiff", 124, LV_DITHER_ERR_DIFF, "err");

    canvas_pattern(scr, 0, 40, 146, 0);
    canvas_pattern(scr, 1, 112, 146, 1);
    canvas_pattern(scr, 2, 184, 146, 2);
    REG("checker", 40, 146, 64, 64, "checker=1");
    REG("hlines", 112, 146, 64, 64, "hlines=1");
    REG("vlines", 184, 146, 64, 64, "vlines=1");

    lv_obj_t *arc = lv_arc_create(scr);
    lv_obj_remove_style_all(arc);
    lv_obj_set_pos(arc, 256, 146);
    lv_obj_set_size(arc, 64, 64);
    lv_arc_set_bg_angles(arc, 135, 45);
    lv_arc_set_angles(arc, 135, 300);
    lv_obj_set_style_arc_width(arc, 7, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, lv_color_hex(0x505050), LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 7, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(COLOR_GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    REG("aa.arc", 256, 146, 64, 64, "aa=1 bg=%06X", CARD1_BG);

    static const lv_point_t thick[] = {{2, 4}, {62, 26}};
    static const lv_point_t thin[] = {{2, 36}, {62, 60}};
    lv_obj_t *l1 = lv_line_create(scr);
    lv_obj_remove_style_all(l1);
    lv_line_set_points(l1, thick, 2);
    lv_obj_set_pos(l1, 328, 146);
    lv_obj_set_size(l1, 64, 64);
    lv_obj_set_style_line_width(l1, 3, 0);
    lv_obj_set_style_line_color(l1, lv_color_white(), 0);
    lv_obj_set_style_line_rounded(l1, true, 0);
    lv_obj_t *l2 = lv_line_create(scr);
    lv_obj_remove_style_all(l2);
    lv_line_set_points(l2, thin, 2);
    lv_obj_set_pos(l2, 328, 146);
    lv_obj_set_size(l2, 64, 64);
    lv_obj_set_style_line_width(l2, 1, 0);
    lv_obj_set_style_line_color(l2, lv_color_white(), 0);
    REG("aa.line", 328, 146, 64, 64, "aa=1 bg=%06X", CARD1_BG);

    static const struct { const char *name; uint32_t rgb; } pure[8] = {
        {"pure.red", 0xFF0000}, {"pure.green", 0x00FF00}, {"pure.blue", 0x0000FF}, {"pure.white", 0xFFFFFF},
        {"pure.cyan", 0x00FFFF}, {"pure.magenta", 0xFF00FF}, {"pure.yellow", 0xFFFF00}, {"pure.black", 0x000000},
    };
    for (int i = 0; i < 8; i++) {
        const int x = 404 + (i % 4) * 17, y = 150 + (i / 4) * 17;
        rect(scr, x, y, 16, 16, pure[i].rgb);
        REG(pure[i].name, x, y, 16, 16, "rgb=%06X", pure[i].rgb);
    }

    static const struct { const char *name; const char *label; uint32_t rgb; } tok[12] = {
        {"swatch.green", "in range", COLOR_GREEN},
        {"swatch.yellow", "warning", COLOR_YELLOW},
        {"swatch.amber", "high", COLOR_ORANGE},
        {"swatch.red", "urgent", COLOR_RED},
        {"swatch.accent", "accent", COLOR_ACCENT_BLUE},
        {"swatch.accent_lt", "accent lt", COLOR_ACCENT_LIGHT},
        {"swatch.card", "card", CYGM_CARD_BG},
        {"swatch.panel", "panel", CYGM_PANEL_BG},
        {"swatch.button", "button", CYGM_BTN_BG},
        {"swatch.edge", "edge", CYGM_EDGE},
        {"swatch.text2", "text 2", COLOR_TEXT_GRAY},
        {"swatch.text3", "text 3", COLOR_TEXT_DIM},
    };
    for (int i = 0; i < 12; i++) {
        const int x = 40 + (i % 6) * 70, y = 216 + (i / 6) * 44;
        rect(scr, x, y, 62, 24, tok[i].rgb);
        REG(tok[i].name, x, y, 62, 24, "rgb=%06X", tok[i].rgb);
        label(scr, &lv_font_montserrat_10, 0xFFFFFF, x, y + 26, tok[i].label);
    }
}

/* ---- pages 2 and 3: every Montserrat size the build enables (sdkconfig.defaults, spec D.8) ---- */

static const struct {
    const lv_font_t *font;
    int size;
} s_fonts[] = {
#if LV_FONT_MONTSERRAT_8
    {&lv_font_montserrat_8, 8},
#endif
#if LV_FONT_MONTSERRAT_10
    {&lv_font_montserrat_10, 10},
#endif
#if LV_FONT_MONTSERRAT_12
    {&lv_font_montserrat_12, 12},
#endif
#if LV_FONT_MONTSERRAT_14
    {&lv_font_montserrat_14, 14},
#endif
#if LV_FONT_MONTSERRAT_16
    {&lv_font_montserrat_16, 16},
#endif
#if LV_FONT_MONTSERRAT_18
    {&lv_font_montserrat_18, 18},
#endif
#if LV_FONT_MONTSERRAT_20
    {&lv_font_montserrat_20, 20},
#endif
#if LV_FONT_MONTSERRAT_22
    {&lv_font_montserrat_22, 22},
#endif
#if LV_FONT_MONTSERRAT_24
    {&lv_font_montserrat_24, 24},
#endif
#if LV_FONT_MONTSERRAT_26
    {&lv_font_montserrat_26, 26},
#endif
#if LV_FONT_MONTSERRAT_28
    {&lv_font_montserrat_28, 28},
#endif
#if LV_FONT_MONTSERRAT_30
    {&lv_font_montserrat_30, 30},
#endif
#if LV_FONT_MONTSERRAT_32
    {&lv_font_montserrat_32, 32},
#endif
#if LV_FONT_MONTSERRAT_34
    {&lv_font_montserrat_34, 34},
#endif
#if LV_FONT_MONTSERRAT_36
    {&lv_font_montserrat_36, 36},
#endif
#if LV_FONT_MONTSERRAT_38
    {&lv_font_montserrat_38, 38},
#endif
#if LV_FONT_MONTSERRAT_40
    {&lv_font_montserrat_40, 40},
#endif
#if LV_FONT_MONTSERRAT_42
    {&lv_font_montserrat_42, 42},
#endif
#if LV_FONT_MONTSERRAT_44
    {&lv_font_montserrat_44, 44},
#endif
#if LV_FONT_MONTSERRAT_46
    {&lv_font_montserrat_46, 46},
#endif
#if LV_FONT_MONTSERRAT_48
    {&lv_font_montserrat_48, 48},
#endif
};

static void build_text_page(lv_obj_t *scr, bool dark)
{
    const uint32_t bg = dark ? 0x000000 : 0xFFFFFF;
    const uint32_t fg = dark ? 0xFFFFFF : 0x000000;
    lv_obj_t *t = label(scr, &lv_font_montserrat_14, fg, 24, 4,
                        dark ? "test card 2/5  Montserrat, every size built, on dark"
                             : "test card 3/5  Montserrat, every size built, on light");
    REG("text.title", 24, 4, lv_obj_get_width(t), lv_obj_get_height(t), "text bg=%06X", bg);

    int x = 24, y = 26, row_h = 0;
    for (size_t i = 0; i < sizeof(s_fonts) / sizeof(s_fonts[0]); i++) {
        const int size = s_fonts[i].size;
        char txt[12];
        snprintf(txt, sizeof(txt), "Ag%d", size);
        lv_obj_t *l = label(scr, s_fonts[i].font, fg, x, y, txt);
        const int w = lv_obj_get_width(l), h = lv_obj_get_height(l);
        if (x + w > UI_W - 20) {
            x = 24;
            y += row_h + 4;
            row_h = 0;
            lv_obj_set_pos(l, x, y);
        }
        char name[24];
        snprintf(name, sizeof(name), "text.%s.%d", dark ? "dark" : "light", size);
        REG(name, x, y, w, h, "text bg=%06X fg=%06X", bg, fg);
        x += w + 12;
        if (h > row_h) {
            row_h = h;
        }
    }
    if (dark) {
        /* The tier colours as the glucose screen uses them, on the black field. */
        y += row_h + 6;
        static const struct { const char *txt; uint32_t rgb; const char *name; } tiers[3] = {
            {"112 in range", COLOR_GREEN, "text.tier.green"},
            {"204 high", COLOR_ORANGE, "text.tier.amber"},
            {"52 urgent", COLOR_RED, "text.tier.red"},
        };
        int tx = 24;
        for (int i = 0; i < 3; i++) {
            lv_obj_t *l = label(scr, &lv_font_montserrat_24, tiers[i].rgb, tx, y, tiers[i].txt);
            REG(tiers[i].name, tx, y, lv_obj_get_width(l), lv_obj_get_height(l), "text bg=000000 fg=%06X", tiers[i].rgb);
            tx += lv_obj_get_width(l) + 24;
        }
    }
}

/* ---- page 4: the big glucose digits ---- */

static void build_digits(lv_obj_t *scr)
{
    rect(scr, UI_W / 2, 0, UI_W / 2, UI_H, 0xFFFFFF);
    lv_obj_t *t = label(scr, &lv_font_montserrat_14, 0xFFFFFF, 24, 4, "test card 4/5  200 px digits");
    REG("text.title", 24, 4, lv_obj_get_width(t), lv_obj_get_height(t), "text bg=000000");
    /* The home screen's numeral font: each half holds what fits of it at 200 px. */
    static const struct { const char *txt; uint32_t fg; uint32_t bg; int x, y; const char *name; } d[4] = {
        {"12", COLOR_GREEN, 0x000000, 20, 24, "digits.green"},
        {"41", COLOR_RED, 0x000000, 20, 172, "digits.red"},
        {"7", 0x000000, 0xFFFFFF, 300, 24, "digits.black"},
        {"9", CYGM_CARD_BG, 0xFFFFFF, 300, 172, "digits.navy"},
    };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *l = label(scr, &font_glucose_200, d[i].fg, d[i].x, d[i].y, d[i].txt);
        REG(d[i].name, d[i].x, d[i].y, lv_obj_get_width(l), lv_obj_get_height(l), "text bg=%06X fg=%06X", d[i].bg, d[i].fg);
    }
}

/* ---- page 5: touch test ---- */

static void update_touch_status(int x, int y)
{
    int hits = 0;
    for (int i = 0; i < 5; i++) {
        hits += s_targets[i].hit;
    }
    uint16_t tx, ty;
    touch_last_raw(&tx, &ty);
    lv_label_set_text_fmt(s_touch_status, "last ui=(%d,%d) native=(%u,%u)   hits %d/5", x, y, tx, ty, hits);
}

static void target_event(lv_event_t *e)
{
    target_t *t = lv_event_get_user_data(e);
    lv_point_t p;
    lv_indev_get_point(lv_indev_get_act(), &p);
    uint16_t tx, ty;
    touch_last_raw(&tx, &ty);
    if (!t->hit) {
        t->hit = true;
        lv_obj_set_style_bg_color(t->obj, lv_color_hex(0x0F5A2A), 0);
        lv_obj_set_style_bg_opa(t->obj, LV_OPA_COVER, 0);
    }
    printf("TOUCHTEST HIT %s target=(%d,%d) touch=(%d,%d) err=(%d,%d) native=(%u,%u)\n", t->name, t->cx, t->cy,
           p.x, p.y, p.x - t->cx, p.y - t->cy, tx, ty);
    int hits = 0;
    for (int i = 0; i < 5; i++) {
        hits += s_targets[i].hit;
    }
    if (hits == 5) {
        printf("TOUCHTEST COMPLETE 5/5 targets hit\n");
    }
    update_touch_status(p.x, p.y);
}

static void screen_press_event(lv_event_t *e)
{
    if (lv_event_get_target(e) != s_scr) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(lv_indev_get_act(), &p);
    uint16_t tx, ty;
    touch_last_raw(&tx, &ty);
    printf("TOUCHTEST MISS touch=(%d,%d) native=(%u,%u)\n", p.x, p.y, tx, ty);
    update_touch_status(p.x, p.y);
}

static void build_touch(lv_obj_t *scr)
{
    static const struct { const char *name; int16_t x, y; } pos[5] = {
        {"TL", 40, 40}, {"TR", 439, 40}, {"BL", 40, 279}, {"BR", 439, 279}, {"CENTRE", 240, 160},
    };
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, screen_press_event, LV_EVENT_PRESSED, NULL);
    lv_obj_t *t = label(scr, &lv_font_montserrat_16, 0xFFFFFF, 0, 0, "touch test: tap the five crosshairs");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 90);
    lv_obj_t *t2 = label(scr, &lv_font_montserrat_12, COLOR_TEXT_GRAY, 0, 0, "each lights green when hit; every hit is logged on the console");
    lv_obj_align(t2, LV_ALIGN_TOP_MID, 0, 114);
    s_touch_status = label(scr, &lv_font_montserrat_14, COLOR_YELLOW, 0, 0, "last ui=(-,-)   hits 0/5");
    lv_obj_align(s_touch_status, LV_ALIGN_TOP_MID, 0, 214);
    for (int i = 0; i < 5; i++) {
        target_t *tg = &s_targets[i];
        tg->name = pos[i].name;
        tg->cx = pos[i].x;
        tg->cy = pos[i].y;
        tg->hit = false;
        lv_obj_t *o = lv_obj_create(scr);
        lv_obj_remove_style_all(o);
        lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(o, 61, 61);
        lv_obj_set_pos(o, pos[i].x - 30, pos[i].y - 30);
        lv_obj_set_style_border_width(o, 1, 0);
        lv_obj_set_style_border_color(o, lv_color_hex(0x606060), 0);
        lv_obj_set_style_radius(o, 30, 0);
        rect(o, 10, 30, 41, 1, 0xFFFFFF);
        rect(o, 30, 10, 1, 41, 0xFFFFFF);
        lv_obj_add_event_cb(o, target_event, LV_EVENT_PRESSED, tg);
        tg->obj = o;
        char name[24];
        snprintf(name, sizeof(name), "target.%s", pos[i].name);
        REG(name, pos[i].x - 30, pos[i].y - 30, 61, 61, "cx=%d cy=%d", pos[i].x, pos[i].y);
    }
}

/* ---- tear test bars ---- */

static void tear_tick(lv_timer_t *t)
{
    lv_coord_t x = lv_obj_get_x(s_vbar) + 4;
    lv_coord_t y = lv_obj_get_y(s_hbar) + 2;
    lv_obj_set_x(s_vbar, x >= UI_W ? 0 : x);
    lv_obj_set_y(s_hbar, y >= UI_H ? 0 : y);
}

void testcard_tear(bool on)
{
    if (on && !s_tear_timer) {
        lv_obj_clear_flag(s_vbar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_hbar, LV_OBJ_FLAG_HIDDEN);
        s_tear_timer = lv_timer_create(tear_tick, 16, NULL);
    } else if (!on && s_tear_timer) {
        lv_timer_del(s_tear_timer);
        s_tear_timer = NULL;
        lv_obj_add_flag(s_vbar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_hbar, LV_OBJ_FLAG_HIDDEN);
    }
}

bool testcard_tear_on(void)
{
    return s_tear_timer != NULL;
}

/* ---- pages ---- */

void testcard_show(int page)
{
    if (page < 1 || page > TESTCARD_PAGES) {
        return;
    }
    s_nreg = 0;
    lv_obj_t *scr;
    switch (page) {
    case 1:
        scr = new_screen(CARD1_BG);
        build_card1(scr);
        break;
    case 2:
        scr = new_screen(0x000000);
        build_text_page(scr, true);
        break;
    case 3:
        scr = new_screen(0xFFFFFF);
        build_text_page(scr, false);
        break;
    case 4:
        scr = new_screen(0x000000);
        build_digits(scr);
        break;
    default:
        scr = new_screen(0x000000);
        build_touch(scr);
        break;
    }
    lv_obj_t *old = lv_scr_act();
    s_scr = scr;
    lv_scr_load(scr);
    if (old && old != scr) {
        lv_obj_del(old);
    }
    s_page = page;
}

int testcard_page(void)
{
    return s_page;
}

void testcard_init(void)
{
    lv_obj_t *top = lv_layer_top();
    static const struct { const char *name; int x, y; uint32_t rgb; } corners[4] = {
        {"corner.tl", 2, 2, 0xFF0000},
        {"corner.tr", UI_W - 16, 2, 0x00FF00},
        {"corner.bl", 2, UI_H - 16, 0x0000FF},
        {"corner.br", UI_W - 16, UI_H - 16, 0xFF00FF},
    };
    s_ntop = 0;
    for (int i = 0; i < 4; i++) {
        s_marker[i] = rect(top, corners[i].x, corners[i].y, 14, 14, corners[i].rgb);
        reg_add(s_top_reg, &s_ntop, 8, corners[i].name, corners[i].x, corners[i].y, 14, 14, "rgb=%06X", corners[i].rgb);
    }
    s_vbar = rect(top, 0, 0, 8, UI_H, 0xFFFFFF);
    s_hbar = rect(top, 0, 0, UI_W, 8, 0xFFFFFF);
    lv_obj_add_flag(s_vbar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_hbar, LV_OBJ_FLAG_HIDDEN);
    testcard_show(1);
}

void testcard_markers_show(bool on)
{
    for (int i = 0; i < 4; i++) {
        if (s_marker[i] && lv_obj_has_flag(s_marker[i], LV_OBJ_FLAG_HIDDEN) == on) {
            if (on) {
                lv_obj_clear_flag(s_marker[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_marker[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
}

void testcard_layout_print(void)
{
    printf("LAYOUT page=%d w=%d h=%d bg=%06lX tear=%d\n", s_page, UI_W, UI_H, (unsigned long)s_page_bg,
           s_tear_timer ? 1 : 0);
    for (int i = 0; i < s_ntop; i++) {
        const region_t *r = &s_top_reg[i];
        printf("REGION %s %d %d %d %d %s\n", r->name, r->x, r->y, r->w, r->h, r->extra);
    }
    for (int i = 0; i < s_nreg; i++) {
        const region_t *r = &s_reg[i];
        printf("REGION %s %d %d %d %d %s\n", r->name, r->x, r->y, r->w, r->h, r->extra);
    }
    printf("LAYOUT-END n=%d\n", s_ntop + s_nreg);
}
