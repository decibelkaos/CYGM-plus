/*
 * Wave 2 kit widgets (docs/development/ALARM_SETTINGS_PLAN.md). The contract the alarm screens and the
 * settings root are written against; the KIT track implements it in kit_tiles.c, kit_stepper.c and
 * kit_chips.c and may add to it (additive changes only, announced to the screens that use it). Every function
 * runs with the LVGL lock held, like ui_kit.h. Widgets obey the kit rules: no animation, targets of 48 px
 * or more, contrast 4.5:1, everything freed on LV_EVENT_DELETE, nothing taller than the body without
 * scrolling by drag.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ui_kit.h"

/* ---- tiles ----------------------------------------------------------------------------------- */

typedef enum {
    KIT_TILE_NORMAL = 0,
    KIT_TILE_ATTENTION,   /* the status names a state in which something will not happen (an alarm is off or
                             silent); drawn with the kit's attention colour AND a leading word, never colour alone */
} kit_tile_tone_t;

/* Writes the tile's status line (14 px, one line, cut with dots at the tile width) and returns its tone.
 * Called on the kit's 250 ms redraw like a row's value. */
typedef kit_tile_tone_t (*kit_tile_status_fn)(char *out, size_t n, void *ctx);

/* A tile in a two-column grid inside `body` (the body of an open page): the title above the status, the
 * whole tile one target. Tiles are laid out in the order added, left to right, two to a row, 6 px apart; with
 * eight tiles or fewer the tile height is chosen so that all of them fit the body without scrolling
 * (rows = ceil(n / 2), at least 56 px high; the grid is laid out again when a tile is added). A tap calls
 * open(ctx). The first call on a body starts the grid. */
lv_obj_t *kit_tile(lv_obj_t *body, const char *title, kit_tile_status_fn status, kit_open_fn open, void *ctx);

/* ---- the large stepper editor ---------------------------------------------------------------- */

#define KIT_NO_DEFAULT INT32_MIN

typedef struct {
    const char *title;        /* the page title, and the name in the "<title> set to <value>." toast */
    int32_t     value;        /* the stored value to start from */
    int32_t     def;          /* the Default key's value, or KIT_NO_DEFAULT: no Default key */
    bool        glucose;      /* value is mg/dL; display, step and bounds follow the units setting. In mmol/L a tap
                                 moves 0.1 and a fast repeat 0.5; the cursor is the displayed tenth, and a draft
                                 whose displayed value equals the one it started at stores exactly the starting
                                 mg/dL (80 shows 4.4: plus then minus saves 80, not 79) */
    bool        wrap;         /* clock minutes: stepping past max returns to min and past min to max */
    int32_t     step;         /* a tap, in value units (ignored when glucose) */
    int32_t     step_fast;    /* a repeat after about 1.5 s of hold (ignored when glucose: 5 mg/dL / 0.5 mmol/L) */
    int32_t     min, max;     /* fixed bounds, used when min_of / max_of are NULL */
    int32_t   (*min_of)(void *ctx);   /* bounds asked again on every press (they depend on neighbours); may be NULL */
    int32_t   (*max_of)(void *ctx);
    const char *unit;         /* after the number when !glucose and format is NULL, e.g. " min" */
    void      (*format)(int32_t v, char *out, size_t n, void *ctx);      /* the value line; NULL: the default */
    void      (*sentence)(int32_t v, char *out, size_t n, void *ctx);    /* live line under the bar; may be NULL */
    /* Written when a press is refused at a bound, shown in place of the sentence until the next change:
     * "Highest allowed: 170, because High is 180". May be NULL (a plain "Highest/Lowest allowed: <v>"). */
    void      (*refused)(int32_t v, bool at_max, char *out, size_t n, void *ctx);
    /* Called with the draft on every change and once at open; the screen moves its range bar here. `bar` is a
     * 32 px high container the editor reserves under the value row (it is NULL when has_bar is false). */
    bool        has_bar;
    void      (*on_draft)(int32_t v, lv_obj_t *bar, void *ctx);
    /* Below the Default and Save keys, in the same scrolling body: chips, nav rows, a Test row. May be NULL. */
    void      (*build_extras)(lv_obj_t *body, void *ctx);
    /* The header's on/off switch, or none, with "On" / "Off" beside it. Switching applies at once (the screen's
     * callback asks the engine) and raises its own toast, text only (kit_toast(text, NULL, ...)): an Undo there
     * would lie over the + key. Turning off goes through kit_choice_card_ex(..., no_primary) first. */
    bool        has_switch;
    bool      (*switch_get)(void *ctx);
    void      (*switch_set)(bool on, void *ctx);
    const char *fixed_state;  /* the header word when there is no switch ("Always on"); NULL otherwise */
    /* Save was tapped with a changed draft: store it. Returns true when the write was accepted; the editor then
     * closes and the kit says "<title> set to <value>." on the page below, text only. With `setting` set, that
     * toast waits until the setting is seen applied (the settings service's last change, as a row's toast does)
     * and says "Could not save <title>." if it was not saved. */
    bool      (*on_save)(int32_t v, void *ctx);
    void      (*on_undo)(void *ctx);   /* no longer called: the Save toast has no Undo */
    void       *ctx;
    /* The setting on_save writes (for a group, the last id in it), watched for the Save toast; 0: say it at once. */
    cygm_setting_id_t setting;
    /* The value is a field: tapping it opens the keypad, and a typed value (inside the current bounds, on the step
     * grid) becomes the draft. Off for clock times (wrap) and when this is set. */
    bool        no_keypad;
} kit_stepper_req_t;

/* Opens the editor as a page (it counts toward the three-page limit); returns the page body, or NULL when the
 * page limit refuses it. Back with a changed draft asks "Save changes?" through kit_choice_card() with the
 * buttons "Save" and "Discard"; Back with no change closes at once.
 * With three pages already open the editor is hosted in the editor slot above the stack instead (the screen
 * the keyboard, keypad, choice list and time picker use), with the same layout, Back question and toast on the
 * page below; it returns NULL only when another editor holds that slot. */
lv_obj_t *kit_stepper_open(const kit_stepper_req_t *r);

/* ---- chips ----------------------------------------------------------------------------------- */

/* A row with the title above a line of single-select chips (each at least 48 px high and 64 px wide; up to six
 * share one line, more wrap). Picking a chip calls on_pick(index, ctx); the screen applies the change, raises its
 * toast and returns true when the value was stored. Only then does the kit highlight the tapped chip; on false the
 * previous highlight stays (the screen may still call kit_chips_select() later to follow the settings cache).
 * on_pick NULL highlights at once. selected < 0: no chip is highlighted (the value is none of the presets). */
lv_obj_t *kit_row_chips(lv_obj_t *body, const char *title, const char *const *labels, uint8_t n, int8_t selected,
                        bool (*on_pick)(uint8_t index, void *ctx), void *ctx);
void kit_chips_select(lv_obj_t *row, int8_t selected);

/* ---- a note line ----------------------------------------------------------------------------- */

/* A permanent explanatory line in `body`: 14 px, muted, full width, wrapping to at most two lines (cut with dots
 * after the second), no taps. Placed before the first kit_tile() of a body, its height is taken off the grid: eight
 * tiles still fit under a one-line note (rows 56 px); under a two-line note they cannot and the body scrolls. */
lv_obj_t *kit_note(lv_obj_t *body, const char *text);

/* ---- a two-button card named by outcome ------------------------------------------------------ */

/* The kit's card with two buttons: `yes` on the right in the accent colour, `no` on the left. No button is
 * pre-selected by a hold or a timer; a tap outside does nothing; Back counts as `no`. on_yes / on_no may be NULL. */
void kit_choice_card(const char *title, const char *body, const char *yes, const char *no, kit_open_fn on_yes,
                     kit_open_fn on_no, void *ctx);
/* The same card; no_primary gives the accent style to `no` (left) and the plain style to `yes` (right), for a
 * question whose safe answer is `no` ("Turn off Low?": Keep on). Positions and Back = `no` do not change. */
void kit_choice_card_ex(const char *title, const char *body, const char *yes, const char *no, kit_open_fn on_yes,
                        kit_open_fn on_no, void *ctx, bool no_primary);

/* ---- a card whose one action is a hold that fires (W9) --------------------------------------- */

typedef struct {
    const char *title;
    const char *line;           /* white, under the title */
    const char *note;           /* grey, 14 px, under the line; may be NULL */
    const char *button;         /* the red button's text */
    const char *fired_button;   /* the button's text once the hold has fired; NULL keeps it */
    const char *fired_line;     /* the line's text once the hold has fired; NULL keeps it */
    kit_open_fn fn;             /* runs once, the moment the hold completes */
    void       *ctx;
} kit_hold_card_t;

/* A modal card 440 px wide: the title with a 96 x 48 Cancel target beside it (Cancel closes the card), the line
 * and the note at 20 px (the note in the warning yellow: it is what the user must not miss), and a red button
 * the card's width and 64 px tall. The button is a KIT_HOLD_FIRE hold: while the finger
 * stays down it fills in the button red over a darker red track for KIT_HOLD_FILL_MS, and the moment the fill
 * completes the button and the line change to their fired texts and fn(ctx) runs, with no release and no second
 * tap. A release before that empties the fill. After it has fired the card stays up and fn never runs again. The
 * strings are kept by pointer, not copied: pass literals. Idle return and kit_close_all() close it like any card. */
void kit_hold_card(const kit_hold_card_t *c);
