/*
 * The alarm settings screens' pure logic (track ALMUI): no LVGL, no FreeRTOS, so the host suite
 * (tests/host/test_almui.c) checks every string and rule the screens draw. Thresholds are mg/dL;
 * text shows them in the user's unit through kit_fmt_glucose(), the one conversion.
 *
 * The copy reports what the engine does, traced in main/core/alarm_engine.c: a low tier sounds at
 * or below its threshold and a high tier at or above it (tier_for()); the urgent low ignores quiet
 * hours, snooze length above 30 min, the sound switch and the volume; the 3-minute tone cap
 * applies to Low, High and Urgent high only.
 *
 * Words (one set for every track): "Screen only" is sound off with the screen on; sound and screen
 * both off is "No sound or screen" and counts as off. "alerts" is what a tier does, "alarm" the noun.
 * The attention tone marks only what will not alert: Off, Screen only, No data off, Predicted low off.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_model.h"
#include "cygm_settings.h"

/* ---- tiers ---- */

typedef enum { ALMUI_T_URGENT_LOW = 0, ALMUI_T_LOW, ALMUI_T_HIGH, ALMUI_T_URGENT_HIGH, ALMUI_T_COUNT } almui_tier_t;

typedef struct {
    const char       *name;      /* "Low" */
    cygm_alarm_kind_t kind;
    bool              low_side;  /* alerts at or below the threshold (else at or above) */
    /* Setting ids; 0 where the tier has none (the urgent low has no switch, volume, keep or screen setting). */
    cygm_setting_id_t on, mgdl, sound, tone, volume, keep, flash;
    int32_t           min, max;  /* the threshold row's own range, 40-400 for all four (D.1; the host suite pins it to the rows) */
} almui_tier_def_t;

extern const almui_tier_def_t almui_tiers[ALMUI_T_COUNT];

typedef struct {
    int32_t on, mgdl, sound, tone, volume, keep, flash;
} almui_tier_vals_t;

/* Every alarm setting the screens show, read from the settings cache. The urgent low carries
 * on = sound = keep = flash = 1 and volume = 100: what the engine applies to it by rule. */
typedef struct {
    bool              mmol, h24;
    almui_tier_vals_t tier[ALMUI_T_COUNT];
    int32_t           quiet_on, quiet_start, quiet_end;
    int32_t           snooze_min, repeat_min;
    int32_t           esc_on, esc_step, esc_max;
    int32_t           gap_on, gap_min, gap_tone, gap_volume, gap_night;
    int32_t           predict_on, predict_horizon, predict_sound, predict_tone, predict_volume;
    int32_t           unattended_on;
} almui_vals_t;

/* The factory values of every row (spec D.1), for a reader that has not read the cache yet. */
void almui_vals_defaults(almui_vals_t *v);

/* ---- formatting ---- */

/* "55 mg/dL" or "3.1 mmol/L". */
void almui_fmt_mgdl(int32_t mgdl, bool mmol, char *buf, size_t n);
/* Minutes of day as text. The screens pass the kit's kit_fmt_minutes(), so a tile and the stepper agree. */
typedef void (*almui_minutes_fn)(int32_t mins, bool h24, char *buf, size_t n);
/* "5 min", "45 min", "1 h", "2 h". */
void almui_minutes_label(int32_t min, char *buf, size_t n);

/* ---- tones ---- */

#define ALMUI_TONES        28
#define ALMUI_TONE_GROUPS  7
#define ALMUI_TONES_PER_GROUP 4
/* Picker slot -> tone index (alarm_tone_t), the 2.8 firmware's display order. */
extern const uint8_t almui_tone_order[ALMUI_TONES];
/* The display name of a tone index; "Unknown tone" outside the enum. */
const char *almui_tone_name(int32_t tone);
/* Group header of a picker slot ("Basic tones"). */
const char *almui_tone_group(int slot);
/* The picker slot of a tone index, or -1. */
int almui_tone_slot(int32_t tone);

/* ---- range bar (40-400 mg/dL) ---- */

#define ALMUI_BAR_MIN 40
#define ALMUI_BAR_MAX 400
/* Pixel offset 0..width-1 of a value on the bar; values outside the scale sit at its ends. */
int almui_bar_x(int32_t mgdl, int width);

/* ---- test alarm ---- */

/* The kinds "Test all alarms" plays, in its order, and their names. */
#define ALMUI_TEST_KINDS 6
extern const cygm_alarm_kind_t almui_test_kinds[ALMUI_TEST_KINDS];
const char *almui_kind_name(cygm_alarm_kind_t kind);   /* "Urgent low", "No data" */

typedef enum {
    ALMUI_TEST_IDLE = 0,
    ALMUI_TEST_BUSY,       /* cygm_alarm_test() returned 0: one is already running */
    ALMUI_TEST_RUNNING,
    ALMUI_TEST_DONE,
    ALMUI_TEST_FAILED,
} almui_test_phase_t;

/* The toast for a test's phase (empty for IDLE). reason is the failed ticket's CYGM_R_* code. */
void almui_test_text(almui_test_phase_t phase, cygm_alarm_kind_t kind, uint16_t reason, char *buf, size_t n);
/* A test that ends sooner than this was answered (Snooze or the hold) rather than timed out. */
#define ALMUI_TEST_ANSWERED_MS 28000

/* ---- what a tier does, from its switches (trigger_alarm()) ---- */

typedef enum {
    ALMUI_ST_ALWAYS = 0,    /* the urgent low: on, sound, day and night */
    ALMUI_ST_ON,            /* sounds outside quiet hours; sound on with the screen setting off still brings the
                               alarm screen up (it follows alarm_active), so it is this state too */
    ALMUI_ST_SILENT_NIGHT,  /* sounds, but quiet hours are on (a non-zero window): on screen only at night */
    ALMUI_ST_DAY_ONLY,      /* sounds, screen setting off, quiet hours on: nothing at all at night */
    ALMUI_ST_SCREEN_ONLY,   /* sound off, screen on */
    ALMUI_ST_NOTHING,       /* switched on, but sound and screen both off (older builds): counts as off */
    ALMUI_ST_OFF,           /* switched off */
} almui_state_t;

/* True when quiet hours silence the non-urgent alarms: on, and a window that is not zero-length. */
bool almui_quiet_effective(const almui_vals_t *v);
almui_state_t almui_tier_state(const almui_vals_t *v, almui_tier_t t);
/* True when the tier alerts at all: what its switch shows (switched on, with sound or screen). */
bool almui_tier_alerting(const almui_vals_t *v, almui_tier_t t);
/* The live sentence under the editor's value, for the draft threshold, value first so the number and its
 * unit open the line: "At or below 80 mg/dL you will hear this." and the variants for every state. */
void almui_tier_sentence(const almui_vals_t *v, almui_tier_t t, int32_t draft_mgdl, char *buf, size_t n);
/* The turn-off card's text: what stops, and the tier that still alerts in that range when there is one. */
void almui_off_sentence(const almui_vals_t *v, almui_tier_t t, char *buf, size_t n);

/* ---- thresholds cannot cross (principle 6) ---- */

#define ALMUI_GAP_MGDL 10   /* the least distance between neighbouring tiers */
#define ALMUI_BY_SAVED (-2) /* a bound that is the saved value itself (crossed data written before these bounds) */

typedef struct {
    int32_t lo, hi;        /* mg/dL */
    int8_t  lo_by, hi_by;  /* the neighbouring tier that sets the bound, -1 the row's own range, ALMUI_BY_SAVED */
} almui_bounds_t;

/* The stepper's bounds for tier t: its own range (every tier 40-400 mg/dL, the whole reading range), at least
 * ALMUI_GAP_MGDL above the tier below and below the tier above (urgent low < low < high < urgent high): the
 * order is the only limit inside the reading range. A saved value inside the row's range that already breaks
 * a neighbour rule widens the bound to itself, so the editor opens on it and can move away; a saved value
 * outside the row's range does not, so the first press lands inside the range. */
void almui_tier_bounds(const almui_vals_t *v, almui_tier_t t, almui_bounds_t *b);
/* Shown when a press is refused at a bound: "Highest allowed: 170, because High is 180.", "Highest allowed:
 * 400." at the row's own range, "Lowest allowed: 85, the saved value." Values in the user's unit. */
void almui_refused_text(const almui_vals_t *v, almui_tier_t t, bool at_max, char *buf, size_t n);

/* ---- the Alarms page: eight tiles ---- */

typedef enum {
    ALMUI_TILE_URGENT_LOW = 0, ALMUI_TILE_LOW, ALMUI_TILE_HIGH, ALMUI_TILE_URGENT_HIGH, ALMUI_TILE_NO_DATA,
    ALMUI_TILE_PREDICTED_LOW, ALMUI_TILE_QUIET, ALMUI_TILE_SOUND, ALMUI_TILES
} almui_tile_t;

extern const char *const almui_tile_titles[ALMUI_TILES];
/* The tile's one-line status ("80 mg/dL, on", "Off", "80 mg/dL, screen only", "55 mg/dL, always on").
 * Returns true for the attention tone: Off (or no sound or screen), Screen only, No data off, Predicted low
 * off or screen only. A schedule ("silent at night", "day only": nothing at night) keeps the normal tone. */
bool almui_tile_status(const almui_vals_t *v, almui_tile_t tile, almui_minutes_fn fmt, char *buf, size_t n);

/* ---- How it alerts: Sound and screen / Screen only ---- */

#define ALMUI_ALERT_CHOICES 2
extern const char *const almui_alert_labels[ALMUI_ALERT_CHOICES];   /* "Sound and screen", "Screen only" */
/* The chip to light: 0 sound and screen, 1 screen only; -1 when neither matches (the screen setting off, an
 * older build's state) and for the urgent low (fixed). */
int8_t almui_alert_selected(const almui_vals_t *v, almui_tier_t t);
/* The group a chip writes with cygm_settings_set_group(): sound and screen together, screen always on. False
 * for the urgent low, which cannot be changed. */
bool almui_alert_group(almui_tier_t t, int choice, cygm_setting_id_t ids[2], int32_t vals[2]);

/* ---- chips with the current value (snooze length, No data at night) ---- */

#define ALMUI_CHIPS_MAX 6
typedef struct {
    uint8_t n;
    int8_t  selected;   /* the chip of the current value */
    int32_t value[ALMUI_CHIPS_MAX];
    char    label[ALMUI_CHIPS_MAX][16];
} almui_chips_t;

/* The presets (ascending) plus the current value as an extra chip, in order, when it is none of them. */
void almui_chips_build(const int32_t *presets, int n, int32_t current, void (*label)(int32_t v, char *buf, size_t n),
                       almui_chips_t *out);
#define ALMUI_SNOOZE_PRESETS 5
extern const int32_t almui_snooze_presets[ALMUI_SNOOZE_PRESETS];   /* 5, 10, 15, 30, 60 */
#define ALMUI_NIGHT_PRESETS 4
extern const int32_t almui_night_presets[ALMUI_NIGHT_PRESETS];     /* 0, 30, 60, 120 */
/* 0 is "Screen only" (never sounds at night); otherwise a minutes label. */
void almui_night_chip_label(int32_t min, char *buf, size_t n);

/* ---- No data and Predicted low editors ---- */

void almui_gap_sentence(const almui_vals_t *v, int32_t draft_min, char *buf, size_t n);
void almui_predict_sentence(const almui_vals_t *v, int32_t draft_min, char *buf, size_t n);
extern const char almui_predict_info[];   /* its own sound, apart from Low's, and alerts even with Low off */
/* "How it alerts" on the Predicted low page: 0 sound and screen, 1 screen only. */
int8_t almui_predict_alert_selected(const almui_vals_t *v);

/* ---- quiet hours ---- */

/* Rows shown under "When quiet hours are on": the title and the value of row i (0 urgent low, 1 the other
 * tiers, 2 No data). */
#define ALMUI_NIGHT_ROWS 3
const char *almui_night_title(int i);
void almui_night_row(const almui_vals_t *v, int i, const char **title, char *value, size_t n);

/* The Start and End stepper as the screen asks for it: 15-minute steps, an hour on a long hold, wrapping over
 * midnight between 0:00 and the last quarter hour (or the saved value when an older build saved a later
 * minute, so the editor can open on it). */
#define ALMUI_QUIET_STEP 15
#define ALMUI_QUIET_FAST 60
#define ALMUI_QUIET_LAST (24 * 60 - ALMUI_QUIET_STEP)
typedef struct {
    int32_t step, fast, min, max;
} almui_quiet_req_t;
void almui_quiet_req(int32_t saved, almui_quiet_req_t *r);
/* The editor's live line for Start (which 0) or End (1) with the draft in place: "Quiet hours run from 10:00 PM
 * to 7:00 AM.", the same-time case, and "Quiet hours are off." first while they are off. */
void almui_quiet_sentence(const almui_vals_t *v, int which, int32_t draft, almui_minutes_fn fmt, char *buf, size_t n);

/* ---- Sound and repeat ---- */

/* Louder if ignored: a repeating Low, High or Urgent high tone steps up by ALMUI_LOUDER_STEP_PCT, capped at
 * "up to" (alarm_engine.c: min(base + 15 * steps, cap)), so a cap below a tier's own volume makes that alarm
 * quieter. The floor is the highest volume of a tier that sounds, rounded up to the row's step of 10;
 * *loudest (may be NULL) is that tier, ALMUI_T_COUNT when none sounds. */
#define ALMUI_LOUDER_STEP_PCT 15
#define ALMUI_TONE_CAP_MIN    3   /* a non-urgent tone stops after 3 min unless it keeps sounding */
int32_t almui_louder_floor(const almui_vals_t *v, almui_tier_t *loudest);
/* True when Louder is on but no tier keeps sounding and the step is the tone cap or longer: no tone is still
 * playing when the first step comes. */
bool almui_louder_unheard(const almui_vals_t *v);
/* The Sound and repeat row's value: "Off", "On, up to 100%, every 3 min", "On, but tones stop first",
 * "On, but High gets quieter". */
void almui_louder_row(const almui_vals_t *v, char *buf, size_t n);
/* The "Louder up to" editor's live line for a draft cap. */
void almui_louder_sentence(const almui_vals_t *v, int32_t draft_pct, char *buf, size_t n);
/* The unattended snooze: AE_ALARM_UNATTENDED_MS in minutes (the host suite pins the two together). */
#define ALMUI_UNATTENDED_MIN 30
void almui_unattended_title(char *buf, size_t n);   /* "Snooze itself after 30 min unanswered" */

/* ---- first-run step 7: every switchable alarm off ---- */

/* True when Low, High, Urgent high, No data and Predicted low all alert nothing: only the urgent low alerts.
 * A tier with sound and screen both off counts as off. */
bool almui_only_urgent_low(const almui_vals_t *v);
extern const char almui_only_urgent_low_text[];
/* The group "Turn alarms back on" writes: the five switches on, and the screen of the three tiers on so none
 * stays at no sound or screen. Returns the count. */
#define ALMUI_ALL_ON_MAX 8
int almui_all_on_group(cygm_setting_id_t ids[ALMUI_ALL_ON_MAX], int32_t vals[ALMUI_ALL_ON_MAX]);

/* ---- first-run steps 7 and 8 ---- */

/* True when everything step 7 opens with (four tiers and No data) is at its factory value. */
bool almui_review_factory(const almui_vals_t *v);
/* Step 7's note: factory values, or the user's own. */
void almui_review_intro(const almui_vals_t *v, char *buf, size_t n);
/* The practice step's two cards: what snooze and pause do, what No data looks and sounds like. */
void almui_practice_snooze_text(const almui_vals_t *v, char *buf, size_t n);
void almui_practice_nodata_text(const almui_vals_t *v, char *buf, size_t n);
