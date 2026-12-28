/*
 * The first-run wizard (spec D.5, ONB-1, ONB-2, ONB-8): ten steps, each a screen in wizard mode
 * with Next and Skip. system.setup_step is written on entering each step, so a power cut resumes
 * there; a step left undone (skipped, or with nothing saved) leaves the home "Finish setup" chip.
 *
 * Steps 1 (welcome), 2 (the important notice, held 2 s to agree) and 10 (the summary with its
 * Change links) are drawn here. The others are the screens of ui_screens.h opened with a wizard
 * flow: Wi-Fi and the glucose source (NETUI), place, formats and brightness (SETUP), the alarm
 * review and practice (ALMUI). Every step ends through step_exit(); a Back (idle return, the
 * alarm takeover's return home) interrupts the wizard where it stands.
 */
#include "scr_settings.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cygm_model.h"
#include "cygm_ops.h"
#include "kit_logic.h"
#include "scr_setup_logic.h"
#include "ui.h"
#include "ui_theme.h"
#include "version.h"

static struct {
    bool running;
    bool boot_done;
    bool to_summary;    /* a Change link from the summary: back there when the step ends */
    int step;           /* the open step, 0 while moving between steps */
    uint16_t left;      /* steps left undone in this run, bit n for step n */
    int32_t written;    /* the setup_step last staged, -1 once the core has applied a batch */
    uint32_t written_seq;   /* cygm_settings_seq() when it was staged */
} W = {.written = -1};

/* The core applies a staged setting within a second; until then the cache still holds the old
 * step, and the home chip would flash it. Once the settings seq moves, the cache is the answer,
 * whether the write landed or failed. */
static void write_step(int32_t v)
{
    W.written = cygm_setting_set_i(CYGM_SETTING_SYSTEM_SETUP_STEP, v) == CYGM_SET_OK ? v : -1;
    W.written_seq = cygm_settings_seq();
}

static int32_t stored_step(void)
{
    const int32_t c = scr_get_i(CYGM_SETTING_SYSTEM_SETUP_STEP, 0);
    if (W.written >= 0 && c != W.written && cygm_settings_seq() == W.written_seq) {
        return W.written;
    }
    W.written = -1;
    return c;
}

/* Handed to every step screen. Static, because a screen may keep the pointer while it is open. */
static ui_flow_t s_flow;

static const char *const k_step_name[SETUP_STEPS + 1] = {
    "", "welcome", "notice", "wifi", "place", "formats", "source", "alarms", "practice", "display", "done",
};

static void open_step(int step);
static void step_exit(int result, void *ctx);

static kit_page_opts_t step_opts(kit_open_fn on_back, kit_open_fn on_next, kit_open_fn on_skip)
{
    return (kit_page_opts_t){.wizard = true, .on_back = on_back, .on_next = on_next, .on_skip = on_skip,
                             .ctx = (void *)(intptr_t)W.step};
}

static void exit_back(void *ctx) { step_exit(UI_FLOW_BACK, ctx); }
static void exit_next(void *ctx) { step_exit(UI_FLOW_NEXT, ctx); }

/* ---- moving between steps ---- */

static void go_later(void *arg)
{
    /* A step screen ended while its page was still up: close what is left of it first. Its
     * on_back runs during the close and is ignored, since no step is open (W.step 0). */
    kit_close_all();
    open_step((int)(intptr_t)arg);
}

static void go(int step)
{
    if (ui_home_active()) {
        open_step(step);
    } else {
        W.step = 0;
        scr_later(go_later, (void *)(intptr_t)step);
    }
}

/* Steps whose outcome can be read back. A read that misses its lock marks nothing: a step is left
 * undone only on an answer that says so. */
static uint16_t derived_left(void)
{
    uint16_t left = 0;
    int32_t ok;
    if (cygm_setting_get_i(CYGM_SETTING_SYSTEM_DISCLAIMER_OK, &ok) && !ok) {
        left |= 1u << SETUP_STEP_NOTICE;
    }
    /* cygm_wifi_saved() also answers 0 on a lock miss; a link that is up was saved by its join. */
    cygm_saved_net_t one;
    cygm_snapshot_t s;
    if (cygm_wifi_saved(&one, 1) == 0 && cygm_get_snapshot(&s) && !s.wifi_connected) {
        left |= 1u << SETUP_STEP_WIFI;
    }
    cygm_source_status_t src;
    if (cygm_source_status(&src) && !src.configured) {
        left |= 1u << SETUP_STEP_SOURCE;
    }
    return left;
}

static void finish(void)
{
    const uint16_t left = W.left | derived_left();
    const int32_t v = setup_final_value(left);
    write_step(v);
    W.running = false;
    W.step = 0;
    printf("SETUP finished: setup_step=%ld left=0x%03x%s\n", (long)v, (unsigned)left,
           W.written == v ? "" : " (not saved)");
}

static void step_exit(int result, void *ctx)
{
    const int step = (int)(intptr_t)ctx;
    if (!W.running || step != W.step || step < SETUP_STEP_WELCOME || step > SETUP_STEPS) {
        return;
    }
    if (result == UI_FLOW_BACK) {
        W.running = false;
        W.step = 0;
        W.to_summary = false;
        printf("SETUP interrupted at step %d (%s); the home chip resumes it\n", step, k_step_name[step]);
        return;
    }
    const uint16_t bit = (uint16_t)(1u << step);
    if (result == UI_FLOW_SKIP && setup_skip_leaves_undone(step)) {
        W.left |= bit;
    } else {
        W.left &= (uint16_t)~bit;
    }
    printf("SETUP step %d (%s) %s\n", step, k_step_name[step], result == UI_FLOW_NEXT ? "done" : "skipped");
    if (step == SETUP_STEP_DONE) {
        finish();
        return;
    }
    const int next = W.to_summary ? SETUP_STEP_DONE : setup_next_step(step);
    W.to_summary = false;
    go(next);
}

/* ---- step 1: welcome ---- */

static void welcome_go(void *arg)
{
    (void)arg;
    if (W.step != SETUP_STEP_WELCOME) {
        return;
    }
    kit_page_close();
    step_exit(UI_FLOW_NEXT, (void *)(intptr_t)SETUP_STEP_WELCOME);
}

static void welcome_tap(void *ctx)
{
    (void)ctx;
    scr_later(welcome_go, NULL);
}

static void welcome_open(void)
{
    const kit_page_opts_t o = step_opts(exit_back, exit_next, NULL);
    lv_obj_t *b = kit_page_open("Welcome", &o);
    if (!b) {
        step_exit(UI_FLOW_BACK, (void *)(intptr_t)W.step);
        return;
    }
    scr_hide_skip(b);
    lv_obj_t *logo = ui_label(b, &lv_font_montserrat_48, COLOR_TEXT_WHITE, "CYGM");
    lv_obj_set_style_pad_left(logo, 8, 0);
    char v[48];
    snprintf(v, sizeof(v), "Version %s", CYGM_VERSION_STRING);
    scr_text(b, v, COLOR_TEXT_GRAY);
    scr_text(b, "A few steps set this display up: Wi-Fi, your place, your formats, your glucose data and your "
                "alarms.",
             COLOR_TEXT_WHITE);
    kit_row_action(b, "Set up on this screen", welcome_tap, NULL, KIT_HOLD_NONE);
}

/* ---- step 2: the important notice, held 2 s to agree ---- */

static void notice_go(void *arg)
{
    (void)arg;
    if (W.step != SETUP_STEP_NOTICE) {
        return;
    }
    kit_page_close();
    step_exit(UI_FLOW_NEXT, (void *)(intptr_t)SETUP_STEP_NOTICE);
}

static void notice_held(void *ctx)
{
    (void)ctx;
    const cygm_set_err_t err = cygm_setting_set_i(CYGM_SETTING_SYSTEM_DISCLAIMER_OK, 1);
    printf("SETUP notice accepted%s\n", err == CYGM_SET_OK ? "" : " (not saved)");
    scr_later(notice_go, NULL);
}

static void notice_short(void *ctx)
{
    (void)ctx;
    kit_toast("Hold for 2 seconds", NULL, NULL);
}

static void notice_step_open(void);

static void notice_next(void *ctx)
{
    if (scr_get_i(CYGM_SETTING_SYSTEM_DISCLAIMER_OK, 0)) {
        step_exit(UI_FLOW_NEXT, ctx);
        return;
    }
    /* The notice is never skipped: it stays until the hold. */
    notice_step_open();
    kit_toast("Hold I understand for 2 seconds", NULL, NULL);
}

static void notice_step_open(void)
{
    const kit_page_opts_t o = step_opts(exit_back, notice_next, NULL);
    lv_obj_t *b = kit_page_open("Important notice", &o);
    if (!b) {
        step_exit(UI_FLOW_BACK, (void *)(intptr_t)W.step);
        return;
    }
    scr_hide_skip(b);
    scr_text(b, scr_notice_text, COLOR_TEXT_WHITE);

    lv_obj_t *btn = ui_plain(b);
    lv_obj_set_size(btn, LV_PCT(100), 56);
    ui_glass_card(btn);
    lv_obj_set_style_border_color(btn, lv_color_hex(COLOR_ACCENT_BLUE), 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_t *fill = ui_plain(btn);
    lv_obj_set_pos(fill, 0, 0);
    lv_obj_set_size(fill, 0, LV_PCT(100));
    lv_obj_set_style_radius(fill, 10, 0);
    lv_obj_set_style_bg_color(fill, lv_color_mix(lv_color_hex(COLOR_ACCENT_BLUE), ui_card_color(), 110), 0);
    lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
    lv_obj_t *t = ui_label(btn, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "I understand");
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 14, -8);
    lv_obj_t *sub = ui_label(btn, &lv_font_montserrat_14, COLOR_TEXT_GRAY, "Hold for 2 seconds");
    lv_obj_align(sub, LV_ALIGN_LEFT_MID, 14, 14);
    kit_hold_attach(btn, fill, KIT_HOLD_FILL_MS, notice_held, notice_short, NULL);
}

/* ---- step 10: the summary ---- */

static void v_wifi(char *b, size_t n, void *c) { (void)c; scr_fmt_wifi(b, n); }
static void v_formats(char *b, size_t n, void *c) { (void)c; scr_fmt_formats(b, n); }
static void v_source(char *b, size_t n, void *c) { (void)c; scr_fmt_source(b, n); }
static void v_alarms(char *b, size_t n, void *c) { (void)c; scr_fmt_alarms(b, n); }
static void v_display(char *b, size_t n, void *c) { (void)c; scr_fmt_display(b, n); }

static void v_place(char *b, size_t n, void *c)
{
    (void)c;
    /* The zone as well as the name: a zone chosen by hand after a place leaves the name as it was. */
    char name[64] = "", zone[64] = "";
    cygm_setting_get_s(CYGM_SETTING_PLACE_NAME, name, sizeof(name));
    scr_fmt_zone(zone, sizeof(zone));
    if (name[0]) {
        snprintf(b, n, "%s, %s", name, zone);
    } else {
        snprintf(b, n, "%s", zone);
    }
}

static void change_later(void *arg)
{
    if (W.step != SETUP_STEP_DONE) {
        return;
    }
    kit_page_close();
    W.to_summary = true;
    open_step((int)(intptr_t)arg);
}

static void change(void *ctx)
{
    scr_later(change_later, ctx);
}

static void finish_later(void *arg)
{
    (void)arg;
    if (W.step != SETUP_STEP_DONE) {
        return;
    }
    kit_page_close();
    step_exit(UI_FLOW_NEXT, (void *)(intptr_t)SETUP_STEP_DONE);
}

static void finish_tap(void *ctx)
{
    (void)ctx;
    scr_later(finish_later, NULL);
}

static void done_open(void)
{
    const kit_page_opts_t o = step_opts(exit_back, exit_next, NULL);
    lv_obj_t *b = kit_page_open("All set", &o);
    if (!b) {
        step_exit(UI_FLOW_BACK, (void *)(intptr_t)W.step);
        return;
    }
    scr_hide_skip(b);
    const uint16_t left = W.left | derived_left();
    scr_text(b, left ? "Some steps were skipped. Tap a row to change it; a Finish setup reminder stays on the home "
                       "screen until they are done."
                     : "Tap a row to change it.",
             COLOR_TEXT_GRAY);
    kit_row_nav(b, "Wi-Fi", v_wifi, change, (void *)(intptr_t)SETUP_STEP_WIFI);
    kit_row_nav(b, "Place", v_place, change, (void *)(intptr_t)SETUP_STEP_PLACE);
    kit_row_nav(b, "Formats", v_formats, change, (void *)(intptr_t)SETUP_STEP_FORMATS);
    kit_row_nav(b, "Glucose data", v_source, change, (void *)(intptr_t)SETUP_STEP_SOURCE);
    kit_row_nav(b, "Alarms", v_alarms, change, (void *)(intptr_t)SETUP_STEP_ALARMS);
    kit_row_nav(b, "Brightness and home screen", v_display, change, (void *)(intptr_t)SETUP_STEP_DISPLAY);
    kit_row_action(b, "Finish", finish_tap, NULL, KIT_HOLD_NONE);
}

/* ---- steps ---- */

static void open_step(int step)
{
    if (step < SETUP_STEP_WELCOME || step > SETUP_STEPS) {
        W.running = false;
        W.step = 0;
        return;
    }
    W.running = true;
    W.step = step;
    write_step(step);
    printf("SETUP step %d (%s) open%s%s\n", step, k_step_name[step], W.to_summary ? " from the summary" : "",
           W.written == step ? "" : ", setup_step not saved");
    s_flow = (ui_flow_t){.wizard = true, .on_exit = step_exit, .ctx = (void *)(intptr_t)step};
    switch (step) {
    case SETUP_STEP_WELCOME: welcome_open(); break;
    case SETUP_STEP_NOTICE: notice_step_open(); break;
    case SETUP_STEP_WIFI: scr_wifi_open(&s_flow); break;
    case SETUP_STEP_PLACE: scr_place_open(&s_flow); break;
    case SETUP_STEP_FORMATS: scr_formats_open(&s_flow); break;
    case SETUP_STEP_SOURCE: scr_source_open(&s_flow); break;
    case SETUP_STEP_ALARMS: scr_alarm_review_open(&s_flow); break;
    case SETUP_STEP_PRACTICE: scr_alarm_practice_open(&s_flow); break;
    case SETUP_STEP_DISPLAY: scr_display_open(&s_flow); break;
    case SETUP_STEP_DONE: done_open(); break;
    default: break;
    }
}

void scr_setup_start(int step)
{
    if (step < SETUP_STEP_WELCOME || step > SETUP_STEPS) {
        return;
    }
    if (!ui_home_active()) {
        kit_close_all();
    }
    if (step == SETUP_STEP_WELCOME) {
        W.left = 0;
    }
    W.to_summary = false;
    open_step(step);
}

/* ui_screens.h: the wizard as a screen. A flow is not used; the wizard is its own flow. */
void scr_setup_open(const ui_flow_t *flow)
{
    (void)flow;
    const int step = scr_setup_chip_step();
    scr_setup_start(step ? step : SETUP_STEP_WELCOME);
}

int scr_setup_chip_step(void)
{
    return W.running ? 0 : setup_chip_step(stored_step());
}

void scr_setup_resume(void)
{
    const int step = scr_setup_chip_step();
    if (step) {
        printf("SETUP resumed from the home chip at step %d\n", step);
        scr_setup_start(step);
    }
}

bool scr_setup_boot_check(void)
{
    if (W.boot_done) {
        return true;
    }
    int32_t stored;
    cygm_source_status_t src;
    if (!cygm_setting_get_i(CYGM_SETTING_SYSTEM_SETUP_STEP, &stored) || !cygm_source_status(&src)) {
        return false;   /* the core has not loaded yet; the next poll asks again */
    }
    W.boot_done = true;
    const int step = setup_boot_step(stored, src.configured);
    printf("SETUP boot: setup_step=%ld source_configured=%d -> %s%d\n", (long)stored, src.configured,
           step ? "wizard at step " : "no wizard ", step);
    if (step) {
        scr_setup_start(step);
    }
    return true;
}

void scr_setup_print(void)
{
    printf("SETUP running=%d step=%d stored=%ld left=0x%03x to_summary=%d chip_step=%d country_known=%d "
           "disclaimer_ok=%ld\n",
           W.running, W.step, (long)scr_get_i(CYGM_SETTING_SYSTEM_SETUP_STEP, -1), (unsigned)W.left, W.to_summary,
           scr_setup_chip_step(), scr_place_country()[0] != '\0',
           (long)scr_get_i(CYGM_SETTING_SYSTEM_DISCLAIMER_OK, -1));
}
