#include "scr_alarm_logic.h"

#include <stdio.h>
#include <string.h>

#include "alarm_types.h"
#include "cygm_ops.h"
#include "kit_logic.h"

const almui_tier_def_t almui_tiers[ALMUI_T_COUNT] = {
    [ALMUI_T_URGENT_LOW] = {"Urgent low", CYGM_ALARM_URGENT_LOW, true, 0, CYGM_SETTING_ALARM_URGENT_LOW_MGDL, 0,
                            CYGM_SETTING_ALARM_URGENT_LOW_TONE, 0, 0, 0, 40, 400},
    [ALMUI_T_LOW] = {"Low", CYGM_ALARM_LOW, true, CYGM_SETTING_ALARM_LOW_ON, CYGM_SETTING_ALARM_LOW_MGDL,
                     CYGM_SETTING_ALARM_LOW_SOUND, CYGM_SETTING_ALARM_LOW_TONE, CYGM_SETTING_ALARM_LOW_VOLUME,
                     CYGM_SETTING_ALARM_LOW_KEEP, CYGM_SETTING_ALARM_LOW_FLASH, 40, 400},
    [ALMUI_T_HIGH] = {"High", CYGM_ALARM_HIGH, false, CYGM_SETTING_ALARM_HIGH_ON, CYGM_SETTING_ALARM_HIGH_MGDL,
                      CYGM_SETTING_ALARM_HIGH_SOUND, CYGM_SETTING_ALARM_HIGH_TONE, CYGM_SETTING_ALARM_HIGH_VOLUME,
                      CYGM_SETTING_ALARM_HIGH_KEEP, CYGM_SETTING_ALARM_HIGH_FLASH, 40, 400},
    [ALMUI_T_URGENT_HIGH] = {"Urgent high", CYGM_ALARM_URGENT_HIGH, false, CYGM_SETTING_ALARM_URGENT_HIGH_ON,
                             CYGM_SETTING_ALARM_URGENT_HIGH_MGDL, CYGM_SETTING_ALARM_URGENT_HIGH_SOUND,
                             CYGM_SETTING_ALARM_URGENT_HIGH_TONE, CYGM_SETTING_ALARM_URGENT_HIGH_VOLUME,
                             CYGM_SETTING_ALARM_URGENT_HIGH_KEEP, CYGM_SETTING_ALARM_URGENT_HIGH_FLASH, 40, 400},
};

void almui_vals_defaults(almui_vals_t *v)
{
    memset(v, 0, sizeof(*v));
    v->tier[ALMUI_T_URGENT_LOW] = (almui_tier_vals_t){1, 55, 1, 2, 100, 1, 1};
    v->tier[ALMUI_T_LOW] = (almui_tier_vals_t){1, 80, 1, 3, 60, 0, 1};
    v->tier[ALMUI_T_HIGH] = (almui_tier_vals_t){1, 180, 1, 3, 60, 0, 1};
    v->tier[ALMUI_T_URGENT_HIGH] = (almui_tier_vals_t){1, 250, 1, 2, 80, 0, 1};
    v->quiet_start = 22 * 60;
    v->quiet_end = 7 * 60;
    v->snooze_min = 30;
    v->repeat_min = 30;
    v->esc_on = 1;
    v->esc_step = 3;
    v->esc_max = 100;
    v->gap_on = 1;
    v->gap_min = 20;
    v->gap_tone = 9;
    v->gap_volume = 70;
    v->gap_night = 30;
    v->predict_on = 1;
    v->predict_horizon = 20;
    v->predict_sound = 1;
    v->predict_tone = 3;
    v->predict_volume = 60;
    v->unattended_on = 1;
}

/* ---- formatting ---- */

void almui_fmt_mgdl(int32_t mgdl, bool mmol, char *buf, size_t n)
{
    char g[12];
    kit_fmt_glucose((int)mgdl, mmol, g, sizeof(g));
    snprintf(buf, n, "%s %s", g, mmol ? "mmol/L" : "mg/dL");
}

void almui_minutes_label(int32_t min, char *buf, size_t n)
{
    if (min >= 60 && min % 60 == 0) {
        snprintf(buf, n, "%ld h", (long)(min / 60));
    } else {
        snprintf(buf, n, "%ld min", (long)min);
    }
}

/* ---- tones (the 2.8 firmware's display order and names) ---- */

_Static_assert(ALARM_TONE_COUNT == ALMUI_TONES, "the picker lists every tone of alarm_tone_t");
_Static_assert(ALMUI_TONE_GROUPS * ALMUI_TONES_PER_GROUP == ALMUI_TONES, "the groups cover every tone once");

const uint8_t almui_tone_order[ALMUI_TONES] = {
    ALARM_TONE_BEEP_1, ALARM_TONE_BEEP_2, ALARM_TONE_BEEP_3, ALARM_TONE_RANDOM,
    ALARM_TONE_TWINKLE, ALARM_TONE_FUR_ELISE, ALARM_TONE_DIXIE_HORN, ALARM_TONE_SAINTS,
    ALARM_TONE_SIREN, ALARM_TONE_ASCENDING, ALARM_TONE_DOORBELL, ALARM_TONE_BIG_BEN,
    ALARM_TONE_HEARTBEAT, ALARM_TONE_MARIMBA, ALARM_TONE_HARP, ALARM_TONE_SONAR,
    ALARM_TONE_CUCKOO, ALARM_TONE_TRILL, ALARM_TONE_SOS, ALARM_TONE_TRAIN,
    ALARM_TONE_PAGER, ALARM_TONE_SWEEP, ALARM_TONE_KLAXON, ALARM_TONE_RAPID_PULSE,
    ALARM_TONE_CHIME, ALARM_TONE_CHURCH_BELL, ALARM_TONE_XYLOPHONE, ALARM_TONE_ALERT_TRIPLE,
};

/* Indexed by alarm_tone_t. */
static const char *const tone_names[ALMUI_TONES] = {
    "Beep 1 (single)", "Beep 2 (double)", "Beep 3 (triple)", "Chime (gentle)",
    "Twinkle twinkle", "Fur Elise", "Dixie horn", "When the Saints",
    "Siren (urgent)", "Ascending scale", "Doorbell", "Big Ben (Westminster)",
    "Heartbeat (soft)", "Marimba run", "Harp arpeggio", "Sonar ping",
    "Cuckoo call", "Trill (fast)", "Morse SOS", "Train horn",
    "Pager burst", "Sweep siren", "Klaxon honk", "Rapid pulse",
    "Random (loud)", "Church bell", "Xylophone", "Alert (triple)",
};

static const char *const group_names[ALMUI_TONE_GROUPS] = {
    "Basic tones", "Melodies", "Alerts and signals", "Gentle tones", "Rhythms and calls", "Urgent alerts", "More tones",
};

const char *almui_tone_name(int32_t tone)
{
    if (tone < 0 || tone >= ALMUI_TONES) {
        return "Unknown tone";
    }
    return tone_names[tone];
}

const char *almui_tone_group(int slot)
{
    if (slot < 0 || slot >= ALMUI_TONES) {
        return "";
    }
    return group_names[slot / ALMUI_TONES_PER_GROUP];
}

int almui_tone_slot(int32_t tone)
{
    for (int i = 0; i < ALMUI_TONES; i++) {
        if (almui_tone_order[i] == tone) {
            return i;
        }
    }
    return -1;
}

/* ---- range bar ---- */

int almui_bar_x(int32_t mgdl, int width)
{
    if (width <= 1) {
        return 0;
    }
    if (mgdl < ALMUI_BAR_MIN) {
        mgdl = ALMUI_BAR_MIN;
    }
    if (mgdl > ALMUI_BAR_MAX) {
        mgdl = ALMUI_BAR_MAX;
    }
    return (int)(((mgdl - ALMUI_BAR_MIN) * (int32_t)(width - 1) + (ALMUI_BAR_MAX - ALMUI_BAR_MIN) / 2) /
                 (ALMUI_BAR_MAX - ALMUI_BAR_MIN));
}

/* ---- test alarm ---- */

const cygm_alarm_kind_t almui_test_kinds[ALMUI_TEST_KINDS] = {
    CYGM_ALARM_URGENT_LOW, CYGM_ALARM_LOW, CYGM_ALARM_HIGH, CYGM_ALARM_URGENT_HIGH, CYGM_ALARM_PREDICTED_LOW,
    CYGM_ALARM_DATA_GAP,
};

const char *almui_kind_name(cygm_alarm_kind_t kind)
{
    switch (kind) {
    case CYGM_ALARM_URGENT_LOW: return "Urgent low";
    case CYGM_ALARM_LOW: return "Low";
    case CYGM_ALARM_HIGH: return "High";
    case CYGM_ALARM_URGENT_HIGH: return "Urgent high";
    case CYGM_ALARM_PREDICTED_LOW: return "Predicted low";
    case CYGM_ALARM_DATA_GAP: return "No data";
    case CYGM_ALARM_DATA_LOST_LOW: return "Data lost while low";
    default: return "Alarm";
    }
}

void almui_test_text(almui_test_phase_t phase, cygm_alarm_kind_t kind, uint16_t reason, char *buf, size_t n)
{
    switch (phase) {
    case ALMUI_TEST_BUSY:
        snprintf(buf, n, "A test is already playing. Wait for it to finish.");
        break;
    case ALMUI_TEST_RUNNING:
        snprintf(buf, n, "Testing the %s alarm for 30 s. Tap Snooze to end it.", almui_kind_name(kind));
        break;
    case ALMUI_TEST_DONE:
        snprintf(buf, n, "The %s test has finished.", almui_kind_name(kind));
        break;
    case ALMUI_TEST_FAILED:
        /* A refused test is not queued (the engine refuses while any alarm stands, and the
         * ticket fails with BUSY after 3 s), so the toast says so rather than promise a retry. */
        if (reason == CYGM_R_BUSY) {
            snprintf(buf, n, "An alarm is active, so the test did not play. Try it again after the alarm clears.");
        } else {
            snprintf(buf, n, "%s", cygm_reason_text(reason));
        }
        break;
    default:
        if (n) {
            buf[0] = '\0';
        }
        break;
    }
}

/* ---- what a tier does ---- */

bool almui_quiet_effective(const almui_vals_t *v)
{
    return v->quiet_on && v->quiet_start != v->quiet_end;   /* quiet_hours_active(): zero length is off */
}

almui_state_t almui_tier_state(const almui_vals_t *v, almui_tier_t t)
{
    if (t == ALMUI_T_URGENT_LOW) {
        return ALMUI_ST_ALWAYS;
    }
    const almui_tier_vals_t *tv = &v->tier[t];
    if (!tv->on) {
        return ALMUI_ST_OFF;
    }
    /* trigger_alarm(): the tone needs audio_enabled and no quiet hours; the screen needs visual_enabled,
     * but a sounding tone brings the alarm screen up anyway (it follows alarm_active). */
    if (!tv->sound) {
        return tv->flash ? ALMUI_ST_SCREEN_ONLY : ALMUI_ST_NOTHING;
    }
    if (!almui_quiet_effective(v)) {
        return ALMUI_ST_ON;
    }
    return tv->flash ? ALMUI_ST_SILENT_NIGHT : ALMUI_ST_DAY_ONLY;
}

bool almui_tier_alerting(const almui_vals_t *v, almui_tier_t t)
{
    const almui_state_t st = almui_tier_state(v, t);
    return st != ALMUI_ST_OFF && st != ALMUI_ST_NOTHING;
}

static const char *side_of(almui_tier_t t)
{
    return almui_tiers[t].low_side ? "At or below" : "At or above";
}

static const char *side_lc(almui_tier_t t)
{
    return almui_tiers[t].low_side ? "at or below" : "at or above";
}

/* The tier that still alerts in an off tier's range (tier_for()), or ALMUI_T_COUNT. */
static almui_tier_t cover_of(const almui_vals_t *v, almui_tier_t t)
{
    almui_tier_t c = ALMUI_T_COUNT;
    if (t == ALMUI_T_LOW) {
        c = ALMUI_T_URGENT_LOW;
    } else if (t == ALMUI_T_HIGH) {
        c = ALMUI_T_URGENT_HIGH;
    } else if (t == ALMUI_T_URGENT_HIGH) {
        c = ALMUI_T_HIGH;
    }
    return (c != ALMUI_T_COUNT && almui_tier_alerting(v, c)) ? c : ALMUI_T_COUNT;
}

/* "\nUrgent low still alerts at or below 55 mg/dL." on its own line, or nothing. */
static void cover_line(const almui_vals_t *v, almui_tier_t t, char *buf, size_t n)
{
    const almui_tier_t c = cover_of(v, t);
    if (c == ALMUI_T_COUNT) {
        buf[0] = '\0';
        return;
    }
    char cg[24];
    almui_fmt_mgdl(v->tier[c].mgdl, v->mmol, cg, sizeof(cg));
    snprintf(buf, n, "\n%s still alerts %s %s.", almui_tiers[c].name, side_lc(c), cg);
}

void almui_tier_sentence(const almui_vals_t *v, almui_tier_t t, int32_t draft_mgdl, char *buf, size_t n)
{
    char g[24], more[64];
    almui_fmt_mgdl(draft_mgdl, v->mmol, g, sizeof(g));
    const char *side = side_of(t);
    switch (almui_tier_state(v, t)) {
    case ALMUI_ST_ALWAYS:
        snprintf(buf, n, "%s %s you will hear this, day and night.", side, g);
        break;
    case ALMUI_ST_ON:
        snprintf(buf, n, "%s %s you will hear this.", side, g);
        break;
    case ALMUI_ST_SILENT_NIGHT:
        snprintf(buf, n, "%s %s you will hear this, but in quiet hours it shows on screen only.", side, g);
        break;
    case ALMUI_ST_DAY_ONLY:
        snprintf(buf, n, "%s %s you will hear this, but in quiet hours nothing sounds or shows.", side, g);
        break;
    case ALMUI_ST_SCREEN_ONLY:
        snprintf(buf, n, "%s %s this shows on screen, with no sound.", side, g);
        break;
    case ALMUI_ST_NOTHING:
        snprintf(buf, n, "%s %s nothing alerts: sound and screen are both off.", side, g);
        break;
    default:
        cover_line(v, t, more, sizeof(more));
        snprintf(buf, n, "%s %s nothing alerts while %s is off.%s", side, g, almui_tiers[t].name, more);
        break;
    }
}

void almui_off_sentence(const almui_vals_t *v, almui_tier_t t, char *buf, size_t n)
{
    char g[24], more[64];
    almui_fmt_mgdl(v->tier[t].mgdl, v->mmol, g, sizeof(g));
    cover_line(v, t, more, sizeof(more));
    snprintf(buf, n, "%s %s nothing will alert as %s.%s", side_of(t), g, almui_tiers[t].name, more);
}

/* ---- bounds ---- */

void almui_tier_bounds(const almui_vals_t *v, almui_tier_t t, almui_bounds_t *b)
{
    b->lo = almui_tiers[t].min;
    b->hi = almui_tiers[t].max;
    b->lo_by = b->hi_by = -1;
    if (t > ALMUI_T_URGENT_LOW) {
        const int32_t floor_by = v->tier[t - 1].mgdl + ALMUI_GAP_MGDL;
        if (floor_by > b->lo) {
            b->lo = floor_by;
            b->lo_by = (int8_t)(t - 1);
        }
    }
    if (t < ALMUI_T_URGENT_HIGH) {
        const int32_t ceil_by = v->tier[t + 1].mgdl - ALMUI_GAP_MGDL;
        if (ceil_by < b->hi) {
            b->hi = ceil_by;
            b->hi_by = (int8_t)(t + 1);
        }
    }
    const int32_t cur = v->tier[t].mgdl;
    if (cur < almui_tiers[t].min || cur > almui_tiers[t].max) {
        return;   /* the kit's first press lands inside [lo, hi] */
    }
    if (cur < b->lo) {
        b->lo = cur;
        b->lo_by = ALMUI_BY_SAVED;
    }
    if (cur > b->hi) {
        b->hi = cur;
        b->hi_by = ALMUI_BY_SAVED;
    }
}

void almui_refused_text(const almui_vals_t *v, almui_tier_t t, bool at_max, char *buf, size_t n)
{
    almui_bounds_t b;
    almui_tier_bounds(v, t, &b);
    const int32_t bound = at_max ? b.hi : b.lo;
    const int8_t by = at_max ? b.hi_by : b.lo_by;
    char g[12];
    kit_fmt_glucose((int)bound, v->mmol, g, sizeof(g));
    const char *word = at_max ? "Highest" : "Lowest";
    if (by == ALMUI_BY_SAVED) {
        snprintf(buf, n, "%s allowed: %s, the saved value.", word, g);
    } else if (by < 0) {
        snprintf(buf, n, "%s allowed: %s.", word, g);
    } else {
        char ng[12];
        kit_fmt_glucose((int)v->tier[by].mgdl, v->mmol, ng, sizeof(ng));
        snprintf(buf, n, "%s allowed: %s, because %s is %s.", word, g, almui_tiers[by].name, ng);
    }
}

/* ---- tiles ---- */

const char *const almui_tile_titles[ALMUI_TILES] = {
    "Urgent low", "Low", "High", "Urgent high", "No data", "Predicted low", "Quiet hours", "Sound and repeat",
};

void almui_night_chip_label(int32_t min, char *buf, size_t n)
{
    if (min == 0) {
        snprintf(buf, n, "Screen only");
    } else {
        almui_minutes_label(min, buf, n);
    }
}

bool almui_tile_status(const almui_vals_t *v, almui_tile_t tile, almui_minutes_fn fmt, char *buf, size_t n)
{
    char a[24], b[24];
    if (tile <= ALMUI_TILE_URGENT_HIGH) {
        const almui_tier_t t = (almui_tier_t)tile;
        almui_fmt_mgdl(v->tier[t].mgdl, v->mmol, a, sizeof(a));
        switch (almui_tier_state(v, t)) {
        case ALMUI_ST_ALWAYS: snprintf(buf, n, "%s, always on", a); return false;
        case ALMUI_ST_ON: snprintf(buf, n, "%s, on", a); return false;
        case ALMUI_ST_SILENT_NIGHT: snprintf(buf, n, "%s, silent at night", a); return false;
        /* "nothing at night" does not fit a tile with a 4-digit mmol/L value (measured): "day only". */
        case ALMUI_ST_DAY_ONLY: snprintf(buf, n, "%s, day only", a); return false;
        case ALMUI_ST_SCREEN_ONLY: snprintf(buf, n, "%s, screen only", a); return true;
        case ALMUI_ST_NOTHING: snprintf(buf, n, "No sound or screen"); return true;
        default: snprintf(buf, n, "Off"); return true;
        }
    }
    switch (tile) {
    case ALMUI_TILE_NO_DATA:
        if (!v->gap_on) {
            snprintf(buf, n, "Off");
            return true;
        }
        almui_minutes_label(v->gap_min, a, sizeof(a));
        /* check_data_gap(): in quiet hours it is visual until gap_night_audible_min; 0 keeps it visual. */
        if (almui_quiet_effective(v) && v->gap_night == 0) {
            snprintf(buf, n, "%s, silent at night", a);   /* 28 characters a tile line: no "After" */
            return false;
        }
        snprintf(buf, n, "After %s, on", a);
        return false;
    case ALMUI_TILE_PREDICTED_LOW:
        if (!v->predict_on) {
            snprintf(buf, n, "Off");
            return true;
        }
        almui_minutes_label(v->predict_horizon, a, sizeof(a));
        /* check_predictive(): its own sound switch, and quiet hours. */
        if (!v->predict_sound) {
            snprintf(buf, n, "%s ahead, screen only", a);
            return true;
        }
        if (almui_quiet_effective(v)) {
            snprintf(buf, n, "%s, silent at night", a);   /* 28 characters a tile line: no "ahead" */
            return false;
        }
        snprintf(buf, n, "%s ahead, on", a);
        return false;
    case ALMUI_TILE_QUIET:
        if (!almui_quiet_effective(v)) {
            snprintf(buf, n, "Off");
            return false;
        }
        fmt(v->quiet_start, v->h24, a, sizeof(a));
        fmt(v->quiet_end, v->h24, b, sizeof(b));
        snprintf(buf, n, "%s to %s", a, b);
        return false;
    default:
        almui_minutes_label(v->snooze_min, a, sizeof(a));
        snprintf(buf, n, "Snooze %s", a);
        return false;
    }
}

/* ---- How it alerts ---- */

const char *const almui_alert_labels[ALMUI_ALERT_CHOICES] = {"Sound and screen", "Screen only"};

int8_t almui_alert_selected(const almui_vals_t *v, almui_tier_t t)
{
    if (t == ALMUI_T_URGENT_LOW || !v->tier[t].flash) {
        return -1;
    }
    return v->tier[t].sound ? 0 : 1;
}

bool almui_alert_group(almui_tier_t t, int choice, cygm_setting_id_t ids[2], int32_t vals[2])
{
    if (t <= ALMUI_T_URGENT_LOW || t >= ALMUI_T_COUNT || choice < 0 || choice >= ALMUI_ALERT_CHOICES) {
        return false;
    }
    ids[0] = almui_tiers[t].sound;
    vals[0] = choice == 0 ? 1 : 0;
    ids[1] = almui_tiers[t].flash;
    vals[1] = 1;
    return true;
}

/* ---- chips ---- */

const int32_t almui_snooze_presets[ALMUI_SNOOZE_PRESETS] = {5, 10, 15, 30, 60};
const int32_t almui_night_presets[ALMUI_NIGHT_PRESETS] = {0, 30, 60, 120};

void almui_chips_build(const int32_t *presets, int n, int32_t current, void (*label)(int32_t v, char *buf, size_t n),
                       almui_chips_t *out)
{
    memset(out, 0, sizeof(*out));
    out->selected = -1;
    bool placed = false;
    for (int i = 0; i < n && out->n < ALMUI_CHIPS_MAX; i++) {
        if (!placed && current < presets[i]) {
            out->value[out->n++] = current;
            placed = true;
        }
        if (presets[i] == current) {
            placed = true;
        }
        if (out->n < ALMUI_CHIPS_MAX) {
            out->value[out->n++] = presets[i];
        }
    }
    if (!placed && out->n < ALMUI_CHIPS_MAX) {
        out->value[out->n++] = current;
    }
    for (int i = 0; i < out->n; i++) {
        label(out->value[i], out->label[i], sizeof(out->label[i]));
        if (out->value[i] == current) {
            out->selected = (int8_t)i;
        }
    }
}

/* ---- No data, Predicted low ---- */

/* The stepper shows at most 127 characters of its live line: every branch below stays well under that. */

void almui_gap_sentence(const almui_vals_t *v, int32_t draft_min, char *buf, size_t n)
{
    if (!v->gap_on) {
        snprintf(buf, n, "No data is off: nothing alerts when readings stop.");
        return;
    }
    char a[16], b[16];
    almui_minutes_label(draft_min, a, sizeof(a));
    if (!almui_quiet_effective(v) || (v->gap_night > 0 && v->gap_night <= draft_min)) {
        snprintf(buf, n, "You will hear this after %s without a reading.", a);
    } else if (v->gap_night == 0) {
        snprintf(buf, n, "You will hear this after %s without a reading.\nIn quiet hours it shows on screen only.", a);
    } else {
        almui_minutes_label(v->gap_night, b, sizeof(b));
        snprintf(buf, n, "You will hear this after %s without a reading.\nIn quiet hours it sounds after %s; before "
                 "that it shows on screen only.", a, b);
    }
}

void almui_predict_sentence(const almui_vals_t *v, int32_t draft_min, char *buf, size_t n)
{
    if (!v->predict_on) {
        snprintf(buf, n, "Predicted low is off.");
        return;
    }
    char g[24], a[16];
    almui_fmt_mgdl(v->tier[ALMUI_T_URGENT_LOW].mgdl, v->mmol, g, sizeof(g));
    almui_minutes_label(draft_min, a, sizeof(a));
    /* The level ends the first line so the value and its unit never part. */
    if (!v->predict_sound) {
        snprintf(buf, n, "When readings look set to reach %s\nwithin %s, this shows on screen, with no sound.", g, a);
    } else if (almui_quiet_effective(v)) {
        snprintf(buf, n, "When readings look set to reach %s\nwithin %s, you will hear this. In quiet hours it shows "
                 "on screen only.", g, a);
    } else {
        snprintf(buf, n, "When readings look set to reach %s\nwithin %s, you will hear this.", g, a);
    }
}

const char almui_predict_info[] = "It has its own sound, apart from Low's, and alerts even when Low is off.";

int8_t almui_predict_alert_selected(const almui_vals_t *v)
{
    return v->predict_sound ? 0 : 1;
}

/* ---- quiet hours ---- */

const char *almui_night_title(int i)
{
    static const char *const titles[ALMUI_NIGHT_ROWS] = {"Urgent low", "Low, High, Urgent high, Predicted low",
                                                         "No data"};
    return titles[i < 0 ? 0 : i >= ALMUI_NIGHT_ROWS ? ALMUI_NIGHT_ROWS - 1 : i];
}

void almui_night_row(const almui_vals_t *v, int i, const char **title, char *value, size_t n)
{
    *title = almui_night_title(i);
    switch (i) {
    case 0:
        snprintf(value, n, "Always sounds");
        break;
    case 1: {
        /* No sound for any of them; one that sounds with its screen off shows nothing at all. */
        char dark[48] = "";
        for (int t = ALMUI_T_LOW; t < ALMUI_T_COUNT; t++) {
            if (v->tier[t].on && v->tier[t].sound && !v->tier[t].flash) {
                const size_t used = strlen(dark);
                snprintf(dark + used, sizeof(dark) - used, "%s%s", used ? ", " : "", almui_tiers[t].name);
            }
        }
        if (dark[0]) {
            snprintf(value, n, "On screen only; nothing at night for %s", dark);
        } else {
            snprintf(value, n, "On screen only");
        }
        break;
    }
    default: {
        if (!v->gap_on) {
            snprintf(value, n, "Off");
        } else if (v->gap_night == 0) {
            snprintf(value, n, "On screen only");
        } else {
            char a[16];
            almui_minutes_label(v->gap_night, a, sizeof(a));
            snprintf(value, n, "Sounds once data has been missing for %s", a);
        }
        break;
    }
    }
}

void almui_quiet_req(int32_t saved, almui_quiet_req_t *r)
{
    r->step = ALMUI_QUIET_STEP;
    r->fast = ALMUI_QUIET_FAST;
    r->min = 0;
    r->max = saved > ALMUI_QUIET_LAST ? saved : ALMUI_QUIET_LAST;
}

void almui_quiet_sentence(const almui_vals_t *v, int which, int32_t draft, almui_minutes_fn fmt, char *buf, size_t n)
{
    const int32_t a = which == 0 ? draft : v->quiet_start, b = which == 0 ? v->quiet_end : draft;
    char ta[16], tb[16];
    fmt(a, v->h24, ta, sizeof(ta));
    fmt(b, v->h24, tb, sizeof(tb));
    const char *off = v->quiet_on ? "" : "Quiet hours are off.\n";
    if (a == b) {
        snprintf(buf, n, "%sStart and end are the same, so quiet hours have no effect.", off);
    } else if (!v->quiet_on) {
        snprintf(buf, n, "%sWhen on they run from %s to %s.", off, ta, tb);
    } else {
        snprintf(buf, n, "Quiet hours run from %s to %s.", ta, tb);
    }
}

/* ---- Sound and repeat ---- */

int32_t almui_louder_floor(const almui_vals_t *v, almui_tier_t *loudest)
{
    int32_t top = 0;
    almui_tier_t who = ALMUI_T_COUNT;
    for (int t = ALMUI_T_LOW; t < ALMUI_T_COUNT; t++) {
        const almui_tier_vals_t *tv = &v->tier[t];
        if (tv->on && tv->sound && tv->volume > top) {
            top = tv->volume;
            who = (almui_tier_t)t;
        }
    }
    if (loudest) {
        *loudest = who;
    }
    const int32_t floor10 = (top + 9) / 10 * 10;
    return floor10 < 10 ? 10 : floor10;
}

bool almui_louder_unheard(const almui_vals_t *v)
{
    if (!v->esc_on || v->esc_step < ALMUI_TONE_CAP_MIN) {
        return false;
    }
    for (int t = ALMUI_T_LOW; t < ALMUI_T_COUNT; t++) {
        const almui_tier_vals_t *tv = &v->tier[t];
        if (tv->on && tv->sound && tv->keep) {
            return false;
        }
    }
    return true;
}

void almui_louder_row(const almui_vals_t *v, char *buf, size_t n)
{
    almui_tier_t loudest;
    almui_louder_floor(v, &loudest);
    if (!v->esc_on) {
        snprintf(buf, n, "Off");
    } else if (loudest != ALMUI_T_COUNT && v->esc_max < v->tier[loudest].volume) {
        snprintf(buf, n, "On, but %s gets quieter", almui_tiers[loudest].name);
    } else if (almui_louder_unheard(v)) {
        snprintf(buf, n, "On, but tones stop first");
    } else {
        char a[16];
        almui_minutes_label(v->esc_step, a, sizeof(a));
        snprintf(buf, n, "On, up to %ld%%, every %s", (long)v->esc_max, a);
    }
}

void almui_louder_sentence(const almui_vals_t *v, int32_t draft_pct, char *buf, size_t n)
{
    almui_tier_t loudest;
    almui_louder_floor(v, &loudest);
    char a[16];
    almui_minutes_label(v->esc_step, a, sizeof(a));
    if (!v->esc_on) {
        snprintf(buf, n, "Louder if ignored is off: each alarm keeps its own volume.");
    } else if (loudest != ALMUI_T_COUNT && draft_pct < v->tier[loudest].volume) {
        snprintf(buf, n, "%s plays at %ld%%. A lower value makes loud alarms quieter.", almui_tiers[loudest].name,
                 (long)v->tier[loudest].volume);
    } else if (almui_louder_unheard(v)) {
        snprintf(buf, n, "Tones stop after %d min, before the first step, unless an alarm keeps sounding.",
                 ALMUI_TONE_CAP_MIN);
    } else {
        snprintf(buf, n, "Every %s unanswered, a tone gets %d%% louder, up to %ld%%.", a, ALMUI_LOUDER_STEP_PCT,
                 (long)draft_pct);
    }
}

void almui_unattended_title(char *buf, size_t n)
{
    char a[16];
    almui_minutes_label(ALMUI_UNATTENDED_MIN, a, sizeof(a));
    snprintf(buf, n, "Snooze itself after %s unanswered", a);
}

/* ---- first-run step 7 ---- */

bool almui_only_urgent_low(const almui_vals_t *v)
{
    return !almui_tier_alerting(v, ALMUI_T_LOW) && !almui_tier_alerting(v, ALMUI_T_HIGH) &&
           !almui_tier_alerting(v, ALMUI_T_URGENT_HIGH) && !v->gap_on && !v->predict_on;
}

const char almui_only_urgent_low_text[] =
    "Only the urgent low will alert. You will see readings, but nothing else will alert.";

int almui_all_on_group(cygm_setting_id_t ids[ALMUI_ALL_ON_MAX], int32_t vals[ALMUI_ALL_ON_MAX])
{
    static const cygm_setting_id_t on_ids[ALMUI_ALL_ON_MAX] = {
        CYGM_SETTING_ALARM_LOW_ON,          CYGM_SETTING_ALARM_LOW_FLASH,         CYGM_SETTING_ALARM_HIGH_ON,
        CYGM_SETTING_ALARM_HIGH_FLASH,      CYGM_SETTING_ALARM_URGENT_HIGH_ON,    CYGM_SETTING_ALARM_URGENT_HIGH_FLASH,
        CYGM_SETTING_ALARM_GAP_ON,          CYGM_SETTING_ALARM_PREDICT_ON,
    };
    for (int i = 0; i < ALMUI_ALL_ON_MAX; i++) {
        ids[i] = on_ids[i];
        vals[i] = 1;
    }
    return ALMUI_ALL_ON_MAX;
}

/* ---- first-run steps 7 and 8 ---- */

bool almui_review_factory(const almui_vals_t *v)
{
    almui_vals_t f;
    almui_vals_defaults(&f);
    if (v->tier[ALMUI_T_URGENT_LOW].mgdl != f.tier[ALMUI_T_URGENT_LOW].mgdl) {
        return false;
    }
    for (int t = ALMUI_T_LOW; t < ALMUI_T_COUNT; t++) {
        const almui_tier_vals_t *a = &v->tier[t], *b = &f.tier[t];
        if (a->on != b->on || a->mgdl != b->mgdl || a->sound != b->sound || a->volume != b->volume) {
            return false;
        }
    }
    return v->gap_on == f.gap_on && v->gap_min == f.gap_min && v->gap_night == f.gap_night;
}

void almui_review_intro(const almui_vals_t *v, char *buf, size_t n)
{
    /* One line over the tiles (about 60 characters at 14 px), or the eight tiles no longer fit. */
    if (almui_review_factory(v)) {
        snprintf(buf, n, "Factory values, not advice. Tap a tile to change one.");
    } else {
        snprintf(buf, n, "Your own settings, not advice. Tap a tile to change one.");
    }
}

void almui_practice_snooze_text(const almui_vals_t *v, char *buf, size_t n)
{
    const long urgent = v->snooze_min < 30 ? (long)v->snooze_min : 30;
    snprintf(buf, n,
             "Snooze silences an alarm for the snooze length:\n%ld min now, an urgent low at most %ld min.\n"
             "Holding the alarm pauses an urgent low for 15 min. If the reading is still low when the time is up, "
             "it sounds again.",
             (long)v->snooze_min, urgent);
}

void almui_practice_nodata_text(const almui_vals_t *v, char *buf, size_t n)
{
    if (!v->gap_on) {
        snprintf(buf, n, "The No data alarm is off. It can be switched on under Alarms, No data.");
        return;
    }
    snprintf(buf, n,
             "When no reading has arrived for %ld min, the alarm screen says No data and gives the likely cause, "
             "and the No data tone plays. The No data alarm sounds again every 10 min until it is paused.",
             (long)v->gap_min);
}
