/*
 * The settings root's status lines as text only (no LVGL): what each group has chosen now, in the words
 * its page uses. scr_settings.c reads the values and hands them over; tests/host/test_settings_text.c
 * pins every line word for word.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "cygm_sd.h"
#include "cygm_update.h"
#include "scr_alarm_logic.h"

/* Every alarm tier with its threshold: "Urgent low 55, Low 80, High 180, Urgent high 250". A tier that is
 * off reads "Off", as a switch does. Values are mg/dL; mmol shows them in mmol/L through the kit's one
 * rounding function. No unit (a decimal is mmol/L, a whole number mg/dL). The first-run summary's line. */
void scr_text_alarms(char *out, size_t n, int32_t urgent_low, bool low_on, int32_t low, bool high_on, int32_t high,
                     bool urgent_high_on, int32_t urgent_high, bool mmol);

/* "Connected, good signal" (signal: the Wi-Fi screen's word, "Good"), or the state's own words when
 * signal is NULL. */
void scr_text_wifi(char *out, size_t n, const char *state, const char *signal);

/* "Version 2.0.5 Beta" */
void scr_text_system(char *out, size_t n, int major, int minor, int patch, const char *stage);

/* ---- the root's tiles ----
 * A tile's status is one line the kit draws 204 px wide at 14 px, about SCR_TILE_CHARS characters on
 * average (the kit cuts anything wider with dots; capitals and digits are wider, so the simulator measures
 * the longest lines, and no line here is cut). A function returning bool returns true when its line names a state in
 * which something will not happen (an alarm that will not sound, no readings coming); the tile is then drawn
 * in the attention tone, and the line starts with the words that say so. */
#define SCR_TILE_CHARS 28

/* ---- the alarms, as the root's tile and the home chip both say them ---- */

/* What one alarm that can be silenced does. */
typedef enum {
    SCR_AL_ON = 0,        /* sounds (quiet hours are a schedule the user set: still on) */
    SCR_AL_OFF,           /* switched off */
    SCR_AL_SCREEN_ONLY,   /* sound off, screen on */
    SCR_AL_NOTHING,       /* sound and screen both off (a stored state the pages no longer offer) */
} scr_al_state_t;

/* The alarms that can be silenced, in the Alarms page's order; the urgent low cannot. */
typedef enum { SCR_AL_LOW = 0, SCR_AL_HIGH, SCR_AL_URGENT_HIGH, SCR_AL_NO_DATA, SCR_AL_PREDICTED, SCR_AL_ITEMS } scr_al_item_t;

typedef struct {
    int32_t low, high;              /* thresholds, mg/dL */
    uint8_t state[SCR_AL_ITEMS];    /* scr_al_state_t */
    bool quiet;                     /* quiet hours in effect: switched on, with a window that is not zero-length */
    bool mmol;
} scr_alarm_tile_t;

/* From the alarm screens' values, by the Alarms page's own rules (almui_tier_state(), almui_quiet_effective()),
 * so the root's tile and the home chip say what the Alarms page says. Predicted low has its own sound. */
void scr_alarm_tile_from(const almui_vals_t *v, scr_alarm_tile_t *a);

/* The tile line. Everything on: "All on, Low 80, High 180" (the user's unit, no unit word), or "All on, quiet
 * hours on" (normal tone). Otherwise true (the attention tone), and the line leads with what is wrong: one kind
 * names its alarms ("Off: No data", "Screen only: Low, High", "No sound or screen: Low") when they fit, else counts
 * them; mixed kinds are counted ("1 off, 2 screen only"); "4 alarms not sounding" when even that is too long. */
bool scr_tile_alarms(char *out, size_t n, const scr_alarm_tile_t *a);

/* The home chip from the same reading: false (no chip) exactly when the tile is in the normal tone. `lng` names
 * one alarm ("Low alarm off", "Urgent high alarm screen only", "High: no sound or screen") or counts one kind
 * ("2 alarms off") or several ("Alarms: 1 off, 2 screen only"); `shrt` is the form for a narrow slot (one kind
 * counted, "3 alarms not sounding" for several), which the home screen uses when `lng` does not fit. */
bool scr_chip_alarms(char *lng, size_t ln, char *shrt, size_t sn, const scr_alarm_tile_t *a);

/* The spoken weather volume's chips (Time and place): 20, 40, 60, 80 and 100 %, and a stored value that is
 * none of them (10, 30, 50, 70, 90) as a sixth chip in its place, as the snooze chips do; labels "60%". The
 * lit chip is out->selected. */
void scr_voice_chips(int32_t current, almui_chips_t *out);

/* "Brightness 80%, mg/dL": the setting changed most and the unit every other line is read in. With the
 * screen turned over (display.flip 0, not the factory direction): "80%, mg/dL, turned over". With night
 * mode on (display.night) the night level replaces the day level: "Night mode, 15%, mg/dL"; turned over is
 * then left out ("Night mode, 100%, mmol/L, turned over" is wider than the tile, and the glass shows which
 * way up the screen is). */
void scr_tile_display(char *out, size_t n, int32_t brightness, bool night, int32_t night_level, bool mmol,
                      bool turned_over);

/* The first-run summary's Display line: "Brightness 80%, Weather card", "Brightness 80%, Chart"; with night
 * mode on, "Night mode, 15%, Weather card". */
void scr_text_display(char *out, size_t n, int32_t brightness, bool night, int32_t night_level, bool weather_card);

typedef enum {
    SCR_SRC_CHECKING = 0,   /* the status is not known yet */
    SCR_SRC_NOT_SET_UP,
    SCR_SRC_SIGNED_OUT,
    SCR_SRC_WAITING,        /* signed in, no reading yet */
    SCR_SRC_READING,
} scr_src_state_t;

/* "Dexcom Share, 3 min ago", "Dexcom Share, no data yet"; "Not signed in" and "Not set up" return true.
 * age_s is the newest reading's age; it is read only in SCR_SRC_READING. */
bool scr_tile_source(char *out, size_t n, scr_src_state_t state, const char *service, int age_s);

/* The place's first part (the city, before its first comma), else the zone's city, then the offset now:
 * "Nuremberg, UTC+01:00", "Berlin, UTC+01:00". The offset is left out while the clock is not set (offset
 * "") and when the line would pass 25 characters ("Saint Petersburg"); nothing chosen: "Not set". */
void scr_tile_place(char *out, size_t n, const char *place, const char *zone_city, const char *offset);

/* ---- firmware updates (W8, cygm_update.h) ---- */

/* The System page's Update row, and the progress row's words: "Not checked yet", "Check for a new version"
 * (idle after an offer was dropped), "Checking", "Up to date", "2.0.16 available", "Downloading 42%",
 * "Updating voice 30%", "Restarting", "Problem". */
void scr_text_update_state(const cygm_update_status_t *s, char *out, size_t n);

/* A failure in plain words, one full sentence per reason ("Could not reach cygm.me."); a code the table
 * does not know reads as CYGM_UPD_R_NONE's sentence. */
const char *scr_text_update_reason(uint8_t reason);

/* The Update page's line under the version: what is happening and what to do. The offer: "Version 2.0.16
 * (Beta, 2026-11-08) is ready to install. The unit restarts when it is done. Keep it plugged in."; a
 * failure: its reason; "" while idle. */
void scr_text_update_line(const cygm_update_status_t *s, char *out, size_t n);

/* The Update page's first row: "2.0.15 Beta, checked 3 min ago", "2.0.15 Beta, not checked yet". The age
 * is left out while the clock is not set (now 0). */
void scr_text_update_installed(char *out, size_t n, int major, int minor, int patch, const char *stage,
                               time_t checked_at, time_t now);

/* The toast when the service refuses an install, from what the screen can see: "Not started: an alarm is
 * on.", the clock, the Wi-Fi, else "Not started. Try again in a minute." */
void scr_text_update_refused(char *out, size_t n, bool alarm_active, bool time_valid, bool wifi_up);

/* ---- the memory card (W11, cygm_sd.h) ----
 * A free_mb of 0 on a mounted card is read as not measured yet: no line says "0 MB free". */

/* A size: "1,023 MB" below 1,024 MB, else GB with one decimal ("1.0 GB", "7.2 GB"). */
void scr_text_sd_size(uint32_t mb, char *out, size_t n);

/* The System page's Memory card row: "No card", "Saving readings, 7.2 GB free", "Card fitted, saving is off",
 * "Needs formatting", "Card not working", "Card stopped responding", "Formatting the card". A state this build
 * does not know reads "No card". */
void scr_text_sd_row(const cygm_sd_status_t *s, char *out, size_t n);

/* The page's Card row: "7.4 GB, 7.2 GB free" while mounted, otherwise the System row's words. */
void scr_text_sd_card(const cygm_sd_status_t *s, char *out, size_t n);

/* The most characters a row's value line takes whole (440 px at 14 px; the simulator measures the longest). */
#define SCR_SD_ROW_CHARS 60

/* The page's Saved row: "1,204 readings since start-up, last 2 min ago", "1 reading since start-up, last just
 * now", "Nothing yet"; ", 3 not saved" added while rows_lost is not 0. The age is left out while the clock is
 * not set (now 0) and before the first save. A line longer than SCR_SD_ROW_CHARS drops "since start-up", then
 * the age, so the counts always show whole. */
void scr_text_sd_saved(const cygm_sd_status_t *s, time_t now, char *out, size_t n);

/* The day files the card keeps: the core's SD_KEEP_DAYS (sd_rules.h; the host tests hold the two equal). */
#define SCR_SD_KEEP_DAYS 365

/* The page's Day files row: "12 of up to 365 days", "1,204 of up to 365 days" (a card from before the limit,
 * until the core has deleted the oldest). */
void scr_text_sd_days(const cygm_sd_status_t *s, char *out, size_t n);

/* The page's one line for a state with a problem, no card or a format running, a full sentence; "" while
 * mounted. NEEDS_FORMAT points at the page's own Format card row. */
const char *scr_text_sd_problem(const cygm_sd_status_t *s);

/* The page offers Format card: the card is mounted or needs formatting (the states cygm_sd_format() accepts). */
bool scr_text_sd_can_format(const cygm_sd_status_t *s);

/* The toast when a format ends, from format_result: "The card is formatted and ready." for OK, else "The format
 * did not finish. Try another card." */
const char *scr_text_sd_format_result(uint8_t result);
