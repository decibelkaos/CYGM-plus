/*
 * What the SETUP screens share: the settings root and its status lines, the flow bookkeeping,
 * and the pages one screen opens in another's file. Every function runs with the LVGL lock held.
 *
 * Screens open through ui_screens.h; the functions here are the SETUP track's own pages below
 * them, reachable from the console (`settings open <group>`) for screenshots.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_settings.h"
#include "ui_kit.h"
#include "ui_screens.h"

/* Runs fn(arg) on the next LVGL timer pass. A page is never closed or rebuilt inside an event of
 * one of its own children. */
void scr_later(void (*fn)(void *), void *arg);

/* A screen's copy of the flow it was opened with; on_exit runs at most once per open. */
typedef struct {
    bool      has;
    ui_flow_t f;
} scr_flow_t;

void scr_flow_keep(scr_flow_t *k, const ui_flow_t *flow);
bool scr_flow_wizard(const scr_flow_t *k);
void scr_flow_exit(scr_flow_t *k, int result);
/* Page options for a screen opened with this flow: Next and Skip in the wizard, Back otherwise. */
kit_page_opts_t scr_flow_opts(const scr_flow_t *k, kit_open_fn on_back, kit_open_fn on_next, kit_open_fn on_skip);

/* A setting from the cache, or def when the cache does not answer. */
int32_t scr_get_i(cygm_setting_id_t id, int32_t def);
/* A plain wrapped paragraph in a page body (not a row). */
lv_obj_t *scr_text(lv_obj_t *body, const char *text, uint32_t rgb);
/* Hides the wizard header's Skip on the page that owns body, for a step that cannot be skipped
 * (the kit draws Next and Skip on every wizard page). */
void scr_hide_skip(lv_obj_t *body);

/* Status lines, shared by the root, the wizard summary and the home chips (words: scr_settings_text.c). */
void scr_fmt_alarms(char *buf, size_t n);    /* "Urgent low 55, Low 80, High 180, Urgent high 250" */
void scr_fmt_display(char *buf, size_t n);   /* "Brightness 80%, Weather card"; night: "Night mode, 15%, ..." */
void scr_fmt_formats(char *buf, size_t n);   /* "mg/dL, 12-hour, month first, °F" */
void scr_fmt_source(char *buf, size_t n);    /* "Nightscout, 2 min ago" */
void scr_fmt_wifi(char *buf, size_t n);      /* "Connected, good signal" */
void scr_fmt_version(char *buf, size_t n);   /* "Version 2.0.5 Beta" */
void scr_fmt_zone(char *buf, size_t n);      /* "Europe/Berlin, UTC+01:00" */
/* The home chip for alarms that will not sound, from the reading and the rules the root's Alarms tile uses
 * (scr_chip_alarms() in scr_settings_text.c): false, and no chip, exactly when that tile reads "All on". */
bool scr_alarms_chip(char *lng, size_t ln, char *shrt, size_t sn);
/* How many Wi-Fi networks are saved, for netui_net_status(): -1 until known. A read of none is
 * believed only on the second in a row, since a missed read also answers none. */
int scr_saved_count(void);

/* scr_formats.c: the four format choices, each a page with two rows (the wizard's step and the
 * Glucose data page use those), and the chips rows Display and Time and place use instead. */
enum { SCR_FMT_UNITS = 0, SCR_FMT_CLOCK, SCR_FMT_DATE, SCR_FMT_TEMP, SCR_FMT_KINDS };
enum {
    SCR_CHIPS_LAYOUT = SCR_FMT_KINDS, SCR_CHIPS_RANGE, SCR_CHIPS_WEATHER, SCR_CHIPS_DIRECTION, SCR_CHIPS_VOICE,
    SCR_CHIPS_NIGHT_COLOR, SCR_CHIPS_KINDS
};
void scr_format_choice_open(int which);
void scr_format_value(int which, char *buf, size_t n);
/* Adds the four format rows to a page body. */
void scr_format_rows(lv_obj_t *body);
/* A chips row for a format (SCR_FMT_*) or one of the SCR_CHIPS_* settings, off the wizard: the chip of
 * the stored value is lit; a tap on another applies it at once and raises "<title> changed to <value>."
 * with Undo, which lights the old chip again while the row is on screen. A refused write keeps the lit
 * chip; the row follows the stored value while it is on screen. */
lv_obj_t *scr_chips_row(lv_obj_t *body, int which);
/* The same row on a first-run page: a pick is stored at once with no toast, as the wizard's rows do. */
lv_obj_t *scr_chips_row_wizard(lv_obj_t *body, int which);

/* scr_place_search.c and scr_place_tz.c: the location search and the time zone list. In the
 * wizard (step 4) the search's Skip opens the zone list, and the step ends from there. */
void scr_location_open(const ui_flow_t *flow);
void scr_zone_open(const ui_flow_t *flow);
/* ISO country code of the place chosen since boot ("" if none): the formats step preselects from it. */
const char *scr_place_country(void);

/* scr_system.c: System's own pages. */
void scr_about_open(void);
void scr_reset_open(void);
void scr_restart_open(void);
void scr_notice_open(void);
/* The first-run notice (ONB-8), word for word. */
extern const char scr_notice_text[];

/* scr_setup.c: the first-run wizard (D.5). */
/* Opens the wizard at `step` (1-10), as the console and "Run setup again" do. */
void scr_setup_start(int step);
/* The home "Finish setup" chip: the step it resumes (0: no chip), and the tap. */
int scr_setup_chip_step(void);
void scr_setup_resume(void);
/* Called on the home poll until it returns true: starts the wizard at boot when D.5 says so,
 * once the settings cache and the source status have answered. */
bool scr_setup_boot_check(void);
/* One "SETUP ..." console line. */
void scr_setup_print(void);
