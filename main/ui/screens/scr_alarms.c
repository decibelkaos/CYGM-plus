/*
 * The Alarms page of eight tiles and the editors behind the four that are not tiers: No data and
 * Predicted low (stepper pages), Quiet hours and Sound and repeat (pages of rows), per
 * ALARM_SETTINGS_PLAN.md section 3. Status lines and sentences come from scr_alarm_logic.c, where the
 * host suite checks them against the engine. Nothing here touches NVS: switches and chips write
 * through the settings service at once with a toast, steppers on Save.
 */
#include <stdio.h>
#include <string.h>

#include "board_config.h"
#include "kit_logic.h"   /* kit_fmt_minutes(): times as the kit shows them */
#include "scr_alarm_ui.h"
#include "scr_tone.h"

/* ---- the eight tiles ---- */

const almui_tile_t almui_tile_order[ALMUI_TILES] = {
    ALMUI_TILE_URGENT_HIGH, ALMUI_TILE_PREDICTED_LOW, ALMUI_TILE_HIGH, ALMUI_TILE_SOUND,
    ALMUI_TILE_LOW,         ALMUI_TILE_NO_DATA,       ALMUI_TILE_URGENT_LOW, ALMUI_TILE_QUIET,
};

static almui_page_t *s_tiles;   /* the one tiles page (Alarms or step 7) the tiles read their settings from */
static almui_flow_t s_list_flow;

static kit_tile_tone_t tile_status(char *out, size_t n, void *ctx)
{
    out[0] = '\0';
    if (!s_tiles) {
        return KIT_TILE_NORMAL;
    }
    almui_page_sync(s_tiles);
    return almui_tile_status(&s_tiles->vals, (almui_tile_t)(intptr_t)ctx, kit_fmt_minutes, out, n)
               ? KIT_TILE_ATTENTION
               : KIT_TILE_NORMAL;
}

static void tile_open_cb(void *ctx)
{
    almui_tile_open((almui_tile_t)(intptr_t)ctx);
}

static void tiles_body_delete(lv_event_t *e)
{
    if (s_tiles == lv_event_get_user_data(e)) {
        s_tiles = NULL;
    }
}

bool almui_tiles_up(void)
{
    return s_tiles != NULL;
}

bool almui_tiles_build(almui_page_t *p)
{
    if (s_tiles) {
        return false;
    }
    s_tiles = p;
    lv_obj_add_event_cb(p->body, tiles_body_delete, LV_EVENT_DELETE, p);
    for (int i = 0; i < ALMUI_TILES; i++) {
        const almui_tile_t t = almui_tile_order[i];
        kit_tile(p->body, almui_tile_titles[t], tile_status, tile_open_cb, (void *)(intptr_t)t);
    }
    return true;
}

void scr_alarms_open(const ui_flow_t *flow)
{
    /* One tiles page at a time: a second open would take over the first page's flow record. */
    if (almui_tiles_up()) {
        printf("ALMUI alarms page already open: second open refused\n");
        if (flow && flow->on_exit) {
            flow->on_exit(UI_FLOW_SKIP, flow->ctx);
        }
        return;
    }
    almui_flow_keep(&s_list_flow, flow);
    const kit_page_opts_t o = almui_flow_opts(&s_list_flow);
    almui_page_t *p = almui_page_open("Alarms", &o, sizeof(almui_page_t), NULL, NULL);
    if (!p) {
        printf("ALMUI alarms page not opened\n");
        almui_flow_exit(&s_list_flow, UI_FLOW_SKIP);
        return;
    }
    almui_tiles_build(p);
    printf("ALMUI open alarms wizard=%d\n", (int)o.wizard);
}

/* ---- shared pieces ---- */

/* The clock format; a read that misses keeps the last one. */
static bool clock_24h(void)
{
    static int32_t h24;
    cygm_setting_get_i(CYGM_SETTING_DISPLAY_CLOCK_24H, &h24);
    return h24 != 0;
}

static void minutes_value(int32_t v, char *out, size_t n, void *ctx)
{
    (void)ctx;
    kit_fmt_minutes(v, clock_24h(), out, n);
}

static bool opened(lv_obj_t *body, const char *what)
{
    if (!body) {
        printf("ALMUI %s not opened\n", what);
        return false;
    }
    almui_own(body);
    printf("ALMUI open %s\n", what);
    return true;
}

/* ---- No data ---- */

static void gap_off_text(const almui_switch_t *s, char *buf, size_t n)
{
    (void)s;
    snprintf(buf, n, "Nothing will alert when readings stop arriving.");
}

static const almui_sound_t k_gap_sound = {"No data", CYGM_SETTING_ALARM_GAP_TONE, CYGM_SETTING_ALARM_GAP_VOLUME};
static const almui_switch_t k_gap_switch = {"No data", ALMUI_T_COUNT, CYGM_SETTING_ALARM_GAP_ON, gap_off_text};

static void gap_sentence(int32_t draft, char *out, size_t n, void *ctx)
{
    (void)ctx;
    almui_vals_t v;
    almui_fresh(&v);
    almui_gap_sentence(&v, draft, out, n);
}

static bool gap_save(int32_t v, void *ctx)
{
    (void)ctx;
    return almui_save(CYGM_SETTING_ALARM_GAP_MIN, v);
}

/* "No data at night": screen only, or sound after 30 min, 1 h or 2 h of no data in quiet hours. */
static bool night_pick(int32_t v, void *ctx)
{
    (void)ctx;
    char label[16], msg[64];
    almui_night_chip_label(v, label, sizeof(label));
    snprintf(msg, sizeof(msg), "No data at night changed to %s.", label);
    const cygm_setting_id_t id = CYGM_SETTING_ALARM_GAP_NIGHT_AUDIBLE_MIN;
    return almui_change(msg, &id, &v, 1);
}

static void night_chips(lv_obj_t *body)
{
    kit_note(body, "In quiet hours, No data waits this long before it sounds.");
    almui_row_presets(body, "No data at night", CYGM_SETTING_ALARM_GAP_NIGHT_AUDIBLE_MIN, almui_night_presets,
                      ALMUI_NIGHT_PRESETS, almui_night_chip_label, night_pick, NULL);
}

static void gap_extras(lv_obj_t *body, void *ctx)
{
    (void)ctx;
    static const cygm_alarm_kind_t kind = CYGM_ALARM_DATA_GAP;
    almui_row_tone(body, &k_gap_sound);
    almui_row_volume(body, &k_gap_sound);
    night_chips(body);
    kit_note(body, "It repeats every 10 min; holding the alarm pauses it for 1 h.");
    almui_row_test(body, "Test this alarm", &kind, 1);
}

static bool gap_open(void)
{
    int32_t v = 20;
    cygm_setting_get_i(CYGM_SETTING_ALARM_GAP_MIN, &v);
    const kit_stepper_req_t r = {
        .title = "No data", .value = v, .def = 20, .step = 5, .step_fast = 10, .min = 10, .max = 60,
        .unit = " min", .sentence = gap_sentence, .build_extras = gap_extras, .has_switch = true,
        .switch_get = almui_switch_get, .switch_set = almui_switch_set, .on_save = gap_save,
        .ctx = (void *)&k_gap_switch, .setting = CYGM_SETTING_ALARM_GAP_MIN,
    };
    return opened(kit_stepper_open(&r), "nodata");
}

/* ---- Predicted low ---- */

static void predict_off_text(const almui_switch_t *s, char *buf, size_t n)
{
    (void)s;
    snprintf(buf, n, "Nothing will warn before readings reach the urgent-low level.");
}

static const almui_switch_t k_predict_switch = {"Predicted low", ALMUI_T_COUNT, CYGM_SETTING_ALARM_PREDICT_ON,
                                                predict_off_text};

static void predict_sentence(int32_t draft, char *out, size_t n, void *ctx)
{
    (void)ctx;
    almui_vals_t v;
    almui_fresh(&v);
    almui_predict_sentence(&v, draft, out, n);
}

static bool predict_save(int32_t v, void *ctx)
{
    (void)ctx;
    return almui_save(CYGM_SETTING_ALARM_PREDICT_HORIZON, v);
}

static const almui_sound_t k_predict_sound = {"Predicted low", CYGM_SETTING_ALARM_PREDICT_TONE,
                                              CYGM_SETTING_ALARM_PREDICT_VOLUME};

static bool predict_alert_pick(uint8_t i, void *ctx)
{
    (void)ctx;
    if (i >= ALMUI_ALERT_CHOICES) {
        return false;
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "How it alerts changed to %s.", almui_alert_labels[i]);
    const cygm_setting_id_t id = CYGM_SETTING_ALARM_PREDICT_SOUND;
    const int32_t v = i == 0 ? 1 : 0;
    return almui_change(msg, &id, &v, 1);
}

static int8_t predict_alert_selected(void *ctx)
{
    (void)ctx;
    almui_vals_t v;
    almui_fresh(&v);
    return almui_predict_alert_selected(&v);
}

static void predict_extras(lv_obj_t *body, void *ctx)
{
    (void)ctx;
    static const cygm_alarm_kind_t kind = CYGM_ALARM_PREDICTED_LOW;
    lv_obj_t *alerts = kit_row_chips(body, "How it alerts", almui_alert_labels, ALMUI_ALERT_CHOICES,
                                     predict_alert_selected(NULL), predict_alert_pick, NULL);
    almui_chips_follow(alerts, predict_alert_selected, NULL);
    almui_row_tone(body, &k_predict_sound);
    almui_row_volume(body, &k_predict_sound);
    kit_note(body, almui_predict_info);
    almui_row_test(body, "Test this alarm", &kind, 1);
}

static bool predict_open(void)
{
    int32_t v = 20;
    cygm_setting_get_i(CYGM_SETTING_ALARM_PREDICT_HORIZON, &v);
    const kit_stepper_req_t r = {
        .title = "Predicted low", .value = v, .def = 20, .step = 5, .step_fast = 10, .min = 5, .max = 45,
        .unit = " min", .sentence = predict_sentence, .build_extras = predict_extras, .has_switch = true,
        .switch_get = almui_switch_get, .switch_set = almui_switch_set, .on_save = predict_save,
        .ctx = (void *)&k_predict_switch, .setting = CYGM_SETTING_ALARM_PREDICT_HORIZON,
    };
    return opened(kit_stepper_open(&r), "predict");
}

/* ---- Quiet hours ---- */

static void start_value(char *out, size_t n, void *ctx)
{
    int32_t v = 22 * 60;
    cygm_setting_get_i(CYGM_SETTING_ALARM_QUIET_START, &v);
    minutes_value(v, out, n, ctx);
}

static void end_value(char *out, size_t n, void *ctx)
{
    int32_t v = 7 * 60;
    cygm_setting_get_i(CYGM_SETTING_ALARM_QUIET_END, &v);
    minutes_value(v, out, n, ctx);
}

static void quiet_sentence(int32_t draft, char *out, size_t n, void *ctx)
{
    almui_vals_t v;
    almui_fresh(&v);
    almui_quiet_sentence(&v, (int)(intptr_t)ctx, draft, kit_fmt_minutes, out, n);
}

static bool quiet_save(int32_t v, void *ctx)
{
    return almui_save((intptr_t)ctx == 0 ? CYGM_SETTING_ALARM_QUIET_START : CYGM_SETTING_ALARM_QUIET_END, v);
}

/* Start or End in the stepper as almui_quiet_req() asks for it. From the menu the Quiet hours page is the
 * third, and the kit then hosts the stepper in its editor slot. */
static void quiet_edit(intptr_t which)
{
    const cygm_setting_id_t id = which == 0 ? CYGM_SETTING_ALARM_QUIET_START : CYGM_SETTING_ALARM_QUIET_END;
    int32_t v = which == 0 ? 22 * 60 : 7 * 60;
    cygm_setting_get_i(id, &v);
    almui_quiet_req_t q;
    almui_quiet_req(v, &q);
    const kit_stepper_req_t r = {
        .title = which == 0 ? "Quiet hours start" : "Quiet hours end", .value = v,
        .def = which == 0 ? 22 * 60 : 7 * 60, .wrap = true, .step = q.step, .step_fast = q.fast, .min = q.min,
        .max = q.max, .format = minutes_value, .sentence = quiet_sentence, .on_save = quiet_save,
        .ctx = (void *)which, .setting = id,
    };
    opened(kit_stepper_open(&r), which == 0 ? "quiet start" : "quiet end");
}

static void start_open(void *ctx)
{
    (void)ctx;
    quiet_edit(0);
}

static void end_open(void *ctx)
{
    (void)ctx;
    quiet_edit(1);
}

static void night_value(int i, char *out, size_t n)
{
    almui_vals_t v;
    almui_fresh(&v);
    const char *title;
    almui_night_row(&v, i, &title, out, n);
}

static void night0(char *o, size_t n, void *c) { (void)c; night_value(0, o, n); }
static void night1(char *o, size_t n, void *c) { (void)c; night_value(1, o, n); }
static void night2(char *o, size_t n, void *c) { (void)c; night_value(2, o, n); }

typedef struct {
    almui_page_t base;
    lv_obj_t    *clock_note;
} quiet_page_t;

/* Quiet hours act only on a set clock (quiet_hours_active()): until then the note says what that means. */
static void quiet_tick(almui_page_t *p)
{
    cygm_snapshot_t s;
    if (cygm_get_snapshot(&s)) {
        ui_set_hidden(((quiet_page_t *)p)->clock_note, s.time_valid);
    }
}

static bool quiet_page_open(void)
{
    const kit_page_opts_t o = {0};
    quiet_page_t *p = (quiet_page_t *)almui_page_open("Quiet hours", &o, sizeof(quiet_page_t), quiet_tick, NULL);
    if (!p) {
        return false;
    }
    lv_obj_t *b = p->base.body;
    kit_row_setting(b, "Quiet hours", CYGM_SETTING_ALARM_QUIET_ON);
    p->clock_note = kit_note(b, "Until the clock is set, every alarm sounds.");
    kit_row_nav(b, "Start", start_value, start_open, NULL);
    kit_row_nav(b, "End", end_value, end_open, NULL);
    almui_heading(b, "When quiet hours are on");
    const kit_value_fn fns[ALMUI_NIGHT_ROWS] = {night0, night1, night2};
    for (int i = 0; i < ALMUI_NIGHT_ROWS; i++) {
        kit_row_info(b, almui_night_title(i), fns[i]);
    }
    night_chips(b);
    quiet_tick(&p->base);
    printf("ALMUI open quiet\n");
    return true;
}

/* ---- Louder if ignored: the cap's editor ---- */

static const almui_switch_t k_louder_switch = {"Louder if ignored", ALMUI_T_COUNT, CYGM_SETTING_ALARM_ESCALATE_ON,
                                               NULL};

static void percent_value(int32_t v, char *out, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(out, n, "%ld%%", (long)v);
}

/* The cap never goes below the loudest sounding tier's own volume (a lower cap makes it quieter). */
static int32_t louder_min_of(void *ctx)
{
    (void)ctx;
    almui_vals_t v;
    almui_fresh(&v);
    return almui_louder_floor(&v, NULL);
}

static void louder_sentence(int32_t draft, char *out, size_t n, void *ctx)
{
    (void)ctx;
    almui_vals_t v;
    almui_fresh(&v);
    almui_louder_sentence(&v, draft, out, n);
}

static void louder_refused(int32_t bound, bool at_max, char *out, size_t n, void *ctx)
{
    (void)ctx;
    almui_vals_t v;
    almui_fresh(&v);
    almui_tier_t loudest;
    almui_louder_floor(&v, &loudest);
    if (at_max || loudest == ALMUI_T_COUNT) {
        snprintf(out, n, "%s allowed: %ld%%.", at_max ? "Highest" : "Lowest", (long)bound);
    } else {
        snprintf(out, n, "Lowest allowed: %ld%%, so %s does not get quieter.", (long)bound, almui_tiers[loudest].name);
    }
}

static bool louder_save(int32_t draft, void *ctx)
{
    (void)ctx;
    almui_vals_t v;
    if (!almui_fresh(&v)) {
        kit_toast("Could not check the alarm volumes. Tap Save again.", NULL, NULL);
        return false;
    }
    if (draft < almui_louder_floor(&v, NULL)) {
        char why[96];
        almui_louder_sentence(&v, draft, why, sizeof(why));
        kit_toast(why, NULL, NULL);
        return false;
    }
    return almui_save(CYGM_SETTING_ALARM_ESCALATE_MAX, draft);
}

static void louder_extras(lv_obj_t *body, void *ctx)
{
    (void)ctx;
    static const kit_row_opts_t minutes = {.unit = " min"};
    kit_note(body, "Each step makes a repeating Low, High or Urgent high tone louder.");
    kit_row_setting_ex(body, "Louder every", CYGM_SETTING_ALARM_ESCALATE_STEP_MIN, &minutes);
}

static void louder_open(void *ctx)
{
    (void)ctx;
    int32_t v = 100;
    cygm_setting_get_i(CYGM_SETTING_ALARM_ESCALATE_MAX, &v);
    const kit_stepper_req_t r = {
        .title = "Louder up to", .value = v, .def = 100, .step = 10, .step_fast = 10, .min = 10, .max = 100,
        .min_of = louder_min_of, .format = percent_value, .sentence = louder_sentence, .refused = louder_refused,
        .build_extras = louder_extras, .has_switch = true, .switch_get = almui_switch_get,
        .switch_set = almui_switch_set, .on_save = louder_save, .ctx = (void *)&k_louder_switch,
        .setting = CYGM_SETTING_ALARM_ESCALATE_MAX,
    };
    opened(kit_stepper_open(&r), "louder");
}

static void louder_value(char *out, size_t n, void *ctx)
{
    (void)ctx;
    almui_vals_t v;
    almui_fresh(&v);
    almui_louder_row(&v, out, n);
}

/* ---- Sound and repeat ---- */

static bool snooze_pick(int32_t v, void *ctx)
{
    (void)ctx;
    char label[16], msg[48];
    almui_minutes_label(v, label, sizeof(label));
    snprintf(msg, sizeof(msg), "Snooze length changed to %s.", label);
    const cygm_setting_id_t id = CYGM_SETTING_ALARM_SNOOZE_MIN;
    return almui_change(msg, &id, &v, 1);
}

static bool sound_page_open(void)
{
    const kit_page_opts_t o = {0};
    almui_page_t *p = almui_page_open("Sound and repeat", &o, sizeof(almui_page_t), NULL, NULL);
    if (!p) {
        return false;
    }
    lv_obj_t *b = p->body;
    static const kit_row_opts_t minutes = {.unit = " min"}, hold = {.hold_ms = 3000};
    kit_note(b, "An urgent low snoozes for at most 30 min.");
    almui_row_presets(b, "Snooze length", CYGM_SETTING_ALARM_SNOOZE_MIN, almui_snooze_presets, ALMUI_SNOOZE_PRESETS,
                      almui_minutes_label, snooze_pick, NULL);
    kit_note(b, "When off, a tone stops after 3 min; the alarm stays on screen.");
    kit_row_setting(b, "Keep sounding: Low", CYGM_SETTING_ALARM_LOW_KEEP);
    kit_row_setting(b, "Keep sounding: High", CYGM_SETTING_ALARM_HIGH_KEEP);
    kit_row_setting(b, "Keep sounding: Urgent high", CYGM_SETTING_ALARM_URGENT_HIGH_KEEP);
    kit_row_nav(b, "Louder if ignored", louder_value, louder_open, NULL);
    char title[48];
    almui_unattended_title(title, sizeof(title));
    kit_note(b, "Hold 3 s to change. Never for urgent low or Keep sounding.");
    kit_row_setting_ex(b, title, CYGM_SETTING_ALARM_UNATTENDED_ON, &hold);
    kit_note(b, "After a hold, the next Predicted low alarm waits this long.");
    kit_row_setting_ex(b, "Repeat Predicted low after", CYGM_SETTING_ALARM_REPEAT_AFTER_MIN, &minutes);
    almui_row_test(b, "Test all alarms", almui_test_kinds, ALMUI_TEST_KINDS);
    printf("ALMUI open sound\n");
    return true;
}

/* ---- a tile's editor ---- */

bool almui_tile_open(almui_tile_t tile)
{
    switch (tile) {
    case ALMUI_TILE_URGENT_LOW: return almui_tier_open(ALMUI_T_URGENT_LOW);
    case ALMUI_TILE_LOW: return almui_tier_open(ALMUI_T_LOW);
    case ALMUI_TILE_HIGH: return almui_tier_open(ALMUI_T_HIGH);
    case ALMUI_TILE_URGENT_HIGH: return almui_tier_open(ALMUI_T_URGENT_HIGH);
    case ALMUI_TILE_NO_DATA: return gap_open();
    case ALMUI_TILE_PREDICTED_LOW: return predict_open();
    case ALMUI_TILE_QUIET: return quiet_page_open();
    case ALMUI_TILE_SOUND: return sound_page_open();
    default: return false;
    }
}

void almui_print_status(void)
{
    printf("ALMUI status tiles=%d overlay=%d tone_picker=%d playing_slot=%d\n", s_tiles != NULL, (int)almui_ov_up(),
           (int)scr_tone_up(), scr_tone_playing());
}
