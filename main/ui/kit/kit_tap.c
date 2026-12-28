/*
 * Injected taps for the bench ("kit tap", "kit type", "kit ok"): a second pointer input device
 * that presses where it is told, so a tap takes LVGL's real path (hit test, press, release,
 * click, the keyboard's own key handling) rather than a hand-sent event. Its state is allocated
 * on first use (PSRAM), never in static internal RAM.
 *
 * Typing plans one tap at a time against the live keyboard: the key if the current map has the
 * character, otherwise the first mode key on the way to a map that has it. The text is wiped
 * as soon as the last tap is planned and never printed.
 */
#include "kit_internal.h"

#include <stdio.h>
#include <string.h>

#define TAPQ       64
#define GAP_MS     80        /* released this long between taps: the touch path's 60 ms release */
#define TAP_MS     80

typedef struct {
    int16_t x, y;             /* where the press starts */
    int16_t x2, y2;           /* where it ends: a drag when they differ, moved evenly over ms */
    uint16_t ms;
} tap_t;

typedef struct {
    lv_indev_drv_t drv;
    lv_indev_t *indev;
    tap_t q[TAPQ];
    int head, tail;
    int phase;                /* 0 idle, 1 pressed, 2 released gap */
    uint32_t until, t0;
    tap_t cur;
    lv_timer_t *typer;
    char text[KIT_TEXT_MAX + 1];
    size_t len, pos;
    bool ok_after;
    uint32_t taps;
} tapper_t;

static tapper_t *T;

static void read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;
    const uint32_t now = lv_tick_get();
    if (T->phase == 1 && (int32_t)(now - T->until) >= 0) {
        T->phase = 2;
        T->until = now + GAP_MS;
    } else if (T->phase == 2 && (int32_t)(now - T->until) >= 0) {
        T->phase = 0;
    }
    if (T->phase == 0 && T->head != T->tail) {
        T->cur = T->q[T->head];
        T->head = (T->head + 1) % TAPQ;
        T->phase = 1;
        T->until = now + T->cur.ms;
        T->t0 = now;
        T->taps++;
    }
    int32_t x = T->cur.x, y = T->cur.y;
    if (T->phase != 0 && (T->cur.x2 != T->cur.x || T->cur.y2 != T->cur.y)) {
        uint32_t t = now - T->t0;
        if (T->phase == 2 || t > T->cur.ms) {
            t = T->cur.ms;
        }
        x += ((int32_t)T->cur.x2 - T->cur.x) * (int32_t)t / T->cur.ms;
        y += ((int32_t)T->cur.y2 - T->cur.y) * (int32_t)t / T->cur.ms;
    }
    data->point.x = (lv_coord_t)x;
    data->point.y = (lv_coord_t)y;
    data->state = T->phase == 1 ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static bool ensure(void)
{
    if (T) {
        return true;
    }
    T = lv_mem_alloc(sizeof(*T));
    if (!T) {
        printf("KIT tap: no memory\n");
        return false;
    }
    memset(T, 0, sizeof(*T));
    lv_indev_drv_init(&T->drv);
    T->drv.type = LV_INDEV_TYPE_POINTER;
    T->drv.read_cb = read_cb;
    T->drv.disp = lv_disp_get_default();
    T->indev = lv_indev_drv_register(&T->drv);
    return T->indev != NULL;
}

bool kit_tap_drag(int16_t x, int16_t y, int16_t x2, int16_t y2, uint16_t press_ms)
{
    if (!ensure()) {
        return false;
    }
    const int next = (T->tail + 1) % TAPQ;
    if (next == T->head) {
        return false;
    }
    T->q[T->tail] = (tap_t){x, y, x2, y2, press_ms ? press_ms : TAP_MS};
    T->tail = next;
    return true;
}

bool kit_tap_queue(int16_t x, int16_t y, uint16_t press_ms)
{
    return kit_tap_drag(x, y, x, y, press_ms);
}

int kit_tap_pending(void)
{
    if (!T) {
        return 0;
    }
    return (T->tail - T->head + TAPQ) % TAPQ + (T->phase != 0) + (T->typer != NULL);
}

/* Centre of the first key on the live keyboard whose text is txt. */
static bool key_centre(lv_obj_t *kb, const char *txt, int16_t *x, int16_t *y)
{
    lv_btnmatrix_t *b = (lv_btnmatrix_t *)kb;
    for (uint16_t i = 0; i < b->btn_cnt; i++) {
        const char *t = lv_btnmatrix_get_btn_text(kb, i);
        if (t && !strcmp(t, txt)) {
            const lv_area_t *a = &b->button_areas[i];
            *x = (int16_t)(kb->coords.x1 + (a->x1 + a->x2) / 2);
            *y = (int16_t)(kb->coords.y1 + (a->y1 + a->y2) / 2);
            return true;
        }
    }
    return false;
}

static bool map_has_char(int m, char c)
{
    for (const char *const *k = kit_kb_map[m]; (*k)[0] != '\0'; k++) {
        const kit_key_t key = kit_kb_key(*k);
        if (key.kind == KIT_KEY_CHAR && key.ch == c) {
            return true;
        }
    }
    return false;
}

/* The text of the mode key to tap on map `from` to head for a map holding c (breadth first). */
static const char *first_hop(int from, char c)
{
    int prev[KIT_KB_MAPS];
    const char *via[KIT_KB_MAPS];
    for (int i = 0; i < KIT_KB_MAPS; i++) {
        prev[i] = -2;
        via[i] = NULL;
    }
    int q[KIT_KB_MAPS], h = 0, t = 0;
    q[t++] = from;
    prev[from] = -1;
    while (h < t) {
        const int m = q[h++];
        if (map_has_char(m, c)) {
            int cur = m;
            while (prev[cur] >= 0 && prev[cur] != from) {
                cur = prev[cur];
            }
            return cur == from ? NULL : via[cur];
        }
        for (const char *const *k = kit_kb_map[m]; (*k)[0] != '\0'; k++) {
            const kit_key_t key = kit_kb_key(*k);
            if (key.kind == KIT_KEY_MODE && prev[key.map] == -2) {
                prev[key.map] = m;
                via[key.map] = *k;
                q[t++] = key.map;
            }
        }
    }
    return NULL;
}

static void typer_stop(const char *why)
{
    if (T->typer) {
        lv_timer_del(T->typer);
        T->typer = NULL;
    }
    printf("KIT type %s: %u chars planned, %lu taps so far\n", why, (unsigned)T->pos, (unsigned long)T->taps);
    memset(T->text, 0, sizeof(T->text));
    T->len = T->pos = 0;
    T->ok_after = false;
}

static void typer_cb(lv_timer_t *tm)
{
    (void)tm;
    if (T->phase != 0 || T->head != T->tail) {
        return;   /* one tap at a time: the map may change on this release */
    }
    lv_obj_t *kb = kit_keyboard_matrix();
    if (!kb) {
        /* Closed by the OK this typer tapped last, or by something else mid-way. */
        typer_stop(T->pos >= T->len && !T->ok_after ? "done" : "aborted (keyboard closed)");
        return;
    }
    int16_t x, y;
    if (T->pos < T->len) {
        const char c = T->text[T->pos];
        const int m = kit_keyboard_map();
        const char s[2] = {c, 0};
        if (m >= 0 && map_has_char(m, c) && key_centre(kb, s, &x, &y)) {
            kit_tap_queue(x, y, TAP_MS);
            T->text[T->pos++] = 0;
            return;
        }
        const char *hop = m >= 0 ? first_hop(m, c) : NULL;
        if (!hop || !key_centre(kb, hop, &x, &y)) {
            typer_stop("aborted (character not reachable)");
            return;
        }
        kit_tap_queue(x, y, TAP_MS);
        return;
    }
    if (T->ok_after) {
        T->ok_after = false;
        if (key_centre(kb, KIT_SYM_OK, &x, &y)) {
            kit_tap_queue(x, y, TAP_MS);
        }
        return;
    }
    typer_stop("done");
}

bool kit_tap_type(const char *text, bool ok)
{
    if (!ensure()) {
        return false;
    }
    if (T->typer) {
        printf("KIT type busy\n");
        return false;
    }
    if (!kit_keyboard_matrix()) {
        printf("KIT type: no keyboard open\n");
        return false;
    }
    const size_t n = text ? strlen(text) : 0;
    if (n > KIT_TEXT_MAX) {
        printf("KIT type: %u chars is over %d\n", (unsigned)n, KIT_TEXT_MAX);
        return false;
    }
    memcpy(T->text, text ? text : "", n + 1);
    T->len = n;
    T->pos = 0;
    T->ok_after = ok;
    T->taps = 0;
    T->typer = lv_timer_create(typer_cb, 20, NULL);
    printf("KIT type: %u chars queued%s\n", (unsigned)n, ok ? ", then OK" : "");
    return true;
}
