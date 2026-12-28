/*
 * The settings UI kit (spec D.3, D.4): pages, rows bound to settings, editors, the keyboard and
 * the keypad. Every function here runs with the LVGL lock held (ui_lock()).
 *
 * A page is a screen with a 44 px header (a 48 x 44 Back target and the title) over a body that
 * scrolls by drag only. Pages are created on open and deleted on close; the home screen plus one
 * stack of at most three pages exists at a time, and one editor screen (keyboard, keypad, choice
 * list, time picker) may sit above them. Rows redraw from the settings cache on a 250 ms kit timer
 * that runs only while a page is open. A change made on a kit_row_setting*() row, off a wizard page,
 * raises a "<title> changed to <value>." toast with Undo once the service has applied it.
 *
 * A page whose screen is deleted outside the kit (ui_show_home(), which the alarm takeover calls
 * once an alarm is acted on) is closed with the rest of the stack on the next timer pass, and its on_back runs then.
 * on_back of a page closed by kit_close_all(), an idle return or such a deletion cannot open a
 * new page (kit_page_open() returns NULL). Free a screen's own state on LV_EVENT_DELETE.
 *
 * Every screen builds on this file, so a change here is made on purpose.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_settings.h"
#include "lvgl.h"

typedef void (*kit_open_fn)(void *ctx);
/* Writes a row's current value line into out (always NUL-terminated). */
typedef void (*kit_value_fn)(char *out, size_t n, void *ctx);

typedef enum {
    KIT_HOLD_NONE = 0,   /* a tap runs the action */
    KIT_HOLD_CONFIRM,    /* 2 s fill, the confirmation card on release, PRESS_LOST abandons */
    KIT_HOLD_FIRE,       /* 2 s fill that acts the moment it completes, the finger still down: no release, no
                            card; a release before 2 s empties it. kit_hold_card() (kit_widgets.h) uses it; rows
                            take only NONE or CONFIRM */
} kit_hold_t;

typedef struct {
    bool        wizard;    /* Next and Skip in place of Back */
    kit_open_fn on_back;   /* Back closed the page; may be NULL */
    kit_open_fn on_next;   /* wizard only */
    kit_open_fn on_skip;   /* wizard only */
    void       *ctx;
    /* Asked before Back closes the page; false keeps the page open (the page asks the user first and closes
     * itself with kit_page_close()). May be NULL. Idle return and kit_close_all() do not ask. */
    bool      (*back_guard)(void *ctx);
    /* An action at the right end of the header: a 48 x 44 target showing header_icon (an LV_SYMBOL_* glyph) in
     * grey, white while pressed; a tap calls header_fn(header_ctx). NULL: none. Not drawn on a wizard page,
     * whose right end holds Next and Skip. */
    const char *header_icon;
    kit_open_fn header_fn;
    void       *header_ctx;
    /* The body is a plain container the page lays out itself: no scrolling, no flex column, no padding. */
    bool        no_scroll;
    /* Idle return after this long without a touch; 0: the kit's 60 s. */
    uint32_t    idle_ms;
} kit_page_opts_t;

typedef struct {
    const char *title;
    const char *initial;   /* may be NULL */
    uint16_t    max_len;   /* excluding the NUL */
    bool        secret;    /* hidden, an eye toggle that resets to hidden on every open */
    void      (*on_ok)(const char *text, void *ctx);   /* text is wiped after this returns */
    void      (*on_cancel)(void *ctx);
    void       *ctx;
    uint16_t    min_len;   /* OK is refused below this length (0: no minimum); the page says so */
} kit_text_req_t;

/* Slider drag preview: called with dragging=true on every change during the drag and once with
 * dragging=false when it ends (released or abandoned), before any commit. */
typedef void (*kit_preview_fn)(int32_t value, bool dragging, void *ctx);

typedef enum {
    KIT_EDIT_AUTO = 0,    /* from the descriptor: bool toggle, enum choice list, glucose keypad,
                             minutes time picker, string keyboard, other ints a stepper */
    KIT_EDIT_STEPPER,
    KIT_EDIT_SLIDER,      /* commits once on release */
    KIT_EDIT_KEYPAD,
} kit_edit_t;

/* What a descriptor cannot say. Every field may be left zero. */
typedef struct {
    const char *const *labels;   /* enum: the name of each value, min first (the kit names the
                                    Wave 1 enums itself when this is NULL) */
    uint8_t            n_labels;
    const char        *unit;     /* after a plain integer, e.g. " min" or "%" */
    uint8_t            edit;     /* kit_edit_t */
    uint16_t           hold_ms;  /* > 0: a bool row changes only after a hold this long, on release */
    kit_preview_fn     preview;  /* KIT_EDIT_SLIDER */
    void              *ctx;      /* for preview */
    bool               no_keypad; /* KIT_EDIT_STEPPER: tapping the row does not open the keypad (default: it does) */
} kit_row_opts_t;

lv_obj_t *kit_page_open(const char *title, const kit_page_opts_t *o);   /* returns the body */
/* Closes the top page as Back would, without calling its on_back. */
void kit_page_close(void);
lv_obj_t *kit_row_setting(lv_obj_t *body, const char *title, cygm_setting_id_t id);   /* kit_row_setting_ex(.., NULL) */
lv_obj_t *kit_row_setting_ex(lv_obj_t *body, const char *title, cygm_setting_id_t id, const kit_row_opts_t *o);
lv_obj_t *kit_row_nav(lv_obj_t *body, const char *title, kit_value_fn value, kit_open_fn open, void *ctx);
lv_obj_t *kit_row_action(lv_obj_t *body, const char *title, kit_open_fn fn, void *ctx, kit_hold_t hold);
/* As kit_row_action(); card_body (copied, may be NULL) is the confirmation card's text for
 * KIT_HOLD_CONFIRM, in place of "Tap <title> to go ahead, or Cancel." */
lv_obj_t *kit_row_action_ex(lv_obj_t *body, const char *title, kit_open_fn fn, void *ctx, kit_hold_t hold,
                            const char *card_body);
lv_obj_t *kit_row_info(lv_obj_t *body, const char *title, kit_value_fn value);   /* value gets ctx NULL */
/* Makes target a hold-to-confirm control with the kit's rules: a hold of hold_ms (0: 2 s) then a
 * release calls done(ctx); a shorter release calls too_short(ctx) (may be NULL); PRESS_LOST or a
 * scroll of the page abandons. fill (may be NULL), a child of target, widens with the hold. The
 * target becomes clickable and loses its press lock; everything is freed on its LV_EVENT_DELETE. */
void kit_hold_attach(lv_obj_t *target, lv_obj_t *fill, uint32_t hold_ms, kit_open_fn done, kit_open_fn too_short,
                     void *ctx);
void kit_keyboard_open(const kit_text_req_t *r);   /* full screen; secret, max_len, initial, on_ok, on_cancel */
void kit_toast(const char *text, kit_open_fn undo, void *ctx);
void kit_info_card(const char *title, const char *body);
/* W16 NIGHT (kit_bright.c): the brightness card over the home screen: the day brightness slider
 * (previewed while dragged, display.brightness on release) and the Night mode switch (display.night). */
void kit_brightness_card(void);
void kit_close_all(void);                           /* idle return and alarm pre-emption */
