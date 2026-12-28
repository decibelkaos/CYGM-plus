/*
 * The settings root's status lines as text (scr_settings_text.h). Pure C: built into the firmware and the
 * host tests alike.
 */
#include "scr_settings_text.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "kit_logic.h"
#include "ui_age.h"

/* The longest place line kept with its offset: "Kaiserslautern, UTC+01:00" (25) fits the tile; the
 * capitals and digits of the offset make the line wider than its count suggests. */
#define SCR_TILE_PLACE_CHARS 25
/* The longest alarms line: the simulator checks every combination of states on the tile at this length
 * ("Off: Low, High, Urgent high" and "Off: No data, Predicted low", 27, fit). */
#define SCR_TILE_ALARM_CHARS 27

static void tier(char *out, size_t n, bool on, int32_t mgdl, bool mmol)
{
    if (on) {
        kit_fmt_glucose((int)mgdl, mmol, out, n);
    } else {
        snprintf(out, n, "Off");
    }
}

void scr_text_alarms(char *out, size_t n, int32_t urgent_low, bool low_on, int32_t low, bool high_on, int32_t high,
                     bool urgent_high_on, int32_t urgent_high, bool mmol)
{
    char ul[12], lo[12], hi[12], uh[12];
    tier(ul, sizeof(ul), true, urgent_low, mmol);
    tier(lo, sizeof(lo), low_on, low, mmol);
    tier(hi, sizeof(hi), high_on, high, mmol);
    tier(uh, sizeof(uh), urgent_high_on, urgent_high, mmol);
    snprintf(out, n, "Urgent low %s, Low %s, High %s, Urgent high %s", ul, lo, hi, uh);
}

void scr_text_wifi(char *out, size_t n, const char *state, const char *signal)
{
    if (!signal || !signal[0]) {
        snprintf(out, n, "%s", state ? state : "");
        return;
    }
    /* The Wi-Fi screen's word starts a line there; here it is mid-line. */
    char s[16];
    snprintf(s, sizeof(s), "%s", signal);
    s[0] = (char)tolower((unsigned char)s[0]);
    snprintf(out, n, "%s, %s signal", state ? state : "", s);
}

void scr_text_system(char *out, size_t n, int major, int minor, int patch, const char *stage)
{
    snprintf(out, n, "Version %d.%d.%d %s", major, minor, patch, stage ? stage : "");
}

/* ---- the alarms: one reading, two wordings (the root's tile, the home chip) ---- */

static const char *const k_item[SCR_AL_ITEMS] = {"Low", "High", "Urgent high", "No data", "Predicted low"};
/* The words for each state that is not on, in the order a mixed line counts them. */
static const char *const k_kind[] = {"", "Off", "Screen only", "No sound or screen"};
static const char *const k_kind_lc[] = {"", "off", "screen only", "no sound or screen"};

void scr_alarm_tile_from(const almui_vals_t *v, scr_alarm_tile_t *a)
{
    static const almui_tier_t k_tier[3] = {ALMUI_T_LOW, ALMUI_T_HIGH, ALMUI_T_URGENT_HIGH};
    memset(a, 0, sizeof(*a));
    a->low = v->tier[ALMUI_T_LOW].mgdl;
    a->high = v->tier[ALMUI_T_HIGH].mgdl;
    a->mmol = v->mmol;
    a->quiet = almui_quiet_effective(v);
    for (int i = 0; i < 3; i++) {
        switch (almui_tier_state(v, k_tier[i])) {
        case ALMUI_ST_OFF: a->state[i] = SCR_AL_OFF; break;
        case ALMUI_ST_SCREEN_ONLY: a->state[i] = SCR_AL_SCREEN_ONLY; break;
        case ALMUI_ST_NOTHING: a->state[i] = SCR_AL_NOTHING; break;
        default: a->state[i] = SCR_AL_ON; break;   /* on, and on with quiet hours: a schedule, not a silence */
        }
    }
    a->state[SCR_AL_NO_DATA] = v->gap_on ? SCR_AL_ON : SCR_AL_OFF;
    /* check_predictive(): Predicted low sounds with its own sound and shows on screen without it. */
    a->state[SCR_AL_PREDICTED] = !v->predict_on     ? SCR_AL_OFF
                                 : !v->predict_sound ? SCR_AL_SCREEN_ONLY
                                                     : SCR_AL_ON;
}

typedef struct {
    int count[4];        /* by scr_al_state_t */
    int total;           /* alarms not on */
    int kinds;           /* states other than on that occur */
    int kind;            /* the one such state, when kinds == 1 */
    int first;           /* the first alarm not on */
} al_sum_t;

static void sum_of(const scr_alarm_tile_t *a, al_sum_t *s)
{
    memset(s, 0, sizeof(*s));
    s->first = -1;
    for (int i = 0; i < SCR_AL_ITEMS; i++) {
        const int st = a->state[i] < 4 ? a->state[i] : SCR_AL_OFF;
        if (st == SCR_AL_ON) {
            continue;
        }
        s->kinds += s->count[st]++ == 0;
        s->kind = st;
        s->total++;
        if (s->first < 0) {
            s->first = i;
        }
    }
}

/* "Low, Urgent high": the alarms in state st. */
static void names_in(const scr_alarm_tile_t *a, int st, char *out, size_t n)
{
    out[0] = '\0';
    for (int i = 0; i < SCR_AL_ITEMS; i++) {
        if (a->state[i] == st) {
            const size_t len = strlen(out);
            snprintf(out + len, n - len, "%s%s", len ? ", " : "", k_item[i]);
        }
    }
}

/* "1 off, 2 screen only": each state that occurs, counted. */
static void counts(const al_sum_t *s, char *out, size_t n)
{
    out[0] = '\0';
    for (int st = SCR_AL_OFF; st <= SCR_AL_NOTHING; st++) {
        if (s->count[st]) {
            const size_t len = strlen(out);
            snprintf(out + len, n - len, "%s%d %s", len ? ", " : "", s->count[st], k_kind_lc[st]);
        }
    }
}

bool scr_tile_alarms(char *out, size_t n, const scr_alarm_tile_t *a)
{
    al_sum_t s;
    sum_of(a, &s);
    if (s.total == 0) {
        if (a->quiet) {
            snprintf(out, n, "All on, quiet hours on");
        } else {
            char lo[12], hi[12];
            kit_fmt_glucose((int)a->low, a->mmol, lo, sizeof(lo));
            kit_fmt_glucose((int)a->high, a->mmol, hi, sizeof(hi));
            snprintf(out, n, "All on, Low %s, High %s", lo, hi);
        }
        return false;
    }
    char line[96], list[64];
    if (s.kinds == 1) {
        names_in(a, s.kind, list, sizeof(list));
        snprintf(line, sizeof(line), "%s: %s", k_kind[s.kind], list);
        if (strlen(line) <= SCR_TILE_ALARM_CHARS) {
            snprintf(out, n, "%s", line);
            return true;
        }
    }
    counts(&s, line, sizeof(line));
    if (strlen(line) <= SCR_TILE_ALARM_CHARS) {
        snprintf(out, n, "%s", line);
    } else {
        snprintf(out, n, "%d alarms not sounding", s.total);
    }
    return true;
}

bool scr_chip_alarms(char *lng, size_t ln, char *shrt, size_t sn, const scr_alarm_tile_t *a)
{
    al_sum_t s;
    sum_of(a, &s);
    lng[0] = shrt[0] = '\0';
    if (s.total == 0) {
        return false;
    }
    char c[64];
    counts(&s, c, sizeof(c));
    if (s.kinds == 1) {
        /* "2 alarms off", "1 alarm: no sound or screen" */
        const bool colon = s.kind == SCR_AL_NOTHING;
        snprintf(shrt, sn, "%d alarm%s%s %s", s.total, s.total == 1 ? "" : "s", colon ? ":" : "", k_kind_lc[s.kind]);
        if (s.total == 1) {
            /* "Urgent high alarm: no sound or screen" is wider than the home slot: the name stands alone */
            snprintf(lng, ln, "%s%s %s", k_item[s.first], colon ? ":" : " alarm", k_kind_lc[s.kind]);
        } else {
            snprintf(lng, ln, "%s", shrt);
        }
    } else {
        snprintf(lng, ln, "Alarms: %s", c);
        snprintf(shrt, sn, "%d alarms not sounding", s.total);
    }
    return true;
}

static void percent_label(int32_t v, char *buf, size_t n)
{
    snprintf(buf, n, "%ld%%", (long)v);
}

void scr_voice_chips(int32_t current, almui_chips_t *out)
{
    static const int32_t k_presets[] = {20, 40, 60, 80, 100};
    almui_chips_build(k_presets, (int)(sizeof(k_presets) / sizeof(k_presets[0])), current, percent_label, out);
}

void scr_tile_display(char *out, size_t n, int32_t brightness, bool night, int32_t night_level, bool mmol,
                      bool turned_over)
{
    const char *u = mmol ? "mmol/L" : "mg/dL";
    if (night) {
        snprintf(out, n, "Night mode, %ld%%, %s", (long)night_level, u);
    } else if (turned_over) {
        /* "Brightness 100%, mmol/L, turned over" is wider than the tile: the word Brightness goes */
        snprintf(out, n, "%ld%%, %s, turned over", (long)brightness, u);
    } else {
        snprintf(out, n, "Brightness %ld%%, %s", (long)brightness, u);
    }
}

void scr_text_display(char *out, size_t n, int32_t brightness, bool night, int32_t night_level, bool weather_card)
{
    const char *layout = weather_card ? "Weather card" : "Chart";
    if (night) {
        snprintf(out, n, "Night mode, %ld%%, %s", (long)night_level, layout);
    } else {
        snprintf(out, n, "Brightness %ld%%, %s", (long)brightness, layout);
    }
}

bool scr_tile_source(char *out, size_t n, scr_src_state_t state, const char *service, int age_s)
{
    const char *s = service && service[0] ? service : "Glucose service";
    switch (state) {
    case SCR_SRC_NOT_SET_UP:
        snprintf(out, n, "Not set up");
        return true;
    case SCR_SRC_SIGNED_OUT:
        /* The service's name does not fit beside it ("Not signed in: Dexcom Share" is cut). */
        snprintf(out, n, "Not signed in");
        return true;
    case SCR_SRC_WAITING:
        snprintf(out, n, "%s, no data yet", s);
        return false;
    case SCR_SRC_READING: {
        /* Coarser than the home screen's age: whole minutes, hours or days, so the line keeps to a tile. */
        const int min = age_s < 0 ? 0 : age_s / 60;
        if (min < 1) {
            snprintf(out, n, "%s, just now", s);
        } else if (min < 60) {
            snprintf(out, n, "%s, %d min ago", s, min);
        } else if (min < 24 * 60) {
            snprintf(out, n, "%s, %d h ago", s, min / 60);
        } else {
            const int d = min / (24 * 60);
            snprintf(out, n, "%s, %d %s ago", s, d, d == 1 ? "day" : "days");
        }
        return false;
    }
    default:
        snprintf(out, n, "Checking");
        return false;
    }
}

void scr_tile_place(char *out, size_t n, const char *place, const char *zone_city, const char *offset)
{
    char what[64] = "";
    if (place && place[0]) {
        snprintf(what, sizeof(what), "%s", place);
        char *comma = strchr(what, ',');
        if (comma) {
            *comma = '\0';
        }
    } else if (zone_city && zone_city[0]) {
        snprintf(what, sizeof(what), "%s", zone_city);
    }
    if (!what[0]) {
        snprintf(out, n, "Not set");
    } else if (offset && offset[0] && strlen(what) + 2 + strlen(offset) <= SCR_TILE_PLACE_CHARS) {
        snprintf(out, n, "%s, %s", what, offset);
    } else {
        snprintf(out, n, "%s", what);
    }
}

/* ---- firmware updates ---- */

static const char *const k_upd_reason[] = {
    [CYGM_UPD_R_NONE] = "The update did not finish.",
    [CYGM_UPD_R_NO_NETWORK] = "No network connection. Try again in a minute.",
    [CYGM_UPD_R_NO_TIME] = "The clock is not set yet. Try again in a minute.",
    [CYGM_UPD_R_BUSY] = "Busy with an alarm or a sign-in. Try again later.",
    [CYGM_UPD_R_MANIFEST] = "Could not reach cygm.me.",
    [CYGM_UPD_R_MANIFEST_BAD] = "The update list from cygm.me could not be read.",
    [CYGM_UPD_R_URL_REFUSED] = "The update was not on cygm.me, so it was refused.",
    [CYGM_UPD_R_DOWNLOAD] = "The download stopped.",
    [CYGM_UPD_R_IMAGE_BAD] = "The file was not a CYGM+ update.",
    [CYGM_UPD_R_VOICE] = "Voice files could not be written.",
    [CYGM_UPD_R_FLASH] = "The update could not be written to memory.",
    [CYGM_UPD_R_MEMORY] = "The unit was low on memory. Try again later.",
};
_Static_assert(sizeof(k_upd_reason) / sizeof(k_upd_reason[0]) == CYGM_UPD_R_MEMORY + 1,
               "a sentence for every update reason");

const char *scr_text_update_reason(uint8_t reason)
{
    return reason < sizeof(k_upd_reason) / sizeof(k_upd_reason[0]) ? k_upd_reason[reason]
                                                                    : k_upd_reason[CYGM_UPD_R_NONE];
}

static unsigned upd_percent(const cygm_update_status_t *s)
{
    return s->percent > 100 ? 100u : s->percent;
}

void scr_text_update_state(const cygm_update_status_t *s, char *out, size_t n)
{
    switch (s->state) {
    case CYGM_UPD_IDLE:
        snprintf(out, n, "%s", s->checked_at ? "Check for a new version" : "Not checked yet");
        break;
    case CYGM_UPD_CHECKING: snprintf(out, n, "Checking"); break;
    case CYGM_UPD_UP_TO_DATE: snprintf(out, n, "Up to date"); break;
    case CYGM_UPD_AVAILABLE:
        if (s->version[0]) {
            snprintf(out, n, "%.*s available", (int)sizeof(s->version), s->version);
        } else {
            snprintf(out, n, "New version available");
        }
        break;
    case CYGM_UPD_DOWNLOADING: snprintf(out, n, "Downloading %u%%", upd_percent(s)); break;
    case CYGM_UPD_WRITING_VOICE: snprintf(out, n, "Updating voice %u%%", upd_percent(s)); break;
    case CYGM_UPD_READY: snprintf(out, n, "Restarting"); break;
    default: snprintf(out, n, "Problem"); break;   /* FAILED, and a state this build does not know */
    }
}

void scr_text_update_line(const cygm_update_status_t *s, char *out, size_t n)
{
    switch (s->state) {
    case CYGM_UPD_CHECKING: snprintf(out, n, "Checking cygm.me for a new version."); break;
    case CYGM_UPD_UP_TO_DATE: snprintf(out, n, "This is the newest version."); break;
    case CYGM_UPD_AVAILABLE: {
        /* The fields are display only and may be empty; the brackets hold what there is. */
        char v[sizeof(s->version) + 1], st[sizeof(s->stage) + 1], d[sizeof(s->date) + 1], meta[40];
        snprintf(v, sizeof(v), "%.*s", (int)sizeof(s->version), s->version);
        snprintf(st, sizeof(st), "%.*s", (int)sizeof(s->stage), s->stage);
        snprintf(d, sizeof(d), "%.*s", (int)sizeof(s->date), s->date);
        if (st[0] && d[0]) {
            snprintf(meta, sizeof(meta), " (%s, %s)", st, d);
        } else if (st[0] || d[0]) {
            snprintf(meta, sizeof(meta), " (%s)", st[0] ? st : d);
        } else {
            meta[0] = '\0';
        }
        snprintf(out, n, "%s%s%s is ready to install. The unit restarts when it is done. Keep it plugged in.",
                 v[0] ? "Version " : "A new version", v, meta);
        break;
    }
    case CYGM_UPD_DOWNLOADING:
    case CYGM_UPD_WRITING_VOICE:
        snprintf(out, n, "Keep the unit plugged in. It restarts when it is done.");
        break;
    case CYGM_UPD_READY:
        snprintf(out, n, "Done. The unit restarts now and is back in about ten seconds.");
        break;
    case CYGM_UPD_FAILED: snprintf(out, n, "%s", scr_text_update_reason(s->reason)); break;
    default: snprintf(out, n, "%s", ""); break;
    }
}

void scr_text_update_installed(char *out, size_t n, int major, int minor, int patch, const char *stage,
                               time_t checked_at, time_t now)
{
    char ago[40] = "";
    if (!checked_at) {
        snprintf(ago, sizeof(ago), ", not checked yet");
    } else if (now) {
        char a[24];
        const time_t age = now > checked_at ? now - checked_at : 0;
        ui_fmt_ago(age > 0x7FFFFFFF ? 0x7FFFFFFF : (int)age, false, a, sizeof(a));
        snprintf(ago, sizeof(ago), ", checked %s", a);
    }
    snprintf(out, n, "%d.%d.%d%s%s%s", major, minor, patch, stage && stage[0] ? " " : "", stage ? stage : "", ago);
}

void scr_text_update_refused(char *out, size_t n, bool alarm_active, bool time_valid, bool wifi_up)
{
    if (alarm_active) {
        snprintf(out, n, "Not started: an alarm is on.");
    } else if (!time_valid) {
        snprintf(out, n, "Not started: the clock is not set yet.");
    } else if (!wifi_up) {
        snprintf(out, n, "Not started: no Wi-Fi connection.");
    } else {
        snprintf(out, n, "Not started. Try again in a minute.");
    }
}

/* ---- the memory card ---- */

/* "1,204": a count with thousands separators. */
static void count_text(uint32_t v, char *out, size_t n)
{
    char d[16];
    const int len = snprintf(d, sizeof(d), "%lu", (unsigned long)v);
    char t[24];
    size_t j = 0;
    for (int i = 0; i < len; i++) {
        if (i && (len - i) % 3 == 0) {
            t[j++] = ',';
        }
        t[j++] = d[i];
    }
    t[j] = '\0';
    snprintf(out, n, "%s", t);
}

void scr_text_sd_size(uint32_t mb, char *out, size_t n)
{
    if (mb < 1024) {
        char c[16];
        count_text(mb, c, sizeof(c));
        snprintf(out, n, "%s MB", c);
        return;
    }
    const uint64_t tenths = ((uint64_t)mb * 10 + 512) / 1024;
    char c[24];
    count_text((uint32_t)(tenths / 10), c, sizeof(c));
    snprintf(out, n, "%s.%u GB", c, (unsigned)(tenths % 10));
}

static bool sd_mounted(const cygm_sd_status_t *s) { return s->state == CYGM_SD_MOUNTED; }

/* The words for a card that is not mounted. */
static const char *sd_state_words(uint8_t state)
{
    switch (state) {
    case CYGM_SD_NEEDS_FORMAT: return "Needs formatting";
    case CYGM_SD_UNUSABLE: return "Card not working";
    case CYGM_SD_SUSPENDED: return "Card stopped responding";
    case CYGM_SD_FORMATTING: return "Formatting the card";
    default: return "No card";
    }
}

void scr_text_sd_row(const cygm_sd_status_t *s, char *out, size_t n)
{
    if (!sd_mounted(s)) {
        snprintf(out, n, "%s", sd_state_words(s->state));
    } else if (!s->logging) {
        snprintf(out, n, "Card fitted, saving is off");
    } else if (s->free_mb) {
        char f[24];
        scr_text_sd_size(s->free_mb, f, sizeof(f));
        snprintf(out, n, "Saving readings, %s free", f);
    } else {
        snprintf(out, n, "Saving readings");
    }
}

void scr_text_sd_card(const cygm_sd_status_t *s, char *out, size_t n)
{
    if (!sd_mounted(s)) {
        snprintf(out, n, "%s", sd_state_words(s->state));
        return;
    }
    if (!s->total_mb) {
        snprintf(out, n, "Fitted");
        return;
    }
    char t[24], f[24];
    scr_text_sd_size(s->total_mb, t, sizeof(t));
    if (s->free_mb) {
        scr_text_sd_size(s->free_mb, f, sizeof(f));
        snprintf(out, n, "%s, %s free", t, f);
    } else {
        snprintf(out, n, "%s", t);
    }
}

void scr_text_sd_saved(const cygm_sd_status_t *s, time_t now, char *out, size_t n)
{
    char saved[48], ago[40] = "", lost[40] = "";
    if (s->rows_saved) {
        char c[16];
        count_text(s->rows_saved, c, sizeof(c));
        snprintf(saved, sizeof(saved), "%s %s", c, s->rows_saved == 1 ? "reading" : "readings");
        if (s->last_save && now) {
            char a[32];
            const time_t age = now > s->last_save ? now - s->last_save : 0;
            ui_fmt_ago(age > 0x7FFFFFFF ? 0x7FFFFFFF : (int)age, false, a, sizeof(a));
            snprintf(ago, sizeof(ago), ", last %s", a);
        }
    } else {
        snprintf(saved, sizeof(saved), "Nothing yet");
    }
    if (s->rows_lost) {
        char c[16];
        count_text(s->rows_lost, c, sizeof(c));
        snprintf(lost, sizeof(lost), ", %s not saved", c);
    }
    const char *since = s->rows_saved ? " since start-up" : "";
    char line[160];
    snprintf(line, sizeof(line), "%s%s%s%s", saved, since, ago, lost);
    if (strlen(line) > SCR_SD_ROW_CHARS) {
        snprintf(line, sizeof(line), "%s%s%s", saved, ago, lost);
    }
    if (strlen(line) > SCR_SD_ROW_CHARS) {
        snprintf(line, sizeof(line), "%s%s", saved, lost);
    }
    snprintf(out, n, "%s", line);
}

void scr_text_sd_days(const cygm_sd_status_t *s, char *out, size_t n)
{
    char c[16];
    count_text(sd_mounted(s) ? s->day_files : 0, c, sizeof(c));
    snprintf(out, n, "%s of up to %d days", c, SCR_SD_KEEP_DAYS);
}

const char *scr_text_sd_problem(const cygm_sd_status_t *s)
{
    switch (s->state) {
    case CYGM_SD_MOUNTED: return "";
    case CYGM_SD_NEEDS_FORMAT: return "This card has no format the device reads. Format it here; it is erased.";
    case CYGM_SD_UNUSABLE: return "This card will not start. Try another card, 32 GB or smaller.";
    case CYGM_SD_SUSPENDED:
        return "The card stopped answering. It may be out, full or locked. The device keeps trying.";
    case CYGM_SD_FORMATTING: return "Formatting the card. Do not remove it. This can take a minute.";
    default: return "Put a microSD card in the slot. It is found within a few minutes.";
    }
}

bool scr_text_sd_can_format(const cygm_sd_status_t *s)
{
    return s->state == CYGM_SD_MOUNTED || s->state == CYGM_SD_NEEDS_FORMAT;
}

const char *scr_text_sd_format_result(uint8_t result)
{
    return result == CYGM_SD_FMT_OK ? "The card is formatted and ready." : "The format did not finish. Try another card.";
}
