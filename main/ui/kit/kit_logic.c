#include "kit_logic.h"

#include <stdio.h>
#include <string.h>

/* ---- units ---- */

int kit_mgdl_to_tenths(int mgdl)
{
    return (mgdl * 555 + 500) / 1000;
}

void kit_fmt_glucose(int mgdl, bool mmol, char *buf, size_t n)
{
    if (mmol) {
        const int t = kit_mgdl_to_tenths(mgdl);
        snprintf(buf, n, "%d.%d", t / 10, t % 10);
    } else {
        snprintf(buf, n, "%d", mgdl);
    }
}

bool kit_tenths_to_mgdl(int tenths, int32_t min, int32_t max, int32_t *out)
{
    if (tenths < 0) {
        return false;
    }
    /* Every m with (555 m + 500) / 1000 == tenths: lo <= m <= hi. */
    const int32_t lo = tenths == 0 ? 0 : (1000 * tenths - 500 + 554) / 555;
    const int32_t hi = (1000 * tenths + 500 + 554) / 555 - 1;
    const int32_t a = lo > min ? lo : min;
    const int32_t b = hi < max ? hi : max;
    if (a > b) {
        return false;
    }
    int32_t m = (2000 * tenths + 555) / 1110;   /* round(tenths * 1000 / 555) */
    if (m < a) {
        m = a;
    }
    if (m > b) {
        m = b;
    }
    *out = m;
    return true;
}

/* ---- stepper ---- */

int32_t kit_step(int32_t v, int dir, int32_t min, int32_t max, int32_t step)
{
    if (step <= 0) {
        step = 1;
    }
    if (max < min) {
        max = min;
    }
    if (v < min) {
        return min;
    }
    if (v > max) {
        return max;
    }
    const int32_t k = (v - min) / step;
    const bool on_grid = (v - min) % step == 0;
    int64_t next;
    if (dir > 0) {
        next = (int64_t)min + (int64_t)(k + 1) * step;
    } else if (dir < 0) {
        next = on_grid ? (int64_t)min + (int64_t)(k - 1) * step : (int64_t)min + (int64_t)k * step;
    } else {
        next = v;
    }
    if (next < min) {
        next = min;
    }
    if (next > max) {
        next = max;
    }
    return (int32_t)next;
}

void kit_repeat_press(kit_repeat_t *r, bool repeat, uint32_t now)
{
    r->down = true;
    r->repeat = repeat;
    r->t0 = now;
    r->emitted = 0;
}

int kit_repeat_tick(kit_repeat_t *r, uint32_t now)
{
    if (!r->down || !r->repeat) {
        return 0;
    }
    const uint32_t held = now - r->t0;
    if (held < KIT_REPEAT_DELAY_MS) {
        return 0;
    }
    const uint32_t due = 1 + (held - KIT_REPEAT_DELAY_MS) / KIT_REPEAT_PERIOD_MS;
    const int n = (int)(due - r->emitted);
    r->emitted = due;
    return n > 0 ? n : 0;
}

int kit_repeat_release(kit_repeat_t *r, uint32_t now)
{
    (void)now;
    if (!r->down) {
        return 0;
    }
    r->down = false;
    return r->emitted == 0 ? 1 : 0;
}

void kit_repeat_lost(kit_repeat_t *r)
{
    r->down = false;
}

/* ---- accelerating hold ---- */

void kit_accel_counts(uint32_t held_ms, uint32_t *slow, uint32_t *fast)
{
    uint32_t total = 0, before_fast = 0;
    if (held_ms >= KIT_ACCEL_DELAY_MS) {
        total = 1 + (held_ms - KIT_ACCEL_DELAY_MS) / KIT_ACCEL_PERIOD_MS;
    }
    /* Repeats due strictly before the fast time: at 500 + 150 k < 1500. */
    before_fast = 1 + (KIT_ACCEL_FAST_MS - 1 - KIT_ACCEL_DELAY_MS) / KIT_ACCEL_PERIOD_MS;
    *slow = total < before_fast ? total : before_fast;
    *fast = total - *slow;
}

void kit_accel_press(kit_accel_t *a, uint32_t now)
{
    a->down = true;
    a->t0 = now;
    a->slow = a->fast = 0;
}

uint32_t kit_accel_tick(kit_accel_t *a, uint32_t now, uint32_t *fast)
{
    *fast = 0;
    if (!a->down) {
        return 0;
    }
    uint32_t s, f;
    kit_accel_counts(now - a->t0, &s, &f);
    const uint32_t ds = s - a->slow, df = f - a->fast;
    a->slow = s;
    a->fast = f;
    *fast = df;
    return ds;
}

int kit_accel_release(kit_accel_t *a)
{
    if (!a->down) {
        return 0;
    }
    a->down = false;
    return (a->slow == 0 && a->fast == 0) ? 1 : 0;
}

void kit_accel_lost(kit_accel_t *a)
{
    a->down = false;
}

/* ---- the large stepper's draft ---- */

static int32_t floor_div(int32_t a, int32_t b)
{
    int32_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) {
        q--;
    }
    return q;
}

kit_stepped_t kit_stepper_step(int32_t cursor, int dir, bool fast, int32_t step, int32_t step_fast, int32_t lo,
                               int32_t hi, bool wrap)
{
    kit_stepped_t r = {cursor, false, dir > 0};
    if (step <= 0) {
        step = 1;
    }
    if (step_fast <= 0) {
        step_fast = step;
    }
    if (hi < lo) {
        hi = lo;
    }
    if (dir == 0) {
        return r;
    }
    if (!wrap && ((dir > 0 && cursor >= hi) || (dir < 0 && cursor <= lo))) {
        r.refused = true;
        return r;
    }
    int64_t t;
    if (fast) {
        const int32_t k = floor_div(cursor, step_fast);
        t = dir > 0 ? (int64_t)(k + 1) * step_fast
                    : (cursor % step_fast == 0 ? (int64_t)(k - 1) * step_fast : (int64_t)k * step_fast);
    } else {
        t = (int64_t)cursor + (int64_t)dir * step;
    }
    if (wrap) {
        /* Onto the step's grid: past the end, the first multiple of step at or above lo; before the start, the
         * last at or below hi (max 1435 by 15 wraps to 1425, 23:45, not 1435). */
        const int64_t first = (int64_t)floor_div(lo + step - 1, step) * step;
        const int64_t last = (int64_t)floor_div(hi, step) * step;
        if (t > hi) {
            t = first <= hi ? first : lo;
        } else if (t < lo) {
            t = last >= lo ? last : hi;
        }
    } else {
        if (t > hi) {
            t = hi;
        }
        if (t < lo) {
            t = lo;
        }
    }
    r.cursor = (int32_t)t;
    return r;
}

int32_t kit_glucose_cursor(int32_t mgdl, bool mmol)
{
    return mmol ? kit_mgdl_to_tenths((int)mgdl) : mgdl;
}

void kit_glucose_bounds(int32_t min, int32_t max, bool mmol, int32_t *lo, int32_t *hi)
{
    *lo = kit_glucose_cursor(min, mmol);
    *hi = kit_glucose_cursor(max, mmol);
}

int32_t kit_glucose_store(int32_t cursor, bool mmol, int32_t start, int32_t min, int32_t max)
{
    if (!mmol) {
        return cursor < min ? min : cursor > max ? max : cursor;
    }
    if (cursor == kit_mgdl_to_tenths((int)start) && start >= min && start <= max) {
        return start;
    }
    int32_t v;
    if (kit_tenths_to_mgdl((int)cursor, min, max, &v)) {
        return v;
    }
    return cursor <= kit_mgdl_to_tenths((int)min) ? min : max;
}

bool kit_draft_dirty(int32_t store, int32_t start)
{
    return store != start;
}

/* ---- the inline stepper row ---- */

int32_t kit_row_hold_step(int32_t v, int dir, bool fast, int32_t min, int32_t max, int32_t step)
{
    if (!fast || v < min || v > max) {
        return kit_step(v, dir, min, max, step);   /* a value outside the range comes back to its edge */
    }
    if (step <= 0) {
        step = 1;
    }
    const kit_stepped_t s = kit_stepper_step(v, dir, true, step, step * KIT_ROW_FAST_MUL, min, max, false);
    return s.refused ? v : s.cursor;
}

/* ---- text ---- */

void kit_text_cut(char *dst, size_t n, const char *src)
{
    if (!dst || !n) {
        return;
    }
    if (!src) {
        src = "";
    }
    const size_t len = strlen(src);
    if (len < n) {
        memcpy(dst, src, len + 1);
        return;
    }
    const bool dots = n >= 4;
    size_t keep = dots ? n - 4 : n - 1;
    /* src[keep] is the first byte left out: while it continues a character, that character was split. */
    while (keep > 0 && ((unsigned char)src[keep] & 0xC0u) == 0x80u) {
        keep--;
    }
    memcpy(dst, src, keep);
    if (dots) {
        memcpy(dst + keep, "...", 4);
    } else {
        dst[keep] = '\0';
    }
}

/* ---- hold-to-confirm ---- */

void kit_hold_init(kit_hold_sm_t *h, uint32_t hold_ms)
{
    memset(h, 0, sizeof(*h));
    h->hold_ms = hold_ms ? hold_ms : KIT_HOLD_FILL_MS;
}

void kit_hold_press(kit_hold_sm_t *h, uint32_t now)
{
    if (h->state == KIT_HS_CARD) {
        return;   /* the card is modal; a press under it cannot start another hold */
    }
    h->state = KIT_HS_FILLING;
    h->t_press = now;
}

uint16_t kit_hold_fill(kit_hold_sm_t *h, uint32_t now)
{
    if (h->state == KIT_HS_FULL || h->state == KIT_HS_CARD) {
        return 1000;
    }
    if (h->state != KIT_HS_FILLING) {
        return 0;
    }
    const uint32_t held = now - h->t_press;
    if (held >= h->hold_ms) {
        h->state = KIT_HS_FULL;
        return 1000;
    }
    return (uint16_t)((uint64_t)held * 1000 / h->hold_ms);
}

bool kit_hold_release(kit_hold_sm_t *h, uint32_t now)
{
    if (h->state == KIT_HS_FILLING) {
        kit_hold_fill(h, now);   /* a release after hold_ms counts even if no tick saw it */
    }
    if (h->state == KIT_HS_FULL) {
        h->state = KIT_HS_CARD;
        h->t_card = now;
        return true;
    }
    if (h->state == KIT_HS_FILLING) {
        h->state = KIT_HS_IDLE;
    }
    return false;
}

void kit_hold_lost(kit_hold_sm_t *h)
{
    if (h->state == KIT_HS_FILLING || h->state == KIT_HS_FULL) {
        h->state = KIT_HS_IDLE;
    }
}

bool kit_hold_confirm_tap(kit_hold_sm_t *h, uint32_t now)
{
    if (h->state != KIT_HS_CARD || now - h->t_card < KIT_HOLD_ARM_MS) {
        return false;
    }
    h->state = KIT_HS_IDLE;
    return true;
}

void kit_hold_cancel(kit_hold_sm_t *h)
{
    h->state = KIT_HS_IDLE;
}

/* ---- keyboard ---- */

#define BS KIT_SYM_BACKSPACE
#define OK KIT_SYM_OK

static const char *const map_lower[] = {
    "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
    "a", "s", "d", "f", "g", "h", "j", "k", "l", "\n",
    "ABC", "z", "x", "c", "v", "b", "n", "m", BS, "\n",
    "1#", " ", ".", OK, "",
};

static const char *const map_upper[] = {
    "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
    "A", "S", "D", "F", "G", "H", "J", "K", "L", "\n",
    "abc", "Z", "X", "C", "V", "B", "N", "M", BS, "\n",
    "1#", " ", ".", OK, "",
};

static const char *const map_sym1[] = {
    "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
    "@", "#", "$", "%", "&", "*", "-", "+", "=", "\n",
    "abc", "(", ")", "!", "?", "/", "_", ":", BS, "\n",
    "#+=", " ", ".", OK, "",
};

static const char *const map_sym2[] = {
    "<", ">", "[", "]", "{", "}", "\\", "|", "^", "~", "\n",
    "\"", "'", ",", ";", "`", "!", "?", ":", "*", "\n",
    "abc", "(", ")", "/", "_", "-", "+", "=", BS, "\n",
    "1#", " ", ".", OK, "",
};

#undef BS
#undef OK

const char *const *const kit_kb_map[KIT_KB_MAPS] = {map_lower, map_upper, map_sym1, map_sym2};

size_t kit_kb_key_count(int map)
{
    if (map < 0 || map >= KIT_KB_MAPS) {
        return 0;
    }
    size_t n = 0;
    for (const char *const *k = kit_kb_map[map]; (*k)[0] != '\0'; k++) {
        if (strcmp(*k, "\n") != 0) {
            n++;
        }
    }
    return n;
}

kit_key_t kit_kb_key(const char *txt)
{
    kit_key_t k = {0};
    if (txt == NULL || txt[0] == '\0') {
        return k;
    }
    if (!strcmp(txt, "ABC")) {
        k.kind = KIT_KEY_MODE;
        k.map = KIT_KB_UPPER;
    } else if (!strcmp(txt, "abc")) {
        k.kind = KIT_KEY_MODE;
        k.map = KIT_KB_LOWER;
    } else if (!strcmp(txt, "1#")) {
        k.kind = KIT_KEY_MODE;
        k.map = KIT_KB_SYM1;
    } else if (!strcmp(txt, "#+=")) {
        k.kind = KIT_KEY_MODE;
        k.map = KIT_KB_SYM2;
    } else if (!strcmp(txt, KIT_SYM_BACKSPACE)) {
        k.kind = KIT_KEY_BACKSPACE;
    } else if (!strcmp(txt, KIT_SYM_OK)) {
        k.kind = KIT_KEY_OK;
    } else if (txt[1] == '\0' && txt[0] >= 0x20 && txt[0] <= 0x7E) {
        k.kind = KIT_KEY_CHAR;
        k.ch = txt[0];
    }
    return k;
}

/* ---- shift and caps lock ---- */

static bool letter_map(int map)
{
    return map == KIT_KB_LOWER || map == KIT_KB_UPPER;
}

static bool is_letter(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

void kit_kb_init(kit_kb_state_t *s)
{
    memset(s, 0, sizeof(*s));
    s->map = KIT_KB_LOWER;
    s->shift = KIT_SHIFT_OFF;
}

void kit_kb_show(kit_kb_state_t *s, int map)
{
    kit_kb_init(s);
    if (map >= 0 && map < KIT_KB_MAPS) {
        s->map = (uint8_t)map;
    }
    if (s->map == KIT_KB_UPPER) {
        s->shift = KIT_SHIFT_ONCE;
    }
}

bool kit_kb_apply(kit_kb_state_t *s, kit_key_t key, uint32_t now)
{
    const uint8_t before = s->map;
    const bool armed = s->armed;
    s->armed = false;
    if (key.kind == KIT_KEY_MODE && letter_map(s->map) && letter_map(key.map)) {
        if (s->shift == KIT_SHIFT_OFF) {
            s->shift = KIT_SHIFT_ONCE;
            s->armed = true;
            s->t_arm = now;
        } else if (s->shift == KIT_SHIFT_ONCE && armed && (uint32_t)(now - s->t_arm) <= KIT_SHIFT_DOUBLE_MS) {
            s->shift = KIT_SHIFT_LOCK;
        } else {
            s->shift = KIT_SHIFT_OFF;
        }
        s->map = s->shift == KIT_SHIFT_OFF ? KIT_KB_LOWER : KIT_KB_UPPER;
    } else if (key.kind == KIT_KEY_MODE && letter_map(key.map)) {
        s->map = s->shift == KIT_SHIFT_OFF ? KIT_KB_LOWER : KIT_KB_UPPER;
    } else if (key.kind == KIT_KEY_MODE && key.map < KIT_KB_MAPS) {
        s->map = key.map;
    } else if (key.kind == KIT_KEY_CHAR && s->shift == KIT_SHIFT_ONCE && is_letter(key.ch)) {
        s->shift = KIT_SHIFT_OFF;
        s->map = KIT_KB_LOWER;
    }
    return s->map != before;
}

int kit_kb_shift_key(int map)
{
    if (!letter_map(map)) {
        return -1;
    }
    int i = 0;
    for (const char *const *k = kit_kb_map[map]; (*k)[0] != '\0'; k++) {
        if (!strcmp(*k, "\n")) {
            continue;
        }
        const kit_key_t key = kit_kb_key(*k);
        if (key.kind == KIT_KEY_MODE && letter_map(key.map) && key.map != map) {
            return i;
        }
        i++;
    }
    return -1;
}

bool kit_kb_previews(kit_key_t key)
{
    return key.kind == KIT_KEY_CHAR && key.ch != ' ';
}

/* ---- the key preview ---- */

void kit_bubble_place(int x1, int y1, int x2, int y2, int w, int h, int *x, int *y)
{
    int bx = x1 + (x2 - x1 + 1 - KIT_BUBBLE_W) / 2;
    if (bx > w - KIT_BUBBLE_W) {
        bx = w - KIT_BUBBLE_W;
    }
    if (bx < 0) {
        bx = 0;
    }
    int by = y1 - KIT_BUBBLE_GAP - KIT_BUBBLE_H;
    if (by < 0) {
        by = y2 + 1 + KIT_BUBBLE_GAP;
    }
    if (by > h - KIT_BUBBLE_H) {
        by = h - KIT_BUBBLE_H;
    }
    if (by < 0) {
        by = 0;
    }
    *x = bx;
    *y = by;
}

/* ---- text entry ---- */

void kit_text_init(kit_text_t *t, const char *initial, uint16_t max)
{
    memset(t, 0, sizeof(*t));
    t->max = (max == 0 || max > KIT_TEXT_MAX) ? KIT_TEXT_MAX : max;
    if (initial) {
        for (const char *p = initial; *p && t->len < t->max; p++) {
            if (*p >= 0x20 && *p <= 0x7E) {
                t->buf[t->len++] = *p;
            }
        }
    }
    t->cur = t->len;
}

bool kit_text_insert(kit_text_t *t, char c)
{
    if (c < 0x20 || c > 0x7E || t->len >= t->max) {
        return false;
    }
    memmove(&t->buf[t->cur + 1], &t->buf[t->cur], t->len - t->cur);
    t->buf[t->cur++] = c;
    t->buf[++t->len] = '\0';
    return true;
}

bool kit_text_backspace(kit_text_t *t)
{
    if (t->cur == 0) {
        return false;
    }
    memmove(&t->buf[t->cur - 1], &t->buf[t->cur], t->len - t->cur);
    t->cur--;
    t->buf[--t->len] = '\0';
    return true;
}

void kit_text_left(kit_text_t *t)
{
    if (t->cur > 0) {
        t->cur--;
    }
}

void kit_text_right(kit_text_t *t)
{
    if (t->cur < t->len) {
        t->cur++;
    }
}

void kit_text_wipe(kit_text_t *t)
{
    volatile char *p = (volatile char *)t;
    for (size_t i = 0; i < sizeof(*t); i++) {
        p[i] = 0;
    }
}

/* ---- number entry ---- */

void kit_num_init(kit_num_t *b, bool glucose, bool mmol, int32_t initial)
{
    memset(b, 0, sizeof(*b));
    b->glucose = glucose;
    b->mmol = glucose && mmol;
    if (initial < 0) {
        initial = 0;
    }
    if (initial > 999999) {
        initial = 999999;
    }
    char tmp[24];
    if (b->mmol) {
        kit_fmt_glucose(initial, true, tmp, sizeof(tmp));
    } else {
        snprintf(tmp, sizeof(tmp), "%ld", (long)initial);
    }
    size_t l = strlen(tmp);
    if (l > sizeof(b->buf) - 1) {
        l = sizeof(b->buf) - 1;
    }
    memcpy(b->buf, tmp, l);
    b->buf[l] = '\0';
    b->len = (uint8_t)l;
    b->fresh = true;
}

bool kit_num_key(kit_num_t *b, char key)
{
    if (key == '\b') {
        if (b->fresh) {
            b->len = 0;
            b->fresh = false;
        } else if (b->len > 0) {
            b->len--;
        }
        b->buf[b->len] = '\0';
        return true;
    }
    const bool digit = key >= '0' && key <= '9';
    if (!digit && key != '.') {
        return false;
    }
    if (key == '.' && !b->mmol) {
        return false;
    }
    char work[sizeof(b->buf)];
    uint8_t len = b->fresh ? 0 : b->len;
    memcpy(work, b->buf, len);
    work[len] = '\0';
    const char *dot = strchr(work, '.');
    if (key == '.') {
        if (dot) {
            return false;
        }
        if (len == 0) {
            work[len++] = '0';
        }
        work[len++] = '.';
    } else {
        if (b->mmol) {
            if (dot ? (len - (uint8_t)(dot - work) - 1) >= 1 : len >= (b->max_int ? b->max_int : 2)) {
                return false;   /* one decimal, two integer digits (33.3 is the largest D.1 value) */
            }
        } else if (len >= (b->max_int ? b->max_int : (b->glucose ? 3 : 6))) {
            return false;
        }
        if (len == 1 && work[0] == '0') {
            len = 0;   /* no leading zero */
        }
        work[len++] = key;
    }
    work[len] = '\0';
    memcpy(b->buf, work, len + 1);
    b->len = len;
    b->fresh = false;
    return true;
}

bool kit_num_value(const kit_num_t *b, int32_t min, int32_t max, int32_t *out)
{
    if (b->len == 0) {
        return false;
    }
    int32_t ip = 0, dec = 0;
    bool seen_dot = false, any_digit = false;
    for (uint8_t i = 0; i < b->len; i++) {
        const char c = b->buf[i];
        if (c == '.') {
            seen_dot = true;
        } else if (c >= '0' && c <= '9') {
            any_digit = true;
            if (seen_dot) {
                dec = c - '0';
            } else {
                ip = ip * 10 + (c - '0');
            }
        } else {
            return false;
        }
    }
    if (!any_digit) {
        return false;
    }
    if (b->mmol) {
        return kit_tenths_to_mgdl((int)(ip * 10 + dec), min, max, out);
    }
    if (ip < min || ip > max) {
        return false;
    }
    *out = ip;
    return true;
}

void kit_num_init_text(kit_num_t *b, bool glucose, bool mmol, const char *text, uint8_t max_int)
{
    memset(b, 0, sizeof(*b));
    b->glucose = glucose;
    b->mmol = glucose && mmol;
    b->max_int = max_int;
    size_t l = text ? strlen(text) : 0;
    if (l > sizeof(b->buf) - 1) {
        l = sizeof(b->buf) - 1;
    }
    if (l) {
        memcpy(b->buf, text, l);
    }
    b->buf[l] = '\0';
    b->len = (uint8_t)l;
    b->fresh = true;
}

/* ---- a typed value for a stepper ---- */

uint8_t kit_int_digits(int32_t max)
{
    uint8_t n = 1;
    for (int64_t v = max < 0 ? -(int64_t)max : max; v >= 10; v /= 10) {
        n++;
    }
    return n;
}

kit_typed_t kit_typed_parse(const char *text, bool glucose, bool mmol, uint8_t max_int, int32_t *cursor)
{
    mmol = glucose && mmol;
    if (!max_int) {
        max_int = mmol ? 2 : glucose ? 3 : 6;
    }
    int64_t ip = 0;
    int dec = -1, decimals = 0, digits = 0;
    bool any = false, dot = false;
    for (const char *p = text ? text : ""; *p; p++) {
        if (*p == '.') {
            if (dot || !mmol) {
                return KIT_TYPED_BAD;
            }
            dot = true;
        } else if (*p >= '0' && *p <= '9') {
            any = true;
            if (dot) {
                if (++decimals > 1) {
                    return KIT_TYPED_BAD;
                }
                dec = *p - '0';
            } else {
                ip = ip * 10 + (*p - '0');
                if (ip > 0 && ++digits > max_int) {
                    return KIT_TYPED_BAD;
                }
            }
        } else {
            return KIT_TYPED_BAD;
        }
    }
    if (!any) {
        return KIT_TYPED_EMPTY;
    }
    *cursor = mmol ? (int32_t)(ip * 10 + (dec < 0 ? 0 : dec)) : (int32_t)ip;
    return KIT_TYPED_OK;
}

kit_typed_t kit_typed_check(int32_t cursor, int32_t lo, int32_t hi, int32_t step, int32_t origin)
{
    if (cursor < lo) {
        return KIT_TYPED_BELOW;
    }
    if (cursor > hi) {
        return KIT_TYPED_ABOVE;
    }
    if (step > 1) {
        const int64_t d = (int64_t)cursor - origin;
        if (d % step != 0) {
            return KIT_TYPED_OFF_STEP;
        }
    }
    return KIT_TYPED_OK;
}

kit_say_t kit_typed_say(kit_typed_t t)
{
    switch (t) {
    case KIT_TYPED_BELOW:
    case KIT_TYPED_ABOVE:
        return KIT_SAY_BOUND;
    case KIT_TYPED_OFF_STEP:
        return KIT_SAY_STEP;
    default:
        return KIT_SAY_RANGE;
    }
}

/* ---- minutes of day ---- */

void kit_fmt_minutes(int32_t mins, bool h24, char *buf, size_t n)
{
    if (mins < 0) {
        mins = 0;
    }
    mins %= 24 * 60;
    const int h = (int)(mins / 60), m = (int)(mins % 60);
    if (h24) {
        snprintf(buf, n, "%02d:%02d", h, m);
    } else {
        snprintf(buf, n, "%d:%02d %s", h % 12 ? h % 12 : 12, m, h >= 12 ? "PM" : "AM");
    }
}

/* ---- the "what changed" toast ---- */

void kit_change_begin(kit_change_t *c, uint16_t id, int32_t before, uint32_t seq0, uint32_t now, bool same_burst)
{
    if (!(same_burst && c->id == id)) {
        c->undo_v = before;
    }
    c->id = id;
    c->seq0 = seq0;
    c->t0 = now;
    c->active = true;
}

int kit_change_check(kit_change_t *c, bool have, uint16_t id, int32_t new_v, uint32_t seq, bool saved, uint32_t now)
{
    if (!c->active) {
        return KIT_CH_NONE;
    }
    if (have && id == c->id && seq != c->seq0) {
        c->active = false;
        if (!saved) {
            return KIT_CH_FAILED;
        }
        return new_v == c->undo_v ? KIT_CH_BACK : KIT_CH_SHOW;
    }
    if (now - c->t0 >= KIT_CHANGE_WAIT_MS) {
        c->active = false;
        return KIT_CH_DROP;
    }
    return KIT_CH_WAIT;
}
