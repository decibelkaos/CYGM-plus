/*
 * Boot splash (W7b, third cut): 7 s in the zone colours. Five colour washes sweep the field from
 * the right, each settling as a full-height column (red, orange, green, yellow, red, 1:1:3:1:1);
 * the columns collapse up into the zone band; a 6 px glucose trace draws in with a bright head and
 * a glowing tail, coloured by the zone at its height; the CYGM letters arrive one at a time and
 * then glow, the glow travelling along the word through the trend colours; the trace lands in the
 * "+", whose disc fills and pulses twice; three trend arrows sweep the bottom and the last settles
 * flat at the centre; the credit line slides in at the bottom left. The glow settles to a soft
 * blue and the frame holds still until home takes over.
 *
 *   y  30- 39             zone band (where the columns end), full width: home's band position;
 *                         x 0-68, 69-136, 137-342, 343-410, 411-479
 *   y  40-235             the trace's zone axis, same table, 28 px per part: orange above y 96,
 *                         yellow from y 180 (the axis is not drawn; the colours say it)
 *   x  16-424, y  71-201  the trace: TRACE[] below, 6 px, round caps, one colour per segment
 *   x 216-379, y 118-151  "CYGM", Montserrat 48, letter spacing 8 (box top 109), glow 2-3 px round it
 *   centre (424, 135)     the "+" (Montserrat 48) on a blue disc with a light edge, radius 24 at rest
 *   y 216-295             three 80 px trend arrows; the last rests at x 200-279, the centre bottom
 *   bottom left           credit, Montserrat 12, TEXT_GRAY, margins as the version's
 *   bottom right          version, Montserrat 12, TEXT_GRAY, one line above the credit, under the washes until they lift
 *
 * Storyboard, ms from show (all of it derived from lv_tick_elaps() by one 20 ms lv_timer, so a
 * stalled LVGL task skips ahead instead of arriving late; every move eased):
 *      0  black field, version; backlight preview at 50
 *    200  the washes (WASH[] below): red, then orange 200 ms later, as in the second cut, so the red
 *         lands on the left edge at 720, on the chime, and covers no more of the field than before;
 *         green, yellow and red follow further apart, the last settling at 1800
 *   1600  the columns collapse into the band, left to right, 600 ms each, 150 ms apart (to 2800),
 *         the first while the last wave is still settling
 *   2800  the trace draws in over 1.8 s (to 4600)
 *   3600  the letters arrive 350 ms apart, each in its zone colour, dropping 2 px with a brightness
 *         pulse as it lands, then turning white (C, Y, G, M; the last is white by 5450); as each
 *         turns white its glow fades in and starts cycling
 *   4400  three arrows sweep in from the left 300 ms apart, 1.2 s each, turning with the zone they
 *         cross; the first two run off the right edge, the last settles flat at the centre at 6200
 *   4600  the trace lands in the "+": the disc fills to radius 24, pulses twice between 28 and 20,
 *         and settles at 24 by 6250; the tail's glow dies away by 5000
 *   5200  the credit line slides in from the left edge and fades up (to 5900)
 *   6450  the glow, still cycling, eases into a soft ACCENT_BLUE on every letter (to 6850)
 *   6850  still; home at UI_SPLASH_MIN_MS
 *
 * The field (washes, columns, band), the trace and the word are objects that draw themselves and
 * invalidate only what changed: the strips an edge crossed, the stretch from the tail to the new
 * head, the box of a letter. The glow is eight copies of each letter's glyph behind it, so a glow
 * step repaints that letter's box with nine glyphs; the letters take turns, two per tick. Nothing
 * on the splash is allocated outside its LVGL objects, which are deleted with the screen.
 *
 * The backlight goes up through the policy's preview, not backlight_set(): the policy reads
 * display.brightness only on the first explicit level (or when the settings change), so an
 * explicit level from here would turn main's later backlight_set(80) into an override of the
 * stored brightness. The preview ends at the hand-off and the policy settles on the stored level.
 */
#include "ui_splash.h"

#include <stdio.h>
#include <string.h>
#include "backlight_policy.h"
#include "board_config.h"
#include "esp_log.h"
#include "testcard.h"
#include "ui.h"
#include "ui_theme.h"
#include "ui_trend.h"
#include "version.h"

#define TICK_MS          20
#define BL_AT_MS         50    /* the first frame is on the panel by then (render ~30 ms, send ~16 ms) */
#define BL_PCT           80    /* applied on the policy's next 100 ms tick */

/* Nothing moves before 200 ms: ui_start() builds home under the lock until about then. */
#define COL_FROM_MS      1600  /* column i collapses into the band from COL_FROM_MS + i * COL_GAP_MS */
#define COL_GAP_MS       150
#define COL_MS           600
#define TRACE_FROM_MS    2800
#define TRACE_TO_MS      4600
#define TAIL_FADE_MS     400   /* the tail's glow dies away after the landing */
#define LETTER_FROM_MS   3600  /* letter i arrives at LETTER_FROM_MS + i * LETTER_GAP_MS */
#define LETTER_GAP_MS    350
#define LETTER_MS        800
#define PLUS_AT_MS       200   /* from the landing: the "+" shows once the disc is big enough */
#define CREDIT_FROM_MS   5200
#define CREDIT_MS        700
#define GLOW_IN_MS       300   /* a letter's glow fades in once the letter is white */
#define GLOW_STEP_MS     480   /* one colour to the next; five colours make the 2.4 s cycle */
#define GLOW_REST_FROM_MS 6450 /* the glow eases into ACCENT_BLUE ... */
#define GLOW_REST_MS     6850  /* ... and holds it */
#define SETTLE_MS        GLOW_REST_MS   /* the last change; held still from here to UI_SPLASH_MIN_MS */

#define BAND_Y           30
#define BAND_H           10
#define ZONE_Y           40    /* top of the trace's zone axis */
#define ZONE_PART        28

#define MARK_X           214   /* "CYGM"; Montserrat 48 puts the baseline 43 px below the box top */
#define MARK_Y           109
#define MARK_LS          8
#define MARK_PAD         4     /* room round each letter for its ink, its drop and its glow */
#define DROP_PX          2     /* a letter lands this far below its place, then rises into it */
#define GLOW_N           8

#define RING_CX          424
#define RING_CY          135
#define RING_BW          2
/* The 48 px "+": ink centre 14 px right of the pen and 26 px below the label top. */
#define PLUS_X           (RING_CX - 14)
#define PLUS_Y           (RING_CY - 26)

#define LINE_W           6
#define HEAD_R           6     /* the head: a near-white core ... */
#define HALO_R           11    /* ... in a halo of its zone colour */
#define HALO_OPA         90
#define HEAD_MIX         650   /* the core: 65 % white over the zone colour */
#define TAIL_N           6     /* segments behind the head that glow ... */
#define TAIL_MIX         700   /* ... from 70 % white next to the head down to none */
#define TRACE_PAD        (HALO_R + 1)
#define TRACE_N          46

#define ARROW_SZ         80
#define ARROW_N          3
#define ARROW_Y          216   /* box bottom 295, clear of the footer (y 297-311) */
#define ARROW_X0         (-ARROW_SZ)
#define ARROW_REST_X     ((UI_W - ARROW_SZ) / 2)
#define SWEEP_N          7

#define FOOT_MX          12    /* credit and version margins from the bottom corners */
#define FOOT_MY          8

#define BAND_N           5
#define MARK_N           4

/* Screen coordinates, about 12 px apart along the curve: in range, a peak into high, a dip into low,
 * back in range under "CYGM" (x 216-379, at least 13 px below the baseline), and up into the "+". */
static const lv_point_t TRACE[TRACE_N] = {
    {16, 154},  {23, 144},  {29, 134},  {36, 123},  {42, 113},  {48, 102},  {55, 93},   {63, 84},
    {73, 77},   {84, 73},   {96, 71},   {108, 72},  {119, 77},  {129, 83},  {138, 92},  {143, 103},
    {148, 114}, {152, 126}, {155, 137}, {159, 149}, {162, 160}, {166, 172}, {171, 183}, {178, 192},
    {189, 199}, {200, 201}, {212, 198}, {222, 191}, {231, 184}, {242, 177}, {253, 172}, {265, 170},
    {277, 170}, {289, 170}, {301, 170}, {313, 170}, {325, 170}, {337, 170}, {349, 170}, {361, 169},
    {373, 167}, {385, 163}, {395, 157}, {405, 151}, {415, 143}, {424, 135},
};

/* Urgent high to urgent low: the waves in order, the band left to right, the trace's axis top to
 * bottom, and the letters' arrival colours. */
static const struct {
    uint32_t rgb;
    uint8_t parts;
} ZONE[BAND_N] = {
    {COLOR_RED, 1}, {COLOR_ORANGE, 1}, {COLOR_GREEN, 3}, {COLOR_YELLOW, 1}, {COLOR_RED, 1},
};
#define ZONE_PARTS 7

/* Each wave enters at the right edge and settles on its column's left edge. The first two are the
 * second cut's (the red lands at 720, on the chime); the rest spread out to 1800. */
static const struct {
    uint16_t from, ms;
} WASH[BAND_N] = {
    {200, 520}, {400, 520}, {650, 560}, {925, 580}, {1200, 600},
};

/* An arrow turns with the stretch of the screen its centre is over, so the last one, resting at the
 * centre, rests flat. */
static const uint8_t SWEEP[SWEEP_N] = {
    CYGM_TREND_DOUBLE_UP,       CYGM_TREND_SINGLE_UP,   CYGM_TREND_FORTY_FIVE_UP, CYGM_TREND_FLAT,
    CYGM_TREND_FORTY_FIVE_DOWN, CYGM_TREND_SINGLE_DOWN, CYGM_TREND_DOUBLE_DOWN,
};

static const struct {
    uint16_t from, to;
    int16_t x1;
} ARROW_RUN[ARROW_N] = {
    {4400, 5600, UI_W}, {4700, 5900, UI_W}, {5000, 6200, ARROW_REST_X},
};

/* The glow's colours, in turn; letter i is i steps behind the C, so the colour travels the word. */
static const uint32_t GLOW_RGB[] = {COLOR_RED, COLOR_ORANGE, COLOR_GREEN, COLOR_YELLOW, COLOR_ACCENT_BLUE};
#define GLOW_COLOURS ((int)(sizeof(GLOW_RGB) / sizeof(GLOW_RGB[0])))

/* The glyph's copies behind each letter: 2 px out on the axes at 45 %, and on the diagonals (2.8 px)
 * at 31 %, so the glow is about 2 px wide and softer at the corners. */
static const struct {
    int8_t dx, dy;
    lv_opa_t opa;
} GLOW[GLOW_N] = {
    {2, 0, 115},  {-2, 0, 115}, {0, 2, 115},  {0, -2, 115},
    {2, 2, 80},   {-2, 2, 80},  {2, -2, 80},  {-2, -2, 80},
};

/* Keyframes, eased between: time from the move's start, value. */
typedef struct {
    uint16_t t;
    int16_t v;
} keyframe_t;

/* The disc's radius from the landing: fill, two pulses 28 / 20, rest. */
static const keyframe_t RING_KEYS[] = {
    {0, HEAD_R}, {450, 24}, {700, 28}, {950, 20}, {1200, 28}, {1450, 20}, {1650, 24},
};
/* A letter's arrival: opacity, white over its zone colour (a pulse as it lands, then white), and
 * its drop. */
static const keyframe_t LETTER_OPA[] = {{0, 0}, {200, 255}};
static const keyframe_t LETTER_WHITE[] = {{200, 0}, {320, 500}, {460, 0}, {520, 0}, {800, 1000}};
static const keyframe_t LETTER_DY[] = {{0, -DROP_PX}, {200, DROP_PX}, {380, 0}};
#define KEYS(k) (k), (int)(sizeof(k) / sizeof((k)[0]))

static const char MARK[MARK_N + 1] = "CYGM";
#define MARK_FONT (&lv_font_montserrat_48)
static const char CREDIT[] = "Developed by Carl Brothers / DigitalKaos (Contributors listed soon)";
/* If you've found this, please reach out and let me know! I'd love to hear from you. It means you have actually been reading this code personally, and not using only AI tools.. Thank you. */

static struct {
    lv_obj_t *scr, *field, *trace, *mark, *ring, *plus, *credit;
    lv_obj_t *arrow[ARROW_N];
    lv_obj_t *home;              /* set by ui_splash_finish() */
    lv_timer_t *timer;
    uint32_t t0;                 /* lv_tick_get() at show */
    uint32_t field_ms;           /* the field as drawn: the waves and columns at this ms */
    uint16_t tail;               /* the tail's glow, thousandths */
    lv_coord_t credit_w;
    lv_coord_t pen[MARK_N + 1];  /* letter i's pen x in the word's object; [MARK_N] ends the word */
    lv_color_t ink[MARK_N];      /* each letter as drawn: colour, opacity, drop, glow colour and strength */
    lv_color_t glow[MARK_N];
    lv_opa_t opa[MARK_N];
    lv_opa_t glow_opa[MARK_N];
    int8_t dy[MARK_N];
    lv_point_t head;             /* the trace's head; points before it are TRACE[0..k] */
    uint8_t k;
    uint8_t ticks;               /* the letters' glow takes turns by this */
    bool lit, washed, started, arrived, still;
} S;

/* ---- easing, keyframes and colour, in thousandths ---- */

static uint32_t progress(uint32_t ms, uint32_t from, uint32_t to)
{
    return ms <= from ? 0 : ms >= to ? 1000 : (ms - from) * 1000 / (to - from);
}

static uint32_t ease_out2(uint32_t q)
{
    return 1000 - (1000 - q) * (1000 - q) / 1000;
}

static uint32_t ease_in_out2(uint32_t q)
{
    return q < 500 ? 2 * q * q / 1000 : 1000 - 2 * (1000 - q) * (1000 - q) / 1000;
}

static int keyed(const keyframe_t *k, int n, uint32_t t)
{
    if (t <= k[0].t) {
        return k[0].v;
    }
    for (int i = 1; i < n; i++) {
        if (t < k[i].t) {
            const int32_t q = (int32_t)ease_in_out2((t - k[i - 1].t) * 1000 / (k[i].t - k[i - 1].t));
            return k[i - 1].v + (k[i].v - k[i - 1].v) * q / 1000;
        }
    }
    return k[n - 1].v;
}

/* `q` thousandths of b over a, per channel. */
static uint32_t mix_rgb(uint32_t a, uint32_t b, uint32_t q)
{
    uint32_t out = 0;
    for (int s = 0; s < 24; s += 8) {
        const uint32_t ca = (a >> s) & 0xFF, cb = (b >> s) & 0xFF;
        out |= ((ca * (1000 - q) + cb * q) / 1000) << s;
    }
    return out;
}

static void grow(lv_area_t *a, lv_point_t p)
{
    a->x1 = LV_MIN(a->x1, p.x);
    a->y1 = LV_MIN(a->y1, p.y);
    a->x2 = LV_MAX(a->x2, p.x);
    a->y2 = LV_MAX(a->y2, p.y);
}

static void disc(lv_draw_ctx_t *ctx, lv_point_t c, int r, uint32_t rgb, lv_opa_t opa)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(rgb);
    d.bg_opa = opa;
    d.radius = LV_RADIUS_CIRCLE;
    d.border_width = 0;
    const lv_area_t a = {(lv_coord_t)(c.x - r), (lv_coord_t)(c.y - r), (lv_coord_t)(c.x + r), (lv_coord_t)(c.y + r)};
    lv_draw_rect(ctx, &d, &a);
}

/* ---- the field: washes, columns, band ---- */

typedef struct {
    lv_coord_t x1[BAND_N], x2[BAND_N], y1[BAND_N], y2[BAND_N];   /* inclusive; empty while x2 < x1 */
} field_t;

static int band_edge(int parts)
{
    return (UI_W * parts + ZONE_PARTS / 2) / ZONE_PARTS;
}

/* Wave i covers from its front to the next wave's; each front comes in from the right edge and
 * stops on its column's left edge, and each column then shrinks into the band. */
static void field_at(uint32_t ms, field_t *f)
{
    lv_coord_t front[BAND_N + 1];
    int parts = 0;
    for (int i = 0; i < BAND_N; i++) {
        const int travel = UI_W - band_edge(parts);
        parts += ZONE[i].parts;
        front[i] = (lv_coord_t)(UI_W - travel * (int)ease_in_out2(progress(ms, WASH[i].from, WASH[i].from + WASH[i].ms)) / 1000);
    }
    front[BAND_N] = UI_W;
    for (int i = 0; i < BAND_N; i++) {
        const uint32_t from = COL_FROM_MS + (uint32_t)i * COL_GAP_MS;
        const int c = (int)ease_in_out2(progress(ms, from, from + COL_MS));
        f->x1[i] = front[i];
        f->x2[i] = (lv_coord_t)(front[i + 1] - 1);
        f->y1[i] = (lv_coord_t)(BAND_Y * c / 1000);
        f->y2[i] = (lv_coord_t)(UI_H - 1 - (UI_H - BAND_Y - BAND_H) * c / 1000);
    }
}

static void field_draw_cb(lv_event_t *e)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    field_t f;
    field_at(S.field_ms, &f);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_COVER;
    for (int i = 0; i < BAND_N; i++) {
        if (f.x2[i] >= f.x1[i]) {
            d.bg_color = lv_color_hex(ZONE[i].rgb);
            const lv_area_t a = {f.x1[i], f.y1[i], f.x2[i], f.y2[i]};
            lv_draw_rect(ctx, &d, &a);
        }
    }
}

static void field_dirty(lv_coord_t x1, lv_coord_t y1, lv_coord_t x2, lv_coord_t y2)
{
    const lv_area_t a = {LV_MIN(x1, x2), LV_MIN(y1, y2), LV_MAX(x1, x2), LV_MAX(y1, y2)};
    lv_obj_invalidate_area(S.field, &a);
}

/* Repaints the strips the edges crossed since the field was last drawn. */
static void field_step(uint32_t ms)
{
    field_t a, b;
    field_at(S.field_ms, &a);
    field_at(ms, &b);
    S.field_ms = ms;
    for (int i = 0; i < BAND_N; i++) {
        if (a.x1[i] != b.x1[i]) {
            field_dirty(a.x1[i], 0, b.x1[i], UI_H - 1);
        }
        const lv_coord_t x1 = LV_MIN(a.x1[i], b.x1[i]), x2 = LV_MAX(a.x2[i], b.x2[i]);
        if (x2 >= x1 && a.y1[i] != b.y1[i]) {
            field_dirty(x1, a.y1[i], x2, b.y1[i]);
        }
        if (x2 >= x1 && a.y2[i] != b.y2[i]) {
            field_dirty(x1, a.y2[i], x2, b.y2[i]);
        }
    }
    if (!S.washed && ms >= WASH[0].from + WASH[0].ms) {
        S.washed = true;
        printf("UI splash: first wash landed at +%lu ms\n", (unsigned long)ms);
    }
}

/* ---- the trace ---- */

/* Segment i runs from TRACE[i] to TRACE[i + 1]; its colour is the zone at its middle. */
static uint32_t seg_rgb(int i)
{
    if (i > TRACE_N - 2) {
        i = TRACE_N - 2;
    }
    const lv_coord_t y = (lv_coord_t)((TRACE[i].y + TRACE[i + 1].y) / 2);
    int edge = ZONE_Y;
    for (int z = 0; z < BAND_N - 1; z++) {
        edge += ZONE[z].parts * ZONE_PART;
        if (y < edge) {
            return ZONE[z].rgb;
        }
    }
    return ZONE[BAND_N - 1].rgb;
}

/* The zone colour, whitened on the segments just behind the head. */
static uint32_t seg_ink(int i)
{
    const int behind = S.k - i;
    if (behind < 0 || behind >= TAIL_N || !S.tail) {
        return seg_rgb(i);
    }
    return mix_rgb(seg_rgb(i), COLOR_TEXT_WHITE, (uint32_t)TAIL_MIX * (TAIL_N - behind) / TAIL_N * S.tail / 1000);
}

static void trace_draw_cb(lv_event_t *e)
{
    if (!S.started) {
        return;
    }
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.width = LINE_W;
    d.opa = LV_OPA_COVER;
    d.round_start = 1;
    d.round_end = 1;
    for (int i = 0; i < S.k; i++) {
        d.color = lv_color_hex(seg_ink(i));
        lv_draw_line(ctx, &d, &TRACE[i], &TRACE[i + 1]);
    }
    if (S.head.x != TRACE[S.k].x || S.head.y != TRACE[S.k].y) {
        d.color = lv_color_hex(seg_ink(S.k));
        lv_draw_line(ctx, &d, &TRACE[S.k], &S.head);
    }
    if (!S.arrived) {
        const uint32_t rgb = seg_rgb(S.k);
        disc(ctx, S.head, HALO_R, rgb, HALO_OPA);
        disc(ctx, S.head, HEAD_R, mix_rgb(rgb, COLOR_TEXT_WHITE, HEAD_MIX), LV_OPA_COVER);
    }
}

/* Repaints from point `from` to the head: the new stretch, the tail whose glow moved, the head. */
static void trace_dirty(int from)
{
    lv_area_t a = {S.head.x, S.head.y, S.head.x, S.head.y};
    for (int i = LV_MAX(from, 0); i <= S.k; i++) {
        grow(&a, TRACE[i]);
    }
    a.x1 -= TRACE_PAD;
    a.y1 -= TRACE_PAD;
    a.x2 += TRACE_PAD;
    a.y2 += TRACE_PAD;
    lv_obj_invalidate_area(S.trace, &a);
}

/* Half linear, half smoothstep: it starts and lands gently and never rushes. */
static void trace_step(uint32_t ms)
{
    if (ms < TRACE_FROM_MS) {
        return;
    }
    if (S.arrived) {
        const uint16_t tail = (uint16_t)(1000 - progress(ms, TRACE_TO_MS, TRACE_TO_MS + TAIL_FADE_MS));
        if (tail != S.tail) {
            S.tail = tail;
            trace_dirty(S.k - TAIL_N);
        }
        return;
    }
    const uint32_t q = progress(ms, TRACE_FROM_MS, TRACE_TO_MS);
    const uint32_t smooth = q * q / 1000 * (3000 - 2 * q) / 1000;
    const uint32_t f = (q + smooth) / 2 * (TRACE_N - 1);   /* thousandths of a segment */
    int k = (int)(f / 1000);
    const int frac = (int)(f % 1000);
    lv_point_t head = TRACE[k];
    if (k < TRACE_N - 1) {
        const lv_point_t a = TRACE[k], b = TRACE[k + 1];
        head.x = (lv_coord_t)(a.x + (b.x - a.x) * frac / 1000);
        head.y = (lv_coord_t)(a.y + (b.y - a.y) * frac / 1000);
    } else {
        k = TRACE_N - 1;
    }
    /* After a stall the first tick can come with the head already well along. */
    const int from = S.started ? S.k - TAIL_N : 0;
    const bool moved = !S.started || k != S.k || head.x != S.head.x || head.y != S.head.y;
    S.started = true;
    S.k = (uint8_t)k;
    S.head = head;
    S.tail = 1000;
    if (moved) {
        trace_dirty(from);
    }
    if (q >= 1000) {
        S.arrived = true;
        trace_dirty(S.k - TAIL_N);   /* the head goes */
        printf("UI splash: trace landed at +%lu ms\n", (unsigned long)ms);
    }
}

/* ---- the word ---- */

static void mark_draw_cb(lv_event_t *e)
{
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(e);
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(e), &box);
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = MARK_FONT;
    for (int i = 0; i < MARK_N; i++) {
        if (S.opa[i] == LV_OPA_TRANSP) {
            continue;
        }
        const lv_point_t pen = {(lv_coord_t)(box.x1 + S.pen[i]), (lv_coord_t)(box.y1 + MARK_PAD + S.dy[i])};
        if (S.glow_opa[i]) {
            d.color = S.glow[i];
            for (int g = 0; g < GLOW_N; g++) {
                d.opa = (lv_opa_t)(GLOW[g].opa * S.glow_opa[i] / 255);
                const lv_point_t p = {(lv_coord_t)(pen.x + GLOW[g].dx), (lv_coord_t)(pen.y + GLOW[g].dy)};
                lv_draw_letter(ctx, &d, &p, (uint32_t)MARK[i]);
            }
        }
        d.color = S.ink[i];
        d.opa = S.opa[i];
        lv_draw_letter(ctx, &d, &pen, (uint32_t)MARK[i]);
    }
}

static void letter_dirty(int i)
{
    const lv_area_t a = {(lv_coord_t)(MARK_X - MARK_PAD + S.pen[i] - MARK_PAD), MARK_Y - MARK_PAD,
                         (lv_coord_t)(MARK_X - MARK_PAD + S.pen[i + 1] - MARK_LS + MARK_PAD - 1),
                         (lv_coord_t)(MARK_Y + MARK_PAD + lv_font_get_line_height(MARK_FONT) - 1)};
    lv_obj_invalidate_area(S.mark, &a);
}

/* The colour of letter i's glow: round the five colours, i steps behind the C, eased between them,
 * and drawn into ACCENT_BLUE at the end. */
static lv_color_t glow_rgb(int i, uint32_t ms)
{
    const uint32_t cycle = GLOW_STEP_MS * GLOW_COLOURS;
    const uint32_t at = (ms + cycle * MARK_N - (uint32_t)i * GLOW_STEP_MS) % cycle;
    const int c = (int)(at / GLOW_STEP_MS);
    const uint32_t q = ease_in_out2((at % GLOW_STEP_MS) * 1000 / GLOW_STEP_MS);
    const lv_color_t now = lv_color_mix(lv_color_hex(GLOW_RGB[(c + 1) % GLOW_COLOURS]), lv_color_hex(GLOW_RGB[c]),
                                        (uint8_t)(q * 255 / 1000));
    const uint32_t rest = ease_in_out2(progress(ms, GLOW_REST_FROM_MS, GLOW_REST_MS));
    return lv_color_mix(lv_color_hex(COLOR_ACCENT_BLUE), now, (uint8_t)(rest * 255 / 1000));
}

/* Arrivals, then the glow. True once every letter is white, in place and its glow at rest. */
static bool mark_step(uint32_t ms)
{
    bool done = ms >= GLOW_REST_MS;
    const bool all = done;   /* the final step reaches every letter at once */
    S.ticks++;
    for (int i = 0; i < MARK_N; i++) {
        const uint32_t from = LETTER_FROM_MS + (uint32_t)i * LETTER_GAP_MS;
        if (ms < from) {
            done = false;
            continue;
        }
        const uint32_t t = ms - from;
        const lv_color_t c = lv_color_hex(mix_rgb(ZONE[i].rgb, COLOR_TEXT_WHITE, (uint32_t)keyed(KEYS(LETTER_WHITE), t)));
        const lv_opa_t opa = (lv_opa_t)keyed(KEYS(LETTER_OPA), t);
        const int8_t dy = (int8_t)keyed(KEYS(LETTER_DY), t);
        if (c.full != S.ink[i].full || opa != S.opa[i] || dy != S.dy[i]) {
            S.ink[i] = c;
            S.opa[i] = opa;
            S.dy[i] = dy;
            letter_dirty(i);
        }
        if (t < LETTER_MS || (!all && ((S.ticks + i) & 1))) {
            continue;   /* two letters' glow steps per tick */
        }
        const lv_color_t g = glow_rgb(i, ms);
        const lv_opa_t gopa = (lv_opa_t)(progress(t, LETTER_MS, LETTER_MS + GLOW_IN_MS) * 255 / 1000);
        if (g.full != S.glow[i].full || gopa != S.glow_opa[i]) {
            S.glow[i] = g;
            S.glow_opa[i] = gopa;
            letter_dirty(i);
        }
    }
    return done;
}

/* ---- the ring, the arrows, the credit ---- */

static void ring_step(uint32_t ms)
{
    if (!S.arrived) {
        return;
    }
    const uint32_t dt = ms - TRACE_TO_MS;
    const int r = keyed(KEYS(RING_KEYS), dt);
    lv_obj_set_pos(S.ring, (lv_coord_t)(RING_CX - r), (lv_coord_t)(RING_CY - r));   /* LVGL sets only on a change */
    lv_obj_set_size(S.ring, (lv_coord_t)(2 * r), (lv_coord_t)(2 * r));
    ui_set_hidden(S.ring, false);
    ui_set_hidden(S.plus, dt < PLUS_AT_MS);
}

static void arrow_step(uint32_t ms)
{
    for (int j = 0; j < ARROW_N; j++) {
        if (ms < ARROW_RUN[j].from) {
            continue;
        }
        const bool rests = ARROW_RUN[j].x1 < UI_W;
        const uint32_t q = progress(ms, ARROW_RUN[j].from, ARROW_RUN[j].to);
        const int x = ARROW_X0 + (ARROW_RUN[j].x1 - ARROW_X0) * (int)(rests ? ease_out2(q) : ease_in_out2(q)) / 1000;
        const int at = LV_CLAMP(0, (x + ARROW_SZ / 2) * SWEEP_N / UI_W, SWEEP_N - 1);
        lv_obj_set_x(S.arrow[j], (lv_coord_t)x);
        ui_trend_set(S.arrow[j], (cygm_trend_t)SWEEP[at]);
        ui_set_hidden(S.arrow[j], x >= UI_W);
    }
}

/* Slides in from beyond the left edge to its margin, fading up as it comes. */
static void credit_step(uint32_t ms)
{
    if (ms < CREDIT_FROM_MS) {
        return;
    }
    const uint32_t e = ease_out2(progress(ms, CREDIT_FROM_MS, CREDIT_FROM_MS + CREDIT_MS));
    lv_obj_set_x(S.credit, (lv_coord_t)(-S.credit_w + (S.credit_w + FOOT_MX) * (int)e / 1000));
    const lv_opa_t opa = (lv_opa_t)(e * 255 / 1000);
    if (lv_obj_get_style_text_opa(S.credit, 0) != opa) {
        lv_obj_set_style_text_opa(S.credit, opa, 0);
    }
    ui_set_hidden(S.credit, false);
}

/* ---- life cycle ---- */

static void scr_delete_cb(lv_event_t *e)
{
    (void)e;
    if (S.timer) {
        lv_timer_del(S.timer);
    }
    memset(&S, 0, sizeof(S));
}

/* Loads home, deletes the splash, then lets ui_show_home() pull the snapshot and draw the chart on
 * the now active home screen, so its first frame is not the build defaults. */
static void handoff(uint32_t ms)
{
    lv_obj_t *home = S.home;
    lv_obj_t *scr = S.scr;
    const bool lit = S.lit;
    lv_scr_load(home);
    lv_obj_del(scr);   /* scr_delete_cb deletes the timer and clears S */
    if (lit) {
        backlight_policy_preview_end();
    }
    printf("UI splash: home loaded at +%lu ms\n", (unsigned long)ms);
    ui_show_home();
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    const uint32_t ms = lv_tick_elaps(S.t0);
    if (!S.lit && ms >= BL_AT_MS) {
        S.lit = true;
        backlight_policy_preview(BL_PCT);
    }
    if (!S.still) {
        field_step(ms);
        trace_step(ms);
        const bool word = mark_step(ms);
        ring_step(ms);
        arrow_step(ms);
        credit_step(ms);
        if (word && ms >= SETTLE_MS) {
            S.still = true;
            printf("UI splash: still at +%lu ms\n", (unsigned long)ms);
        }
    }
    if (S.home && ms >= UI_SPLASH_MIN_MS) {
        handoff(ms);   /* deletes this timer and the splash */
    }
}

static void build(lv_obj_t *scr)
{
    /* The version first, so the washes pass over it and the columns lift off it. */
    const bool release = strcmp(CYGM_VERSION_STAGE, "Release") == 0;
    char ver[48];
    snprintf(ver, sizeof(ver), "v%d.%d.%d%s%s", CYGM_VERSION_MAJOR, CYGM_VERSION_MINOR, CYGM_VERSION_PATCH,
             release ? "" : " ", release ? "" : CYGM_VERSION_STAGE);
    lv_obj_t *v = ui_label(scr, &lv_font_montserrat_12, COLOR_TEXT_GRAY, ver);
    /* One line above the credit: the owner's longer credit text runs under this corner otherwise. */
    lv_obj_align(v, LV_ALIGN_BOTTOM_RIGHT, -FOOT_MX, -FOOT_MY - 16);

    S.field = ui_plain(scr);
    lv_obj_set_size(S.field, UI_W, UI_H);
    lv_obj_add_event_cb(S.field, field_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    /* The trace object spans the curve's box with room for the head's halo. */
    lv_area_t box = {TRACE[0].x, TRACE[0].y, TRACE[0].x, TRACE[0].y};
    for (int i = 1; i < TRACE_N; i++) {
        grow(&box, TRACE[i]);
    }
    S.trace = ui_plain(scr);
    lv_obj_set_pos(S.trace, box.x1 - TRACE_PAD, box.y1 - TRACE_PAD);
    lv_obj_set_size(S.trace, lv_area_get_width(&box) + 2 * TRACE_PAD, lv_area_get_height(&box) + 2 * TRACE_PAD);
    lv_obj_add_event_cb(S.trace, trace_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    /* The word: each letter at its pen position with the mark's spacing and kerning, as a label
     * would set it, with room round it for the drop and the glow. Nothing shows until a letter
     * arrives. */
    S.pen[0] = MARK_PAD;
    for (int i = 0; i < MARK_N; i++) {
        const uint32_t adv = lv_font_get_glyph_width(MARK_FONT, (uint32_t)MARK[i], (uint32_t)MARK[i + 1]);
        S.pen[i + 1] = (lv_coord_t)(S.pen[i] + (lv_coord_t)adv + MARK_LS);
    }
    S.mark = ui_plain(scr);
    lv_obj_set_pos(S.mark, MARK_X - MARK_PAD, MARK_Y - MARK_PAD);
    lv_obj_set_size(S.mark, S.pen[MARK_N] - MARK_LS + MARK_PAD, lv_font_get_line_height(MARK_FONT) + 2 * MARK_PAD);
    lv_obj_add_event_cb(S.mark, mark_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    S.ring = ui_plain(scr);
    lv_obj_set_pos(S.ring, RING_CX - HEAD_R, RING_CY - HEAD_R);
    lv_obj_set_size(S.ring, 2 * HEAD_R, 2 * HEAD_R);
    lv_obj_set_style_radius(S.ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(S.ring, lv_color_hex(COLOR_ACCENT_BLUE), 0);
    lv_obj_set_style_bg_opa(S.ring, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(S.ring, RING_BW, 0);
    lv_obj_set_style_border_color(S.ring, lv_color_hex(COLOR_ACCENT_LIGHT), 0);
    lv_obj_set_style_border_opa(S.ring, LV_OPA_COVER, 0);
    lv_obj_add_flag(S.ring, LV_OBJ_FLAG_HIDDEN);

    S.plus = ui_label(scr, MARK_FONT, COLOR_TEXT_WHITE, "+");
    lv_obj_set_pos(S.plus, PLUS_X, PLUS_Y);
    lv_obj_add_flag(S.plus, LV_OBJ_FLAG_HIDDEN);

    for (int j = 0; j < ARROW_N; j++) {
        S.arrow[j] = ui_trend_create(scr, ARROW_SZ);
        lv_obj_set_pos(S.arrow[j], ARROW_X0, ARROW_Y);
        lv_obj_add_flag(S.arrow[j], LV_OBJ_FLAG_HIDDEN);
    }

    /* The credit: on the version's line, at the same size and colour, from the other corner. */
    S.credit = ui_label(scr, &lv_font_montserrat_12, COLOR_TEXT_GRAY, CREDIT);
    S.credit_w = lv_txt_get_width(CREDIT, (uint32_t)strlen(CREDIT), &lv_font_montserrat_12, 0, LV_TEXT_FLAG_NONE);
    lv_obj_align(S.credit, LV_ALIGN_BOTTOM_LEFT, -S.credit_w, -FOOT_MY);
    lv_obj_set_style_text_opa(S.credit, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(S.credit, LV_OBJ_FLAG_HIDDEN);
}

void ui_splash_show(void)
{
    if (S.scr) {
        return;
    }
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    build(scr);
    lv_obj_add_event_cb(scr, scr_delete_cb, LV_EVENT_DELETE, NULL);

    /* Test card 1's corner markers sit on the top layer; ui_show_home() hid them before the
     * backlight came on, and now the splash is what comes on. */
    testcard_markers_show(false);
    lv_obj_t *old = lv_scr_act();
    lv_scr_load(scr);
    if (old && old != scr) {
        lv_obj_del(old);
    }
    S.scr = scr;
    S.t0 = lv_tick_get();
    S.timer = lv_timer_create(tick_cb, TICK_MS, NULL);
    printf("UI splash shown at %lu ms\n", (unsigned long)esp_log_timestamp());
}

bool ui_splash_active(void)
{
    return S.scr != NULL;
}

void ui_splash_finish(lv_obj_t *home)
{
    if (!S.scr || !home) {
        return;
    }
    S.home = home;
    const uint32_t ms = lv_tick_elaps(S.t0);
    if (ms >= UI_SPLASH_MIN_MS) {
        handoff(ms);
    }
}
