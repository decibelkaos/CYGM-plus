/*
 * The settings kit's pure logic: no LVGL, no FreeRTOS, so the host suite (tests/host/test_kit.c)
 * compiles it. The LVGL files of the kit only draw what these functions decide.
 *
 *  - Units: the one mg/dL <-> mmol/L conversion. Storage is always mg/dL; mmol/L is display only,
 *    in integer tenths with the shipped rounding (mgdl * 555 + 500) / 1000. ui_fmt_glucose() in
 *    ui_theme.c is this file's kit_fmt_glucose().
 *  - Stepper: clamps on a grid anchored at min, never wraps.
 *  - Hold-to-repeat and hold-to-confirm: state machines driven by a millisecond clock.
 *  - Keyboard: the four maps (btnmatrix layout), what each key does, shift and caps lock, and where
 *    the key preview goes.
 *  - Text and number entry buffers.
 *  - Minutes of day as text, and the "what changed" toast's bookkeeping.
 * A screen may include this header on its own (it needs nothing from LVGL).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- units ---- */

/* Tenths of mmol/L as displayed: (mgdl * 555 + 500) / 1000. */
int kit_mgdl_to_tenths(int mgdl);
/* "112" in mg/dL or "6.2" in mmol/L. */
void kit_fmt_glucose(int mgdl, bool mmol, char *buf, size_t n);
/* The stored value for an entry of `tenths` mmol/L: the mg/dL value nearest the entry's centre
 * among those inside [min, max] that display as `tenths`. False when none does (out of range). */
bool kit_tenths_to_mgdl(int tenths, int32_t min, int32_t max, int32_t *out);

/* ---- stepper ---- */

/* One step of `dir` (+1 or -1) on the grid min, min + step, ...; the result stays inside
 * [min, max] and never wraps. A value off the grid moves to the neighbouring grid point. */
int32_t kit_step(int32_t v, int dir, int32_t min, int32_t max, int32_t step);

#define KIT_REPEAT_DELAY_MS  500   /* held this long before the first repeat */
#define KIT_REPEAT_PERIOD_MS 200   /* then five steps a second */

typedef struct {
    bool     down;
    bool     repeat;               /* time steppers repeat on hold; others never do */
    uint32_t t0;
    uint32_t emitted;              /* repeat steps already handed out for this press */
} kit_repeat_t;

void kit_repeat_press(kit_repeat_t *r, bool repeat, uint32_t now);
/* Steps due since the last call (0 while the delay runs, or for a non-repeating stepper). */
int kit_repeat_tick(kit_repeat_t *r, uint32_t now);
/* Steps for the release: 1 for a press that produced no repeat step yet, else 0. */
int kit_repeat_release(kit_repeat_t *r, uint32_t now);
/* Press lost (finger slid off, a scroll took over): nothing more. */
void kit_repeat_lost(kit_repeat_t *r);

/* ---- accelerating hold (the large stepper and the stepper rows) ---- */

#define KIT_ACCEL_DELAY_MS  500    /* held this long before the first repeat */
#define KIT_ACCEL_PERIOD_MS 150    /* then a repeat every 150 ms */
#define KIT_ACCEL_FAST_MS   1500   /* repeats due from this hold time on use the fast step */

/* The repeats due after a hold of held_ms, as a function of time alone: at 500, 650, 800, ... ms; the ones
 * before KIT_ACCEL_FAST_MS go to *slow, the rest to *fast. */
void kit_accel_counts(uint32_t held_ms, uint32_t *slow, uint32_t *fast);

typedef struct {
    bool     down;
    uint32_t t0;
    uint32_t slow, fast;           /* repeats already handed out for this press */
} kit_accel_t;

void kit_accel_press(kit_accel_t *a, uint32_t now);
/* Repeats due since the last call: returns the slow ones and puts the fast ones in *fast. */
uint32_t kit_accel_tick(kit_accel_t *a, uint32_t now, uint32_t *fast);
/* The release: 1 (a tap, one step) when the press produced no repeat, else 0. */
int kit_accel_release(kit_accel_t *a);
/* Press lost, or a refused step ended the hold: nothing more for this press. */
void kit_accel_lost(kit_accel_t *a);

/* ---- the large stepper's draft ---- */

#define KIT_GLU_STEP 1             /* a tap: 1 mg/dL, or one tenth of mmol/L */
#define KIT_GLU_FAST 5             /* a fast repeat: 5 mg/dL, or 0.5 mmol/L */

typedef struct {
    int32_t cursor;
    bool    refused;               /* the cursor was at the bound in this direction: nothing moved */
    bool    at_max;                /* which bound refused it */
} kit_stepped_t;

/* One step from cursor in dir (+1 or -1). A tap moves `step`; a fast step goes to the next multiple of
 * step_fast in that direction (83 + 5 is 85). Without wrap the result stops at a bound, and a step from a
 * bound outward is refused; with wrap a step past one bound continues from the other. */
kit_stepped_t kit_stepper_step(int32_t cursor, int dir, bool fast, int32_t step, int32_t step_fast, int32_t lo,
                               int32_t hi, bool wrap);

/* Glucose drafts. The cursor is the value in mg/dL, or in mmol/L the displayed tenth. */
int32_t kit_glucose_cursor(int32_t mgdl, bool mmol);
/* The cursor bounds for stored bounds [min, max] (each end displays as its bound, so both are reachable). */
void kit_glucose_bounds(int32_t min, int32_t max, bool mmol, int32_t *lo, int32_t *hi);
/* The value to store for a cursor. In mmol/L a cursor back on the tenth the editor started at stores the
 * start value exactly (80 mg/dL shows 4.4: plus then minus stores 80, not 79); any other tenth stores the
 * mg/dL nearest its centre inside [min, max]. */
int32_t kit_glucose_store(int32_t cursor, bool mmol, int32_t start, int32_t min, int32_t max);
/* Save is offered only when the value to store differs from the one the editor started with. */
bool kit_draft_dirty(int32_t store, int32_t start);

/* ---- the inline stepper row: a held key repeats, and the row writes once after the last press ---- */

#define KIT_ROW_FAST_MUL  5     /* the fast step is five steps, snapped to their multiples */
#define KIT_ROW_SETTLE_MS 800   /* the write (and its one toast) comes this long after the last press */
/* One step of a row's draft: kit_step(), or fast the next multiple of KIT_ROW_FAST_MUL steps in dir, clamped
 * to [min, max]. At a bound the value comes back unchanged. */
int32_t kit_row_hold_step(int32_t v, int dir, bool fast, int32_t min, int32_t max, int32_t step);

/* ---- text ---- */

/* Copies src into dst (size n). A text that does not fit is cut on a UTF-8 character boundary and ends
 * in "..." (no dots when n < 4). */
void kit_text_cut(char *dst, size_t n, const char *src);

/* ---- hold-to-confirm: the card appears on release, never under a finger that is still down ---- */

#define KIT_HOLD_FILL_MS 2000      /* KIT_HOLD_CONFIRM */
#define KIT_HOLD_ARM_MS  400       /* the card's destructive button ignores taps this long */

typedef enum {
    KIT_HS_IDLE = 0,
    KIT_HS_FILLING,                /* finger down, fill running */
    KIT_HS_FULL,                   /* fill complete, finger still down: nothing raised yet */
    KIT_HS_CARD,                   /* released after a full fill: the confirmation card is up */
} kit_hold_state_t;

typedef struct {
    uint8_t  state;                /* kit_hold_state_t */
    uint32_t hold_ms;
    uint32_t t_press;
    uint32_t t_card;
} kit_hold_sm_t;

void kit_hold_init(kit_hold_sm_t *h, uint32_t hold_ms);
void kit_hold_press(kit_hold_sm_t *h, uint32_t now);
/* Fill in permille (0-1000); moves FILLING to FULL once hold_ms has passed. */
uint16_t kit_hold_fill(kit_hold_sm_t *h, uint32_t now);
/* True when the card must be raised now: the fill completed before this release. A short
 * release goes back to IDLE. */
bool kit_hold_release(kit_hold_sm_t *h, uint32_t now);
/* PRESS_LOST abandons a hold that has not raised its card. */
void kit_hold_lost(kit_hold_sm_t *h);
/* A tap on the card's destructive button: true (confirmed, back to IDLE) only once the arm window
 * has passed; earlier taps are ignored and the card stays. */
bool kit_hold_confirm_tap(kit_hold_sm_t *h, uint32_t now);
/* The card was closed without confirming. */
void kit_hold_cancel(kit_hold_sm_t *h);

/* ---- keyboard ---- */

/* The Font Awesome glyphs LVGL names LV_SYMBOL_BACKSPACE and LV_SYMBOL_OK (same bytes). */
#define KIT_SYM_BACKSPACE "\xEF\x95\x9A"
#define KIT_SYM_OK        "\xEF\x80\x8C"

enum { KIT_KB_LOWER = 0, KIT_KB_UPPER, KIT_KB_SYM1, KIT_KB_SYM2, KIT_KB_MAPS };

/* btnmatrix maps: "\n" ends a row, "" ends the map. Four rows each: lower case, upper case (shown
 * while shift is on, see kit_kb_apply), symbols, more symbols. */
extern const char *const *const kit_kb_map[KIT_KB_MAPS];
/* Keys in a map, row breaks and the terminator excluded. */
size_t kit_kb_key_count(int map);

typedef enum { KIT_KEY_NONE = 0, KIT_KEY_CHAR, KIT_KEY_BACKSPACE, KIT_KEY_OK, KIT_KEY_MODE } kit_key_kind_t;
typedef struct {
    uint8_t kind;                  /* kit_key_kind_t */
    char    ch;                    /* KIT_KEY_CHAR */
    uint8_t map;                   /* KIT_KEY_MODE: the map it switches to */
} kit_key_t;

kit_key_t kit_kb_key(const char *txt);

/* ---- shift and caps lock ---- */

#define KIT_SHIFT_DOUBLE_MS 400    /* a second shift tap this soon after the first (inclusive) locks */

enum { KIT_SHIFT_OFF = 0, KIT_SHIFT_ONCE, KIT_SHIFT_LOCK };

/* The map shown and the shift state. On a letter map the shift state picks the map: OFF lower, ONCE and
 * LOCK upper. ONCE drops back to OFF after one letter; a backspace, a space, "." or a trip through the
 * symbol maps leaves it pending. */
typedef struct {
    uint8_t  map;                  /* KIT_KB_* shown */
    uint8_t  shift;                /* KIT_SHIFT_* */
    bool     armed;                /* the last key was the shift tap that turned ONCE on */
    uint32_t t_arm;                /* when (ms) */
} kit_kb_state_t;

/* Lower map, shift off. */
void kit_kb_init(kit_kb_state_t *s);
/* Shows `map` directly (the gallery): the upper map as a one-shot, any other with shift off. */
void kit_kb_show(kit_kb_state_t *s, int map);
/* A key fired at now (ms). The shift key is the mode key between the letter maps (ABC on lower, abc on
 * upper): OFF to ONCE; ONCE to LOCK when it comes within KIT_SHIFT_DOUBLE_MS of the tap that turned ONCE
 * on, else to OFF; LOCK to OFF. "abc" on a symbol map is not a shift tap: it returns to the letter map the
 * shift state picks. Every key but that first shift tap ends the double-tap window. True when the map
 * shown changed. */
bool kit_kb_apply(kit_kb_state_t *s, kit_key_t key, uint32_t now);
/* The index (row breaks excluded) of the shift key on a letter map; -1 on a symbol map. */
int kit_kb_shift_key(int map);
/* True for the keys that show a preview while pressed: characters other than space. */
bool kit_kb_previews(kit_key_t key);

/* ---- the key preview ---- */

#define KIT_BUBBLE_W   56
#define KIT_BUBBLE_H   64
#define KIT_BUBBLE_GAP 4           /* between the preview and the key */

/* Top-left of the preview for a key at [x1, x2] x [y1, y2] inside an area w x h (same coordinates):
 * centred over the key with its bottom KIT_BUBBLE_GAP above the key's top, moved in from a side edge; a
 * key too near the top gets it below instead, and it never leaves the area. */
void kit_bubble_place(int x1, int y1, int x2, int y2, int w, int h, int *x, int *y);

/* ---- text entry (the keyboard's buffer) ---- */

#define KIT_TEXT_MAX 127           /* URL, the longest D.4 limit */

typedef struct {
    char     buf[KIT_TEXT_MAX + 1];
    uint16_t len, cur, max;
} kit_text_t;

void kit_text_init(kit_text_t *t, const char *initial, uint16_t max);
bool kit_text_insert(kit_text_t *t, char c);   /* at the cursor; false when full or not printable ASCII */
bool kit_text_backspace(kit_text_t *t);        /* the character before the cursor */
void kit_text_left(kit_text_t *t);
void kit_text_right(kit_text_t *t);
void kit_text_wipe(kit_text_t *t);             /* every byte zeroed */

/* ---- number entry (the keypad's buffer) ---- */

typedef struct {
    char    buf[8];
    uint8_t len;
    bool    mmol;                  /* glucose in mmol/L: one decimal allowed */
    bool    glucose;
    bool    fresh;                 /* still showing the initial value: the first key replaces it */
    uint8_t max_int;               /* integer digits allowed; 0: 3 in mg/dL, 2 in mmol/L, 6 otherwise */
} kit_num_t;

/* initial: mg/dL when glucose, else the plain value (>= 0). */
void kit_num_init(kit_num_t *b, bool glucose, bool mmol, int32_t initial);
/* '0'-'9', '.', or '\b'. False when the key is refused (too long, a second '.', '.' in mg/dL). */
bool kit_num_key(kit_num_t *b, char key);
/* The stored value (mg/dL for glucose) if the entry parses and lies in [min, max]. */
bool kit_num_value(const kit_num_t *b, int32_t min, int32_t max, int32_t *out);
/* Starts the buffer from the text an editor shows ("4.4", "80", "25"), fresh, with max_int integer digits. */
void kit_num_init_text(kit_num_t *b, bool glucose, bool mmol, const char *text, uint8_t max_int);

/* ---- a typed value for a stepper (the keypad over the large stepper or a row's value) ---- */

typedef enum {
    KIT_TYPED_OK = 0,
    KIT_TYPED_EMPTY,     /* nothing, or a lone "." */
    KIT_TYPED_BAD,       /* not a value the keypad can mean: two decimals, a "." outside mmol/L, too many digits */
    KIT_TYPED_BELOW,     /* under the lowest allowed */
    KIT_TYPED_ABOVE,     /* over the highest allowed */
    KIT_TYPED_OFF_STEP,  /* between two steps (minutes in steps of 5) */
} kit_typed_t;

/* The keypad's text as an editor cursor: mg/dL or a plain value, or in mmol/L the tenth ("4." is 4.0, at most
 * one decimal). Leading zeros do not count as digits ("007" is 7). max_int: integer digits allowed (0: 3 for
 * glucose in mg/dL, 2 in mmol/L, 6 otherwise). */
kit_typed_t kit_typed_parse(const char *text, bool glucose, bool mmol, uint8_t max_int, int32_t *cursor);
/* A parsed cursor against [lo, hi] (cursor units) and, when step > 1, the grid of step counted from origin. Never
 * clamps: the caller shows why and keeps the keypad open. */
kit_typed_t kit_typed_check(int32_t cursor, int32_t lo, int32_t hi, int32_t step, int32_t origin);
/* What the keypad says for a refusal: the range line, the screen's reason at the bound, or "Use steps of N." */
typedef enum { KIT_SAY_RANGE = 0, KIT_SAY_BOUND, KIT_SAY_STEP } kit_say_t;
kit_say_t kit_typed_say(kit_typed_t t);
/* Integer digits a value up to max needs (60: 2, 1435: 4). */
uint8_t kit_int_digits(int32_t max);

/* ---- minutes of day ---- */

/* "22:05" with h24, else "10:05 PM"; mins is taken modulo a day, negatives as 0. */
void kit_fmt_minutes(int32_t mins, bool h24, char *buf, size_t n);

/* ---- the "what changed" toast (SET-2) ---- */

#define KIT_CHANGE_WAIT_MS 2000    /* a change the service has not applied by then gets no toast */

/* One change made on a settings row, waiting for the service to apply it. undo_v is the value
 * before the first of a burst of changes to the same setting, so Undo goes all the way back. */
typedef struct {
    bool     active;
    uint16_t id;
    int32_t  undo_v;
    uint32_t seq0;                 /* the service's last-change seq before this change */
    uint32_t t0;
} kit_change_t;

enum {
    KIT_CH_NONE = 0,               /* nothing pending */
    KIT_CH_WAIT,                   /* not applied yet */
    KIT_CH_SHOW,                   /* applied: show "<name> changed to <value>" with Undo */
    KIT_CH_BACK,                   /* applied, and the value is the one Undo would restore: no toast */
    KIT_CH_FAILED,                 /* applied but not saved: "Could not save" */
    KIT_CH_DROP,                   /* never seen applied within KIT_CHANGE_WAIT_MS */
};

/* A setting was changed from `before`. same_burst: the toast or wait for this setting is still up,
 * so the Undo value stays the one from the start of the burst. */
void kit_change_begin(kit_change_t *c, uint16_t id, int32_t before, uint32_t seq0, uint32_t now, bool same_burst);
/* Against the service's last change (have is false when it has none). Ends the wait on any result
 * but KIT_CH_WAIT. */
int kit_change_check(kit_change_t *c, bool have, uint16_t id, int32_t new_v, uint32_t seq, bool saved, uint32_t now);
