/*
 * Shared between the kit's LVGL files. Not for screens: they use ui_kit.h. Every function here
 * runs with the LVGL lock held.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "kit_logic.h"
#include "ui_kit.h"
#include "ui_theme.h"

#define KIT_HEADER_H     44
#define KIT_BACK_W       48
#define KIT_HIT_EXT      4          /* header targets reach 4 px past their 44 px: 52 px of hit */
#define KIT_ROW_H        56
#define KIT_ROW_GAP      4
#define KIT_BODY_PAD     6
#define KIT_BODY_PAD_R   12         /* the scrollbar sits in this margin */
#define KIT_ROW_INSET    14         /* title and value from the row's left edge */
#define KIT_DEPTH        3
#define KIT_TICK_MS      250
#define KIT_IDLE_MS      60000
#define KIT_IDLE_KB_MS   120000
#define KIT_TOAST_MS     6000       /* a toast with Undo: time to reach it */
#define KIT_TOAST_TEXT_MS 3000      /* a text-only toast: it covers the top row, so it leaves sooner */
#define KIT_ALARM_ZONE   160        /* the bottom 160 px hold alarm actions: no toast reaches them */
#define KIT_TOAST_Y      52
#define KIT_TOAST_H      56

/* Editor screens sit above the page stack, one at a time. */
typedef enum { KIT_ED_NONE = 0, KIT_ED_KEYBOARD, KIT_ED_KEYPAD, KIT_ED_CHOICE, KIT_ED_TIME, KIT_ED_STEPPER } kit_editor_t;

typedef struct kit_page {
    uint32_t        magic;
    lv_obj_t       *scr, *header, *body, *title;
    kit_page_opts_t opts;
    uint8_t         editor;          /* kit_editor_t; KIT_ED_NONE for a stack page */
    bool            closing;         /* the kit is deleting it */
    bool            gallery;         /* opened by "kit gallery": its labels may be printed */
    void          (*on_delete)(struct kit_page *p);   /* editors: wipe and free their state */
    void           *state;
    bool            quiet_toasts;    /* toasts raised while it is in front carry no Undo (the large stepper) */
} kit_page_t;

/* A value source for rows: the settings service, or the gallery's demo values. */
typedef struct {
    bool           (*get)(cygm_setting_id_t id, int32_t *out);
    cygm_set_err_t (*set)(cygm_setting_id_t id, int32_t v);
    uint32_t       (*seq)(void);
    const cygm_setting_desc_t *(*desc)(cygm_setting_id_t id);
    /* The last applied change, as cygm_setting_last_change(); NULL: no "what changed" toast. */
    bool           (*last_change)(cygm_setting_change_t *out);
} kit_store_t;

extern const kit_store_t kit_store_settings;

/* ---- kit_page.c ---- */

/* Builds a page or editor screen with the header; the body scrolls when scroll is set. */
kit_page_t *kit_screen_new(const char *title, const kit_page_opts_t *o, uint8_t editor, bool scroll);
/* Shows an editor screen above the top page (closing any other editor first). */
void kit_editor_show(kit_page_t *ed);
/* Closes the open editor (Back: its on_back runs) and returns to the screen under it. */
void kit_editor_close(void);
/* Closes the open editor after it committed: no on_back. */
void kit_editor_done(void);
kit_page_t *kit_editor_active(void);
kit_page_t *kit_top_page(void);
kit_page_t *kit_bottom_page(void);
int kit_depth(void);
/* Runs fn(arg) on the next LVGL timer pass, outside the event that asked for it. False when it could not
 * be queued (no memory): fn will not run, and the caller frees what it handed over. */
bool kit_defer(void (*fn)(void *), void *arg);
/* True while a pointer is still pressing `key` and LVGL is delivering its press (false once released, slid
 * off, or after lv_indev_wait_release(), which the alarm takeover calls). */
bool kit_key_held(lv_obj_t *key);
/* Note activity that did not come through an input device (an open, a console command). */
void kit_touch_activity(void);
/* Next kit timer pass refreshes every row of the top page. */
void kit_refresh_soon(void);
/* -1 follows the setting; 0 or 1 forces mg/dL or mmol/L (the gallery shows both). */
void kit_units_force(int mode);
bool kit_units_mmol(void);
bool kit_clock_24h(void);
/* Pressable look: button colour, edge, radius 8. No pressed style (no press highlight). */
void kit_style_button(lv_obj_t *o, uint32_t bg);
/* A plain clickable target with a centred label. */
lv_obj_t *kit_button(lv_obj_t *parent, const char *txt, const lv_font_t *font, uint32_t bg, uint32_t fg);
/* Clears the focus flags every LVGL widget sets (a focused object scrolls itself into view with an
 * animation and restyles). */
void kit_no_focus(lv_obj_t *o);
/* The confirmation card raised by a completed hold: Cancel, and `go` which ignores taps for
 * KIT_HOLD_ARM_MS. body NULL says "Tap <go> to go ahead, or Cancel." fn(ctx) runs on confirm. */
void kit_confirm_card(const char *title, const char *go, const char *body, kit_open_fn fn, void *ctx);
/* A widget redrawn on the kit timer like a row: fn(ctx, force) runs on every pass while o lives on
 * the top screen; the registration is freed with o. */
typedef void (*kit_refresh_fn)(void *ctx, bool force);
void kit_add_refresher(lv_obj_t *o, kit_refresh_fn fn, void *ctx);
/* Sets a LONG_DOT label's text when it differs from `shown`, the caller's copy of what was last set.
 * A cut label holds its dotted text, so comparing against lv_label_get_text() would rewrite (and
 * repaint) it on every pass. `shown` starts as "" for a label created with "". */
void kit_set_dot_text(lv_obj_t *label, char *shown, size_t n, const char *txt);
/* The kit's switch look (a 56 x 30 track, no animation); the caller handles taps. */
void kit_style_switch(lv_obj_t *sw);
/* A full-screen black backdrop on the active screen, held as the kit's one modal (the cards, the keypad over an
 * editor): idle return, kit_close_all and pre-emption delete it with the rest. *gen names it for
 * kit_modal_close_later(), which deletes it on the next timer pass if it is still the one up. */
lv_obj_t *kit_modal_open(uint32_t *gen);
void kit_modal_close_later(uint32_t gen);
/* Deletes the toast, the info card and the confirmation card if any is up. */
void kit_dismiss_overlays(void);
bool kit_overlay_up(void);

/* A toast tagged with the setting it reports (the "what changed" toast); kit_toast() is tag 0. */
void kit_toast_tagged(const char *text, kit_open_fn undo, void *ctx, uint16_t tag);
/* The tag of the toast on screen, 0 when none is up. */
uint16_t kit_toast_tag(void);
bool kit_toast_showing(void);
/* The screen in front: the editor in the slot, else the top page; NULL with no kit screen. */
kit_page_t *kit_front_page(void);

/* ---- kit_hold.c ---- */

typedef struct kit_holder kit_holder_t;
typedef void (*kit_hold_fill_fn)(uint16_t permille, void *ctx);
/* kit_hold_attach() with a hook told the fill (0-1000) on every step and 0 at the end. */
kit_holder_t *kit_hold_bind(lv_obj_t *target, lv_obj_t *fill, uint32_t hold_ms, kit_open_fn done,
                            kit_open_fn too_short, kit_hold_fill_fn on_fill, void *ctx);
/* kit_hold_bind() for either mode. KIT_HOLD_FIRE: done(ctx) runs from the fill step the moment the hold
 * reaches hold_ms with the finger still down, the fill then stays full, and that press's release and
 * PRESS_LOST do nothing; too_short(ctx) runs on a release before hold_ms. */
kit_holder_t *kit_hold_bind_mode(lv_obj_t *target, lv_obj_t *fill, uint32_t hold_ms, kit_hold_t mode, kit_open_fn done,
                                 kit_open_fn too_short, kit_hold_fill_fn on_fill, void *ctx);
/* Draws the fill at a fraction (the gallery's hold-in-progress page). */
void kit_holder_show(kit_holder_t *h, uint16_t permille);

/* ---- kit_rows.c ---- */

/* The row behind a row object, or NULL (used by the kit timer and "kit hits"). */
struct kit_row;
struct kit_row *kit_row_of(lv_obj_t *o);
/* Re-reads a row from its store if the store moved (or always when force is set). */
void kit_row_refresh(struct kit_row *r, bool force);
/* Rows bound to a store with its own descriptors (the gallery). */
lv_obj_t *kit_row_bound(lv_obj_t *body, const char *title, cygm_setting_id_t id, const kit_store_t *store,
                        const kit_row_opts_t *o);
/* The choice list and time picker editors, committing to a store. */
void kit_choice_open(const char *title, cygm_setting_id_t id, const kit_store_t *store, const char *const *labels,
                     uint8_t n);
void kit_time_open(const char *title, cygm_setting_id_t id, const kit_store_t *store);
/* Writes v to store for a row or an editor. For the settings service, off a wizard page and for
 * a setting that is neither read-only nor text, it also arms the "what changed" toast; before
 * is the value shown until now, o the labels and unit for the toast's value. */
cygm_set_err_t kit_commit(cygm_setting_id_t id, const kit_store_t *store, int32_t v, int32_t before,
                          const char *title, const kit_row_opts_t *o);
/* Kit timer: shows the toast once the service has applied the change. */
void kit_change_poll(void);
/* Frees the change toast's state when the kit has no page left (it is allocated again on the next change). */
void kit_change_forget(void);
/* Gallery: draws a hold row's fill at a fixed fraction, for a screenshot of a hold in progress. */
void kit_row_debug_fill(lv_obj_t *row, uint16_t permille);

/* ---- kit_keys.c ---- */

/* A keypad for a row: unit-aware number entry with the range shown, committing to store. */
typedef struct {
    const char *title;
    int32_t     min, max, initial;   /* mg/dL when glucose is set */
    bool        glucose;             /* shown and typed in the user's unit, stored as mg/dL */
} kit_num_req_t;
void kit_keypad_open_store(const kit_num_req_t *r, cygm_setting_id_t id, const kit_store_t *store);
/* The same keypad as a modal over the screen in front, for a value an editor holds (the large stepper's draft, a
 * stepper row): no screen of its own, so it opens from the editor slot too and never needs a fourth screen. OK
 * calls ok(text): true accepts and closes; false keeps the keypad open with msg in red. Cancel changes nothing. */
typedef struct {
    const char *title;
    const char *initial;      /* the value as the editor shows it; the first key replaces it */
    const char *unit;         /* after the typed number ("mg/dL", "min"), "" for none */
    const char *range;        /* "From 65 to 170 mg/dL" */
    bool        glucose, mmol;
    uint8_t     max_int;      /* integer digits the range needs */
    bool      (*ok)(const char *text, char *msg, size_t n, void *ctx);
    void      (*cancel)(void *ctx);   /* the Cancel key only (not a close by idle return or pre-emption); may be NULL */
    void       *ctx;
} kit_numpad_req_t;
bool kit_numpad_open(const kit_numpad_req_t *r);
/* Console hooks into the open keyboard: its btnmatrix and the map shown (-1 when closed). */
lv_obj_t *kit_keyboard_matrix(void);
int kit_keyboard_map(void);
/* The open keyboard's shift state (KIT_SHIFT_*, -1 when closed) and its key preview (NULL when closed; hidden
 * while no character key is held). */
int kit_keyboard_shift(void);
lv_obj_t *kit_keyboard_bubble(void);
/* Gallery: shows map `map` on the open keyboard, with the secret shown or hidden. */
void kit_keyboard_debug(int map, bool shown);
/* Gallery: feeds keys ('0'-'9', '.', 'b' for backspace) to the open keypad, then OK if asked. */
void kit_keypad_debug(const char *keys, bool press_ok);

/* ---- kit_gallery.c ---- */

bool kit_gallery_open(int n);
/* The gallery's own store when id is one of its demo values, else NULL (no gallery control writes a real
 * setting). */
const kit_store_t *kit_gallery_store_of(cygm_setting_id_t id);
/* Simulator: the gallery store applies its next writes without saving them (saved = false). */
void kit_gallery_fail_saves(bool on);
/* Demo ids in that store: the large stepper's Low, and a row in its extras. */
extern const cygm_setting_id_t kit_gallery_w2_low, kit_gallery_w2_extra;
/* kit_gallery_w2.c: pages 20-26 (the Wave 2 widgets) and their demo values. */
bool kit_gallery_w2(int n);
bool kit_gallery_w2_reset(void);
/* True while the stack was opened by the gallery: only then may "kit hits" print label text, since
 * a real page's labels can hold a network or place name (D.0 rule 9). */
bool kit_gallery_up(void);
int kit_gallery_pages(void);
/* "kit type" hands the gallery keyboard the text it expects, so on OK it can print match=1/0. */
void kit_gallery_expect(const char *text);

/* ---- kit_stepper.c ---- */

/* Kit timer: confirms a large stepper's Save once its setting is seen applied. */
void kit_stepper_poll(void);
/* True while a Save is waiting for its setting to apply. */
bool kit_stepper_confirm_pending(void);
/* Drops a pending confirmation (the kit has no page left to show it on). */
void kit_stepper_forget(void);

/* ---- kit_tap.c ---- */

/* Injected taps through a second pointer input device, so they take LVGL's real press path. */
bool kit_tap_queue(int16_t x, int16_t y, uint16_t press_ms);
/* A press that moves evenly from (x, y) to (x2, y2) over press_ms, then releases. */
bool kit_tap_drag(int16_t x, int16_t y, int16_t x2, int16_t y2, uint16_t press_ms);
/* Types text on the open keyboard by tapping keys, switching maps as needed. */
bool kit_tap_type(const char *text, bool ok);
int kit_tap_pending(void);
