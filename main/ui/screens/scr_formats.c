/*
 * Formats: glucose unit, clock, date order, temperature. On Display (the unit) and Time and place (the
 * other three) each is a chips row, as are the home arrangement, the chart range, the night colour and the
 * weather interval; a pick applies at once and raises "<title> changed to <value>." with Undo, as the kit's own
 * rows do. The two-row choice pages remain for the Formats screen, the Glucose data page's unit row and
 * the first-run wizard (step 5), where the four are a proposal, preselected from the chosen place's
 * country, and nothing is stored until a tap on "These are right" stores all four: a wrong unit is the
 * most dangerous default there is. The step has no Skip.
 */
#include "scr_settings.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kit_widgets.h"
#include "scr_settings_text.h"
#include "scr_setup_logic.h"
#include "ui_theme.h"

#define DEG "\xC2\xB0"

typedef struct {
    const char *title;
    cygm_setting_id_t id;
    const char *option[2];   /* the two rows, value 0 then 1 */
    const char *value[2];    /* the status line */
} fmt_t;

static const fmt_t k_fmt[SCR_FMT_KINDS] = {
    {"Glucose units", CYGM_SETTING_DISPLAY_UNITS_MMOL, {"mg/dL", "mmol/L"}, {"mg/dL", "mmol/L"}},
    {"Clock", CYGM_SETTING_DISPLAY_CLOCK_24H, {"12-hour, 2:05 PM", "24-hour, 14:05"}, {"12-hour", "24-hour"}},
    {"Date order", CYGM_SETTING_DISPLAY_DATE_DMY, {"Month first, Nov 5", "Day first, 5 Nov"},
     {"month first", "day first"}},
    {"Temperature", CYGM_SETTING_DISPLAY_TEMP_C, {"Fahrenheit, " DEG "F", "Celsius, " DEG "C"}, {DEG "F", DEG "C"}},
};

static const char k_sample[] = "5.6 mmol/L = 100 mg/dL";

static scr_flow_t s_flow;
static char s_preselected_cc[3];   /* the country whose proposal was confirmed last */

/* The wizard's proposal; while it is active the rows and the choice pages show and change it. */
static struct {
    bool active;
    int32_t v[SCR_FMT_KINDS];
} s_prop;

static int32_t fmt_get(int which)
{
    return s_prop.active ? s_prop.v[which] : scr_get_i(k_fmt[which].id, 0);
}

void scr_format_value(int which, char *buf, size_t n)
{
    if (which < 0 || which >= SCR_FMT_KINDS) {
        buf[0] = '\0';
        return;
    }
    snprintf(buf, n, "%s", k_fmt[which].value[fmt_get(which) ? 1 : 0]);
}

/* ---- the two-row choice pages ---- */

static void choice_value(char *buf, size_t n, void *ctx)
{
    const int which = (int)((uintptr_t)ctx >> 1), v = (int)((uintptr_t)ctx & 1);
    snprintf(buf, n, "%s", (fmt_get(which) != 0) == (v != 0) ? "Selected" : "");
}

static void close_top(void *arg)
{
    (void)arg;
    kit_page_close();
}

/* The setting's name for the log, "?" for an id the schema does not know. */
static const char *fmt_name(int which)
{
    const cygm_setting_desc_t *d = cygm_setting_desc(k_fmt[which].id);
    return d && d->name ? d->name : "?";
}

/* The "<title> changed to <value>." toast the kit raises for its own rows, with the same Undo; ctx is
 * (which << 1) | the value to put back. */
static void choice_undo(void *ctx)
{
    const int which = (int)((uintptr_t)ctx >> 1), v = (int)((uintptr_t)ctx & 1);
    const cygm_set_err_t err = cygm_setting_set_i(k_fmt[which].id, v);
    printf("SETUP format undo %s -> %d%s\n", fmt_name(which), v, err ? " refused" : "");
}

static void choice_toast(void *arg)
{
    const int which = (int)((uintptr_t)arg >> 1), v = (int)((uintptr_t)arg & 1);
    char msg[64];
    snprintf(msg, sizeof(msg), "%s changed to %s.", k_fmt[which].title, k_fmt[which].value[v]);
    kit_page_close();
    kit_toast(msg, choice_undo, (void *)(uintptr_t)((which << 1) | !v));
}

static void choice_pick(void *ctx)
{
    const int which = (int)((uintptr_t)ctx >> 1), v = (int)((uintptr_t)ctx & 1);
    if (s_prop.active) {
        s_prop.v[which] = v;
        printf("SETUP format proposal %s -> %d\n", fmt_name(which), v);
        scr_later(close_top, NULL);
        return;
    }
    const bool same = (fmt_get(which) != 0) == (v != 0);
    const cygm_set_err_t err = cygm_setting_set_i(k_fmt[which].id, v);
    printf("SETUP format %s -> %d%s\n", fmt_name(which), v, err == CYGM_SET_OK ? "" : " refused");
    if (err != CYGM_SET_OK) {
        kit_toast("Could not change that", NULL, NULL);
        return;
    }
    scr_later(same ? close_top : choice_toast, ctx);
}

void scr_format_choice_open(int which)
{
    if (which < 0 || which >= SCR_FMT_KINDS) {
        return;
    }
    lv_obj_t *b = kit_page_open(k_fmt[which].title, NULL);
    if (!b) {
        return;
    }
    for (int v = 0; v < 2; v++) {
        void *ctx = (void *)(uintptr_t)((which << 1) | v);
        kit_row_nav(b, k_fmt[which].option[v], choice_value, choice_pick, ctx);
    }
    if (which == SCR_FMT_UNITS) {
        scr_text(b, k_sample, COLOR_TEXT_GRAY);
        scr_text(b, "Choose the unit your CGM's own app shows. Alarm limits keep their meaning in either unit.",
                 COLOR_TEXT_GRAY);
    }
}

static void row_value(char *buf, size_t n, void *ctx)
{
    scr_format_value((int)(uintptr_t)ctx, buf, n);
    /* A value standing alone starts with a capital, as every other row's does ("Month first"); mid-line,
     * in the summary and the toasts, it stays lower case. */
    if (buf[0] >= 'a' && buf[0] <= 'z') {
        buf[0] = (char)(buf[0] - 'a' + 'A');
    }
}

static void row_open(void *ctx)
{
    scr_format_choice_open((int)(uintptr_t)ctx);
}

void scr_format_rows(lv_obj_t *body)
{
    for (int w = 0; w < SCR_FMT_KINDS; w++) {
        kit_row_nav(body, k_fmt[w].title, row_value, row_open, (void *)(uintptr_t)w);
    }
}

/* ---- chips rows (Display, Time and place) ---- */

typedef struct {
    const char *title;
    cygm_setting_id_t id;
    uint8_t n;
    const char *const *chip;   /* the chips, left to right */
    const char *const *word;   /* the value in the toast */
    /* The toast is "<lead> <word>." when set, else "<title> changed to <word>."; a lead keeps a toast
     * whose title is long to the toast's one line beside Undo ("Weather updates changed to every 30 min."
     * was cut). */
    const char *lead;
    const int8_t *value;       /* the stored value of each chip; NULL: chip i is value i */
} chips_spec_t;

static const char *const k_layout_chip[] = {"Chart", "Weather card"};
static const char *const k_layout_word[] = {"chart", "weather card"};
/* Durations in the settings' one style: "30 min", "1 h", "3 h". */
static const char *const k_range[] = {"3 h", "6 h", "12 h", "24 h"};
static const char *const k_wx[] = {"15 min", "30 min", "1 h"};
/* display.flip: 1 (rotation 270) is the factory way up, so it is the first chip. */
static const char *const k_dir[] = {"Standard", "Turned over"};
static const int8_t k_dir_value[] = {1, 0};
/* display.night_color 0..5 (ui_night_rules.h): Zone is the zone's own colour, dimmed. */
static const char *const k_night_col[] = {"Zone", "Red", "Amber", "Green", "Blue", "White"};

static const chips_spec_t k_chips[SCR_CHIPS_KINDS] = {
    {"Glucose units", CYGM_SETTING_DISPLAY_UNITS_MMOL, 2, k_fmt[SCR_FMT_UNITS].option, k_fmt[SCR_FMT_UNITS].value,
     NULL, NULL},
    {"Clock", CYGM_SETTING_DISPLAY_CLOCK_24H, 2, k_fmt[SCR_FMT_CLOCK].option, k_fmt[SCR_FMT_CLOCK].value, NULL, NULL},
    {"Date order", CYGM_SETTING_DISPLAY_DATE_DMY, 2, k_fmt[SCR_FMT_DATE].option, k_fmt[SCR_FMT_DATE].value, NULL,
     NULL},
    {"Temperature", CYGM_SETTING_DISPLAY_TEMP_C, 2, k_fmt[SCR_FMT_TEMP].option, k_fmt[SCR_FMT_TEMP].value, NULL,
     NULL},
    {"Home arrangement", CYGM_SETTING_DISPLAY_HOME_LAYOUT, 2, k_layout_chip, k_layout_word, "Home shows the", NULL},
    {"Chart range", CYGM_SETTING_DISPLAY_CHART_RANGE, 4, k_range, k_range, NULL, NULL},
    {"Weather updates", CYGM_SETTING_PLACE_WEATHER_MIN, 3, k_wx, k_wx, "Weather updates every", NULL},
    {"Screen direction", CYGM_SETTING_DISPLAY_FLIP, 2, k_dir, k_dir, NULL, k_dir_value},
    /* chips, words and values from scr_voice_chips() when the row is built (a stored 30 adds its chip) */
    {"Spoken weather volume", CYGM_SETTING_SYSTEM_VOICE_VOLUME, 0, NULL, NULL, NULL, NULL},
    {"Night colour", CYGM_SETTING_DISPLAY_NIGHT_COLOR, 6, k_night_col, k_night_col, NULL, NULL},
};

/* The spoken weather volume's chips, built with its row. */
static almui_chips_t s_voice;
static const char *s_voice_labels[ALMUI_CHIPS_MAX];

static int chips_n(int which)
{
    return which == SCR_CHIPS_VOICE ? s_voice.n : k_chips[which].n;
}

/* The chip's words in the toast. */
static const char *word_of(int which, uint8_t i)
{
    return which == SCR_CHIPS_VOICE ? s_voice.label[i] : k_chips[which].word[i];
}

#define CHIPS_UNREAD INT32_MIN
#define CHIPS_FOLLOW_MS 250

/* The row of each kind on screen now; NULL once it is deleted. */
static lv_obj_t *s_chips_row[SCR_CHIPS_KINDS];
/* The stored value at the last read of each kind (CHIPS_UNREAD: the cache has not answered yet). The
 * follow lights a chip only when this changes, so a pick the service has not applied yet is not undone
 * by an unrelated change. */
static int32_t s_chips_seen[SCR_CHIPS_KINDS];
static lv_timer_t *s_chips_timer;
static uint32_t s_chips_seq;
/* A row on a first-run page: a pick stores as the wizard's own rows do, with no toast. */
static bool s_chips_quiet[SCR_CHIPS_KINDS];

static int32_t value_of(int which, uint8_t i)
{
    if (which == SCR_CHIPS_VOICE) {
        return s_voice.value[i];
    }
    return k_chips[which].value ? k_chips[which].value[i] : i;
}

/* The chip of stored value v, -1 when it is none of them. */
static int8_t chip_of(int which, int32_t v)
{
    for (int i = 0; i < chips_n(which); i++) {
        if (value_of(which, (uint8_t)i) == v) {
            return (int8_t)i;
        }
    }
    return -1;
}

/* Lights the chip of the stored value whenever it changes (an Undo, a tap on the home screen, a reset),
 * and once the cache answers for a row it could not read when it was built. */
static void chips_follow(lv_timer_t *t)
{
    (void)t;
    const uint32_t seq = cygm_settings_seq();
    bool unread = false;
    for (int w = 0; w < SCR_CHIPS_KINDS; w++) {
        unread |= s_chips_row[w] && s_chips_seen[w] == CHIPS_UNREAD;
    }
    if (seq == s_chips_seq && !unread) {
        return;
    }
    bool all = true;
    for (int w = 0; w < SCR_CHIPS_KINDS; w++) {
        int32_t v;
        if (!s_chips_row[w]) {
            continue;
        }
        if (!cygm_setting_get_i(k_chips[w].id, &v)) {
            all = false;
        } else if (v != s_chips_seen[w]) {
            s_chips_seen[w] = v;
            kit_chips_select(s_chips_row[w], chip_of(w, v));
        }
    }
    if (all) {
        s_chips_seq = seq;
    }
}

static void chips_gone(lv_event_t *e)
{
    const int which = (int)(uintptr_t)lv_event_get_user_data(e);
    if (s_chips_row[which] == lv_event_get_target(e)) {
        s_chips_row[which] = NULL;
    }
    for (int w = 0; w < SCR_CHIPS_KINDS; w++) {
        if (s_chips_row[w]) {
            return;
        }
    }
    if (s_chips_timer) {
        lv_timer_del(s_chips_timer);
        s_chips_timer = NULL;
    }
}

/* ctx is (which << 8) | the value to put back. */
static void chips_undo(void *ctx)
{
    const int which = (int)((uintptr_t)ctx >> 8), v = (int)((uintptr_t)ctx & 0xFF);
    const cygm_set_err_t err = cygm_setting_set_i(k_chips[which].id, v);
    if (err == CYGM_SET_OK) {
        kit_chips_select(s_chips_row[which], chip_of(which, v));
    }
    printf("SETUP chips undo %s -> %d%s\n", k_chips[which].title, v, err == CYGM_SET_OK ? "" : " refused");
}

/* Writes chip i of a kind; true when it is the stored value now or will be once applied. Nothing is
 * written while the stored value cannot be read: the Undo would put back a guess. */
static bool chips_write(int which, uint8_t i)
{
    const chips_spec_t *c = &k_chips[which];
    int32_t before;
    if (!cygm_setting_get_i(c->id, &before)) {
        printf("SETUP chips %s: cache busy, nothing written\n", c->title);
        kit_toast("Could not change that", NULL, NULL);
        return false;
    }
    const int32_t v = value_of(which, i);
    if (v == before) {
        return true;
    }
    const cygm_set_err_t err = cygm_setting_set_i(c->id, v);
    printf("SETUP chips %s -> %ld%s\n", c->title, (long)v, err == CYGM_SET_OK ? "" : " refused");
    if (err != CYGM_SET_OK) {
        kit_toast(err == CYGM_SET_LOCKED ? "Settings are locked" : "Could not change that", NULL, NULL);
        return false;
    }
    if (s_chips_quiet[which]) {
        return true;
    }
    char msg[64];
    if (c->lead) {
        snprintf(msg, sizeof(msg), "%s %s.", c->lead, word_of(which, i));
    } else {
        snprintf(msg, sizeof(msg), "%s changed to %s.", c->title, word_of(which, i));
    }
    kit_toast(msg, chips_undo, (void *)(uintptr_t)((which << 8) | (int)(before & 0xFF)));
    return true;
}

/* The kit lights the tapped chip only when this returns true; false keeps the lit chip as it was. */
static bool chips_pick(uint8_t i, void *ctx)
{
    return chips_write((int)(uintptr_t)ctx, i);
}

lv_obj_t *scr_chips_row_wizard(lv_obj_t *body, int which)
{
    lv_obj_t *row = scr_chips_row(body, which);
    if (row) {
        s_chips_quiet[which] = true;
    }
    return row;
}

lv_obj_t *scr_chips_row(lv_obj_t *body, int which)
{
    if (which < 0 || which >= SCR_CHIPS_KINDS) {
        return NULL;
    }
    s_chips_quiet[which] = false;
    const chips_spec_t *c = &k_chips[which];
    int32_t v;
    if (!cygm_setting_get_i(c->id, &v)) {
        v = CHIPS_UNREAD;   /* no chip lit until the follow reads it */
    }
    const char *const *labels = c->chip;
    if (which == SCR_CHIPS_VOICE) {
        /* the presets, and the stored value as a chip of its own when it is none of them */
        scr_voice_chips(v == CHIPS_UNREAD ? 100 : v, &s_voice);
        for (int i = 0; i < s_voice.n; i++) {
            s_voice_labels[i] = s_voice.label[i];
        }
        labels = s_voice_labels;
    }
    lv_obj_t *row = kit_row_chips(body, c->title, labels, (uint8_t)chips_n(which), chip_of(which, v), chips_pick,
                                  (void *)(uintptr_t)which);
    if (!row) {
        return NULL;
    }
    s_chips_row[which] = row;
    s_chips_seen[which] = v;
    lv_obj_add_event_cb(row, chips_gone, LV_EVENT_DELETE, (void *)(uintptr_t)which);
    if (!s_chips_timer) {
        s_chips_seq = cygm_settings_seq();
        s_chips_timer = lv_timer_create(chips_follow, CHIPS_FOLLOW_MS, NULL);
    }
    return row;
}

/* ---- the formats screen and the wizard step ---- */

/* The proposal starts from the stored values; a country not yet confirmed changes it. */
static void propose(void)
{
    for (int w = 0; w < SCR_FMT_KINDS; w++) {
        s_prop.v[w] = scr_get_i(k_fmt[w].id, 0);
    }
    s_prop.active = true;
    const char *cc = scr_place_country();
    setup_formats_t f;
    if (!cc[0] || strcmp(cc, s_preselected_cc) == 0 || !setup_formats_for_country(cc, &f)) {
        return;
    }
    s_prop.v[SCR_FMT_CLOCK] = f.h24;
    s_prop.v[SCR_FMT_DATE] = f.dmy;
    s_prop.v[SCR_FMT_TEMP] = f.celsius;
    if (f.unit_known) {
        s_prop.v[SCR_FMT_UNITS] = f.mmol;
    }
    /* The country is a place: it stays out of the log. */
    printf("SETUP formats preselected: clock_24h=%d date_dmy=%d temp_c=%d units_mmol=%s (not stored yet)\n", f.h24,
           f.dmy, f.celsius, f.unit_known ? (f.mmol ? "1" : "0") : "kept");
}

static void on_back(void *c)
{
    (void)c;
    s_prop.active = false;
    scr_flow_exit(&s_flow, UI_FLOW_BACK);
}

static void on_next(void *c)
{
    (void)c;
    if (scr_flow_wizard(&s_flow)) {
        /* The header's Next is not the confirmation: the step stays until "These are right". */
        const ui_flow_t f = s_flow.f;
        scr_formats_open(&f);
        kit_toast("Check each one, then tap These are right", NULL, NULL);
        return;
    }
    scr_flow_exit(&s_flow, UI_FLOW_NEXT);
}

static void confirmed_close(void *arg)
{
    (void)arg;
    kit_page_close();
    scr_flow_exit(&s_flow, UI_FLOW_NEXT);
}

static void these_are_right(void *ctx)
{
    (void)ctx;
    if (!s_prop.active) {
        return;
    }
    const cygm_setting_id_t ids[SCR_FMT_KINDS] = {k_fmt[0].id, k_fmt[1].id, k_fmt[2].id, k_fmt[3].id};
    const cygm_set_err_t err = cygm_settings_set_group(ids, s_prop.v, SCR_FMT_KINDS);
    if (err != CYGM_SET_OK) {
        printf("SETUP formats not stored: err %d\n", (int)err);
        kit_toast("Could not save. Try again.", NULL, NULL);
        return;
    }
    snprintf(s_preselected_cc, sizeof(s_preselected_cc), "%s", scr_place_country());
    s_prop.active = false;
    printf("SETUP formats confirmed: \"These are right\" tapped, stored units_mmol=%ld clock_24h=%ld date_dmy=%ld "
           "temp_c=%ld\n",
           (long)s_prop.v[SCR_FMT_UNITS], (long)s_prop.v[SCR_FMT_CLOCK], (long)s_prop.v[SCR_FMT_DATE],
           (long)s_prop.v[SCR_FMT_TEMP]);
    scr_later(confirmed_close, NULL);
}

void scr_formats_open(const ui_flow_t *flow)
{
    scr_flow_keep(&s_flow, flow);
    const bool wizard = scr_flow_wizard(&s_flow);
    if (wizard && !s_prop.active) {
        propose();
    } else if (!wizard) {
        s_prop.active = false;
    }
    const kit_page_opts_t o = scr_flow_opts(&s_flow, on_back, on_next, NULL);
    lv_obj_t *b = kit_page_open(wizard ? "Your formats" : "Formats", &o);
    if (!b) {
        s_prop.active = false;
        scr_flow_exit(&s_flow, UI_FLOW_BACK);
        return;
    }
    scr_hide_skip(b);
    if (wizard) {
        scr_text(b, scr_place_country()[0] ? "Chosen for your place. Check each one: the glucose unit must match "
                                             "your CGM's own app."
                                           : "Check each one: the glucose unit must match your CGM's own app.",
                 COLOR_TEXT_GRAY);
    }
    scr_format_rows(b);
    scr_text(b, k_sample, COLOR_TEXT_GRAY);
    if (wizard) {
        kit_row_action(b, "These are right", these_are_right, NULL, KIT_HOLD_NONE);
    }
    printf("SETUP formats open%s\n", wizard ? " (wizard)" : "");
}
