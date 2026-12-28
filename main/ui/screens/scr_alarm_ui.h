/*
 * Shared between the alarm settings screens (track ALMUI): pages with their own state and timer, the
 * flow records, the change toasts, the switch and save helpers the editors share, the rows the editors
 * share (tone, volume, test), the tone picker overlay and the test-alarm tracker. Every function runs
 * with the LVGL lock held.
 *
 * The tone picker is an overlay on the editor's own screen: from the menu the editor is already the
 * kit's third page. It goes with that screen however it goes (Back, idle return, the alarm screen's
 * return home) and frees its state on LV_EVENT_DELETE.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_ops.h"
#include "kit_widgets.h"
#include "scr_alarm_logic.h"
#include "ui_kit.h"
#include "ui_screens.h"
#include "ui_theme.h"

#define ALMUI_TICK_MS 250

/* Reads every alarm setting from the cache into v; a read that misses keeps the field as it was. True
 * only when every read succeeded. */
bool almui_read(almui_vals_t *v);
/* The settings as last read in full: one snapshot that starts at the factory values and is refreshed
 * here, so a lock miss keeps the last good value and never falls back to a factory one. True when this
 * refresh read every setting. */
bool almui_fresh(almui_vals_t *v);

/* ---- the screens this track owns (for the console's label rule, D.0 rule 9) ---- */

/* Marks body's screen as an alarm settings screen until body is deleted. */
void almui_own(lv_obj_t *body);
/* True when scr is an alarm settings screen: only then may the console print its labels. */
bool almui_owns(const lv_obj_t *scr);

/* ---- pages ---- */

typedef struct almui_page almui_page_t;
typedef void (*almui_page_fn)(almui_page_t *p);

struct almui_page {
    lv_obj_t     *body;
    lv_timer_t   *timer;
    almui_page_fn tick;   /* every ALMUI_TICK_MS while the page exists */
    almui_page_fn gone;   /* the page is being deleted; the state is freed after this */
    almui_vals_t  vals;   /* the settings at the last full read */
    uint32_t      seq;
    bool          synced;
};

/* Opens a kit page with a zeroed state block of `size` bytes (it starts with almui_page_t),
 * allocated through LVGL's allocator and freed with the page. NULL when the kit refuses the page. */
almui_page_t *almui_page_open(const char *title, const kit_page_opts_t *o, size_t size, almui_page_fn tick,
                              almui_page_fn gone);
/* Re-reads the settings until one read succeeds in full after cygm_settings_seq() moved. True if it read. */
bool almui_page_sync(almui_page_t *p);
/* True while this page's screen is the active one. */
bool almui_page_active(const almui_page_t *p);

/* A card of wrapped text in a page body. Returns the label. */
lv_obj_t *almui_text_card(lv_obj_t *body, const lv_font_t *font, uint32_t rgb, const char *text);
/* A card with a white title line over grey wrapped text. */
void almui_info_card(lv_obj_t *body, const char *title, const char *text);
/* A small heading line between rows (pages and the tone picker's groups). */
void almui_heading(lv_obj_t *body, const char *text);
/* Runs fn(arg) on the next LVGL timer pass, outside the event that asked for it. */
void almui_defer(void (*fn)(void *), void *arg);

/* ---- flows ---- */

/* The caller's flow, kept outside the page so it outlives the screen (the kit runs on_back after
 * the page is deleted). on_exit runs at most once per keep. */
typedef struct {
    ui_flow_t flow;
    bool      set;
} almui_flow_t;

void almui_flow_keep(almui_flow_t *f, const ui_flow_t *flow);
void almui_flow_exit(almui_flow_t *f, int result);
/* Page options that end the flow: Back -> UI_FLOW_BACK, Next -> NEXT, Skip -> SKIP. */
kit_page_opts_t almui_flow_opts(almui_flow_t *f);

/* ---- changes: written at once, with a toast ---- */

/* Writes the group (up to ALMUI_CHANGE_MAX settings) as one change. True when the service accepted it; the
 * toast "<text>" (the kit's "<title> changed to <value>." pattern, text only) follows once the service reports
 * the group's last setting applied, or "Could not save that change." if it was not saved. A setting whose read
 * misses counts as different, so the write is never skipped on a guess. False (and the same toast at once)
 * when the service refuses. */
#define ALMUI_CHANGE_MAX ALMUI_ALL_ON_MAX
bool almui_change(const char *text, const cygm_setting_id_t *ids, const int32_t *vals, size_t n);

/* An editor's Save: writes one value. The kit's Save toast waits for it (kit_stepper_req_t.setting). */
bool almui_save(cygm_setting_id_t id, int32_t v);

/* The on/off switch of an alarm, for a stepper header. Turning on applies at once; turning off asks first
 * with off_text (when it is NULL the switch turns off at once). A tier with sound and screen both off reads
 * Off, and turning it on also turns its sound and screen on. */
typedef struct almui_switch {
    const char       *name;
    almui_tier_t      tier;            /* ALMUI_T_COUNT when the alarm is not a tier */
    cygm_setting_id_t on;
    void            (*off_text)(const struct almui_switch *s, char *buf, size_t n);
} almui_switch_t;
/* For kit_stepper_req_t's switch_get / switch_set; ctx is an almui_switch_t (or starts with one). */
bool almui_switch_get(void *ctx);
void almui_switch_set(bool on, void *ctx);

/* ---- rows the editors share ---- */

/* The sound of an alarm: its tone and volume settings (volume 0 for the urgent low's fixed 100). */
typedef struct {
    const char       *name;   /* "Low", "No data": the picker's title */
    cygm_setting_id_t tone, volume;
} almui_sound_t;

/* "Tone" nav row: the tone's name, opens the picker (previews at the alarm's volume). */
void almui_row_tone(lv_obj_t *body, const almui_sound_t *s);
/* "Volume" chips 20, 40, 60, 80, 100 % and the current value when it is none of them. */
void almui_row_volume(lv_obj_t *body, const almui_sound_t *s);
/* A chips row over one setting: the presets, and the current value when it is none of them, named by
 * label(). A pick calls pick(value, ctx), which writes it (almui_change) and returns whether it was stored;
 * the kit lights the chip only then. The highlight follows the setting. NULL when the kit refused the row. */
lv_obj_t *almui_row_presets(lv_obj_t *body, const char *title, cygm_setting_id_t id, const int32_t *presets, int n,
                            void (*label)(int32_t v, char *buf, size_t n), bool (*pick)(int32_t v, void *ctx),
                            void *ctx);
/* Keeps a chips row's highlight on selected(ctx) on every ALMUI_TICK_MS (a refused pick or a write from
 * elsewhere moves it back); freed with the row. */
void almui_chips_follow(lv_obj_t *row, int8_t (*selected)(void *ctx), void *ctx);
/* An action row that runs the test alarm for each kind in turn (one kind: "Test this alarm"). The row
 * follows the tickets and says what happened in a toast; an answered test (Snooze or the hold) ends the
 * run. Sound items: DEFERRED on the board. */
void almui_row_test(lv_obj_t *body, const char *title, const cygm_alarm_kind_t *kinds, uint8_t n);

/* ---- the tone picker overlay (scr_alarm_overlay.c, scr_tone.c) ---- */

/* A full-screen panel over the active page: a 44 px header with Back and the title, and a body
 * that scrolls by drag. One at a time. on_gone(ctx) runs once when it goes, however it goes. */
lv_obj_t *almui_ov_open(const char *title, void (*on_gone)(void *ctx), void *ctx);
void almui_ov_close(void);   /* deferred */
bool almui_ov_up(void);
/* A row of the overlay's list: 56 px card with the label; clickable. */
lv_obj_t *almui_ov_row(lv_obj_t *body, const char *label);
/* A kit-styled button: no pressed style, the given colours. */
lv_obj_t *almui_button(lv_obj_t *parent, const char *txt, lv_coord_t w, lv_coord_t h, uint32_t bg, uint32_t fg);

/* ---- the test alarm ---- */

typedef struct {
    uint32_t           ticket;
    cygm_alarm_kind_t  kind;
    almui_test_phase_t phase;
    uint16_t           reason;
    uint8_t            misses;   /* status reads in a row that found no ticket */
    uint32_t           t0;       /* lv_tick_get() at the start */
} almui_test_t;

void almui_test_start(almui_test_t *t, cygm_alarm_kind_t kind);
/* Follows the ticket; true when the phase changed. */
bool almui_test_poll(almui_test_t *t);

/* ---- the screens ---- */

/* The tiles in Carl's order (two to a row: Urgent high, Predicted low, High, Sound and repeat, Low,
 * No data, Urgent low, Quiet hours), for the Alarms page, first-run step 7 and the console. */
extern const almui_tile_t almui_tile_order[ALMUI_TILES];
/* Builds the eight tiles in a page body; a tap opens the tile's editor. False when a tiles page is
 * already up (the Alarms page and step 7 share one). */
bool almui_tiles_build(almui_page_t *p);
/* True while the Alarms page or step 7 is up. */
bool almui_tiles_up(void);
bool almui_tile_open(almui_tile_t tile);   /* scr_alarms.c: any tile's editor or page; false when refused */
bool almui_tier_open(almui_tier_t t);      /* scr_alarm_tier.c: the stepper editor of a tier */
/* For the console: what is open, and the practice step's progress. */
void almui_print_status(void);
void almui_practice_print(void);
