/*
 * The first-run alarm steps (spec D.5 steps 7 and 8, ONB-3): step 7 is the Alarms page's eight tiles in
 * wizard mode (Next and Skip), which asks once before moving on with every alarm but the urgent low off;
 * step 8 is the alarm practice through the real output path (cygm_alarm_test()).
 *
 * The practice is acknowledged on the alarm screen (Snooze or the hold) or with the BOOT key. The
 * alarm screen no longer returns home from a test (ui_alarm_returns_home()), but the practice still
 * keeps its progress outside the page: if the page is closed under a running test (an older alarm
 * screen, or anything else that deletes it), it opens again at the next step rather than ending the
 * wizard step.
 */
#include <stdio.h>
#include <string.h>

#include "scr_alarm_ui.h"
#include "ui_notice.h"

/* ---- step 7: the eight tiles in wizard mode ---- */

typedef struct {
    almui_page_t base;
    lv_obj_t    *note;
    char         shown[72];
} step_page_t;

static almui_flow_t s_step_flow;
static bool s_step_open;            /* the step's page is up */
static int s_step_leave;            /* where Continue goes: the Next or Skip that asked */

/* The note over the tiles follows the settings: factory values, or the user's own. */
static void step_tick(almui_page_t *p)
{
    step_page_t *sp = (step_page_t *)p;
    almui_page_sync(p);
    char line[72];
    almui_review_intro(&p->vals, line, sizeof(line));
    if (strcmp(line, sp->shown) != 0) {
        snprintf(sp->shown, sizeof(sp->shown), "%s", line);
        ui_set_text(sp->note, line);
    }
}

static void step_gone(almui_page_t *p)
{
    (void)p;
    s_step_open = false;
}

static void step_on(void *ctx)
{
    (void)ctx;
    cygm_setting_id_t ids[ALMUI_ALL_ON_MAX];
    int32_t vals[ALMUI_ALL_ON_MAX];
    const int n = almui_all_on_group(ids, vals);
    printf("ALMUI step 7: turning the alarms back on\n");
    almui_change("Low, High, Urgent high, No data and Predicted low changed to On.", ids, vals, (size_t)n);
}

static void step_continue(void *ctx)
{
    (void)ctx;
    printf("ALMUI step 7: continuing with only the urgent low\n");
    kit_page_close();
    almui_flow_exit(&s_step_flow, s_step_leave);
}

static bool step_open_page(void);

/* The kit has closed the page when Next or Skip arrives: with every alarm but the urgent low off, the step
 * opens again and asks once; otherwise the flow moves on. Turning the alarms back on is the safe answer,
 * so it takes the primary style and Back. */
static void step_leave(int result)
{
    almui_vals_t v;
    almui_fresh(&v);
    if (!almui_only_urgent_low(&v) || !step_open_page()) {
        almui_flow_exit(&s_step_flow, result);
        return;
    }
    s_step_leave = result;
    printf("ALMUI step 7 asks: only the urgent low is on (%s)\n", result == UI_FLOW_SKIP ? "skip" : "next");
    kit_choice_card_ex("All other alarms are off", almui_only_urgent_low_text, "Continue", "Turn alarms back on",
                       step_continue, step_on, NULL, true);
}

static void step_next(void *ctx)
{
    (void)ctx;
    step_leave(UI_FLOW_NEXT);
}

static void step_skip(void *ctx)
{
    (void)ctx;
    step_leave(UI_FLOW_SKIP);
}

static void step_back(void *ctx)
{
    (void)ctx;
    almui_flow_exit(&s_step_flow, UI_FLOW_BACK);
}

static bool step_open_page(void)
{
    if (almui_tiles_up()) {
        return false;
    }
    const kit_page_opts_t o = {
        .wizard = s_step_flow.set && s_step_flow.flow.wizard,
        .on_back = step_back,
        .on_next = step_next,
        .on_skip = step_skip,
    };
    step_page_t *p = (step_page_t *)almui_page_open("Your alarms", &o, sizeof(step_page_t), step_tick, step_gone);
    if (!p) {
        return false;
    }
    s_step_open = true;
    almui_review_intro(&p->base.vals, p->shown, sizeof(p->shown));
    p->note = kit_note(p->base.body, p->shown);   /* before the tiles: one line, so the eight still fit */
    almui_tiles_build(&p->base);
    printf("ALMUI open review wizard=%d\n", (int)o.wizard);
    return true;
}

void scr_alarm_review_open(const ui_flow_t *flow)
{
    /* One tiles page at a time (the Alarms page shares it): a second open would take over the flow record. */
    if (s_step_open || almui_tiles_up()) {
        printf("ALMUI review already open: second open refused\n");
        if (flow && flow->on_exit) {
            flow->on_exit(UI_FLOW_SKIP, flow->ctx);
        }
        return;
    }
    almui_flow_keep(&s_step_flow, flow);
    if (!step_open_page()) {
        almui_flow_exit(&s_step_flow, UI_FLOW_SKIP);
    }
}

/* ---- practice ---- */

enum { PR_INTRO = 0, PR_PLAYING, PR_DONE };

typedef struct {
    almui_page_t base;
    int          built;   /* the stage the body shows, -1 none */
} practice_page_t;

/* Lives outside the page: the page can be deleted and rebuilt mid-practice. */
static struct {
    almui_flow_t flow;
    almui_test_t test;
    uint8_t      stage;
    bool         seen;          /* the snapshot showed the test */
    bool         acked;
    bool         interrupted;   /* a real alarm ended the test */
    lv_timer_t  *reopen;        /* the pending reopen after the takeover's return home */
    uint32_t     t_seen;
} s_pr;

static practice_page_t *s_pp;

static void practice_open_page(void);

static void practice_play(void *ctx)
{
    (void)ctx;
    if (s_pr.stage == PR_PLAYING) {
        return;
    }
    almui_test_start(&s_pr.test, CYGM_ALARM_URGENT_LOW);
    s_pr.seen = false;
    s_pr.acked = false;
    s_pr.interrupted = false;
    s_pr.stage = s_pr.test.phase == ALMUI_TEST_RUNNING ? PR_PLAYING : PR_INTRO;
    if (s_pr.stage == PR_INTRO && s_pp) {
        s_pp->built = -1;   /* show the refusal */
    }
}

static void heard_nothing(void *ctx)
{
    (void)ctx;
    printf("ALMUI practice: heard nothing\n");
    kit_info_card("If you heard nothing", ui_notice_speaker_help);
}

static void build_stage(practice_page_t *pp)
{
    lv_obj_t *b = pp->base.body;
    lv_obj_clean(b);
    lv_obj_scroll_to_y(b, 0, LV_ANIM_OFF);
    char text[256];
    switch (s_pr.stage) {
    case PR_PLAYING:
        almui_text_card(b, &lv_font_montserrat_20, COLOR_TEXT_WHITE,
                        "Playing the urgent-low alarm. Tap Snooze, or press the BOOT key.");
        break;
    case PR_DONE:
        almui_text_card(b, &lv_font_montserrat_20, COLOR_TEXT_WHITE,
                        s_pr.interrupted ? "A real alarm replaced the test. Play it again once that alarm is over."
                        : s_pr.acked     ? "Acknowledged."
                        : s_pr.seen      ? "The test ended after 30 s without an acknowledgement."
                                         : "The test has ended.");
        almui_practice_snooze_text(&pp->base.vals, text, sizeof(text));
        almui_info_card(b, "Snooze and pause", text);
        almui_practice_nodata_text(&pp->base.vals, text, sizeof(text));
        almui_info_card(b, "What No data looks like", text);
        kit_row_action(b, "Play it again", practice_play, NULL, KIT_HOLD_NONE);
        kit_row_action(b, "I heard nothing", heard_nothing, NULL, KIT_HOLD_NONE);
        break;
    default:
        almui_text_card(b, &lv_font_montserrat_16, COLOR_TEXT_WHITE,
                        "You will hear the urgent-low alarm at full volume. Acknowledge it the way you would at "
                        "night: tap Snooze, or press the BOOT key. Next without playing it skips this step.");
        if (s_pr.test.phase == ALMUI_TEST_FAILED || s_pr.test.phase == ALMUI_TEST_BUSY) {
            almui_test_text(s_pr.test.phase, s_pr.test.kind, s_pr.test.reason, text, sizeof(text));
            almui_text_card(b, &lv_font_montserrat_14, COLOR_YELLOW, text);
        }
        kit_row_action(b, "Play the urgent-low alarm", practice_play, NULL, KIT_HOLD_NONE);
        break;
    }
    pp->built = s_pr.stage;
    printf("ALMUI practice stage %d\n", (int)s_pr.stage);
}

static void practice_follow(void)
{
    if (s_pr.stage != PR_PLAYING) {
        return;
    }
    cygm_snapshot_t s;
    if (cygm_get_snapshot(&s)) {
        const bool testing = s.alarm_kind == CYGM_ALARM_TEST;
        if (testing && !s_pr.seen) {
            s_pr.seen = true;
            s_pr.t_seen = lv_tick_get();
            printf("ALMUI practice: the test is sounding\n");
        } else if (!testing && s_pr.seen) {
            /* A real alarm stops a test too (test_stop("real alarm")): that is no answer. */
            const uint32_t ms = lv_tick_elaps(s_pr.t_seen);
            s_pr.interrupted = s.alarm_kind != CYGM_ALARM_NONE;
            s_pr.acked = !s_pr.interrupted && ms < ALMUI_TEST_ANSWERED_MS;
            s_pr.stage = PR_DONE;
            printf("ALMUI practice: test ended after %lu ms, %s\n", (unsigned long)ms,
                   s_pr.interrupted ? "a real alarm replaced it" : s_pr.acked ? "acknowledged" : "not acknowledged");
        }
    }
    if (almui_test_poll(&s_pr.test)) {
        if (s_pr.test.phase == ALMUI_TEST_FAILED) {
            s_pr.stage = PR_INTRO;
        } else if (!s_pr.seen) {
            /* Ended without ever showing (the synthetic model plays nothing). */
            s_pr.stage = PR_DONE;
            printf("ALMUI practice: test ticket ended, the test never showed\n");
        }
    }
}

static void practice_tick(almui_page_t *p)
{
    practice_page_t *pp = (practice_page_t *)p;
    almui_page_sync(p);
    practice_follow();
    if (pp->built != s_pr.stage && almui_page_active(p)) {
        build_stage(pp);
    }
}

static void practice_gone(almui_page_t *p)
{
    if (s_pp == (practice_page_t *)p) {
        s_pp = NULL;
    }
    /* Deleted while the test shows (before the engine has stopped it): what the snapshot shows now
     * is what the finger answered. */
    cygm_snapshot_t s;
    if (s_pr.stage == PR_PLAYING && !s_pr.seen && cygm_get_snapshot(&s) && s.alarm_kind == CYGM_ALARM_TEST) {
        s_pr.seen = true;
        s_pr.t_seen = lv_tick_get();
    }
}

static void reopen_cb(lv_timer_t *t)
{
    (void)t;
    s_pr.reopen = NULL;   /* a one-shot timer deletes itself after this returns */
    practice_open_page();
    if (!s_pp) {
        almui_flow_exit(&s_pr.flow, UI_FLOW_BACK);
    }
}

static void practice_back(void *ctx)
{
    (void)ctx;
    if (s_pr.stage == PR_PLAYING && s_pr.seen) {
        /* Closed under the running test: the takeover's return home, not the person's Back. The
         * kit refuses new pages inside this callback, so open again on the next timer pass. */
        printf("ALMUI practice page closed under the test: opening it again\n");
        s_pr.reopen = lv_timer_create(reopen_cb, 300, NULL);
        if (s_pr.reopen) {
            lv_timer_set_repeat_count(s_pr.reopen, 1);
            return;
        }
    }
    almui_flow_exit(&s_pr.flow, UI_FLOW_BACK);
}

static void practice_next(void *ctx)
{
    (void)ctx;
    almui_flow_exit(&s_pr.flow, s_pr.stage == PR_DONE ? UI_FLOW_NEXT : UI_FLOW_SKIP);
}

static void practice_skip(void *ctx)
{
    (void)ctx;
    almui_flow_exit(&s_pr.flow, UI_FLOW_SKIP);
}

static void practice_open_page(void)
{
    const kit_page_opts_t o = {
        .wizard = s_pr.flow.set && s_pr.flow.flow.wizard,
        .on_back = practice_back,
        .on_next = practice_next,
        .on_skip = practice_skip,
    };
    practice_page_t *pp =
        (practice_page_t *)almui_page_open("Alarm practice", &o, sizeof(practice_page_t), practice_tick, practice_gone);
    if (!pp) {
        return;
    }
    s_pp = pp;
    pp->built = -1;
    practice_tick(&pp->base);
    printf("ALMUI open practice wizard=%d stage=%d\n", (int)o.wizard, (int)s_pr.stage);
}

void scr_alarm_practice_open(const ui_flow_t *flow)
{
    /* One practice at a time: a second open would take over the first page's flow record. */
    if (s_pp || s_pr.reopen) {
        printf("ALMUI practice already open: second open refused\n");
        if (flow && flow->on_exit) {
            flow->on_exit(UI_FLOW_SKIP, flow->ctx);
        }
        return;
    }
    memset(&s_pr, 0, sizeof(s_pr));
    almui_flow_keep(&s_pr.flow, flow);
    practice_open_page();
    if (!s_pp) {
        almui_flow_exit(&s_pr.flow, UI_FLOW_SKIP);
    }
}

void almui_practice_print(void)
{
    printf("ALMUI practice page=%d stage=%d seen=%d acked=%d ticket=%u phase=%d reason=%u\n", s_pp != NULL,
           (int)s_pr.stage, (int)s_pr.seen, (int)s_pr.acked, (unsigned)s_pr.test.ticket, (int)s_pr.test.phase,
           (unsigned)s_pr.test.reason);
}
