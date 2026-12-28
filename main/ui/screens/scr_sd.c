/*
 * The Memory card page (W11): the card's size and free space, what has been saved since start-up, the day
 * files on the card, Save readings to the card (system.sd_logging) and what the files are. A card that is
 * missing or has a problem gets one plain line under the Card row saying what to do. The words are in
 * scr_settings_text.c, where the host tests pin them.
 *
 * Format card (W14): a row under the toggle while the card is mounted or needs formatting. It opens the kit's
 * hold card, whose two-second hold fires cygm_sd_format() with no second confirmation (the owner's rule for a
 * destructive action, as Power off). While the card is FORMATTING the page shows the formatting line where the
 * Card row was and hides the toggle and the row. When the format ends the hold card closes if it is still up
 * and a toast says how it went, once.
 *
 * The page polls like the Update page: a 250 ms timer compares cygm_sd_seq() with the status drawn and
 * redraws only on a change; every row exists from the open and is shown or hidden by state. The info rows
 * redraw on the kit's own timer from the same cache, so the age of the last save moves on by itself.
 */
#include "scr_sd.h"

#include <stdio.h>
#include <string.h>

#include "cygm_model.h"
#include "kit_widgets.h"
#include "scr_settings.h"
#include "scr_settings_text.h"
#include "ui_theme.h"

#define SD_POLL_MS 250
#define SD_IDLE_MS 120000   /* the kit's idle return: long enough for a format the page says can take a minute */

static const char k_note[] = "One file a day, named by date. Open them at cygm.me/tools or in a spreadsheet. "
                             "Anyone who has the card can read them.";

/* ---- the status cache ---- */

static cygm_sd_status_t s_cache;
static bool s_have;

bool scr_sd_read(cygm_sd_status_t *out)
{
    if (!s_have || cygm_sd_seq() != s_cache.seq) {
        cygm_sd_status_t st;
        if (cygm_sd_status(&st)) {
            s_cache = st;
            s_have = true;
        }
    }
    if (out && s_have) {
        *out = s_cache;
    }
    return s_have;
}

/* ---- the page ---- */

static struct {
    lv_obj_t *body;
    lv_obj_t *line;      /* the problem line; its DELETE frees the page's state */
    lv_obj_t *card;      /* the Card row, hidden while formatting (the line stands in its place) */
    lv_obj_t *days;      /* the Day files row, shown while a card is mounted */
    lv_obj_t *toggle;    /* Save readings to the card, hidden while formatting */
    lv_obj_t *format;    /* Format card, shown while the card can be formatted */
    lv_obj_t *hold;      /* the hold card's backdrop while it is up */
    lv_timer_t *timer;
    uint32_t drawn;      /* the seq on screen */
    uint8_t drawn_state;
    bool drawn_ok;
    bool fmt_wait;       /* a format was asked for here, or seen running: its end is still to be told */
    bool fmt_seen;       /* FORMATTING was seen since */
} P;

/* The clock as last read: a missed snapshot read does not drop the age from the Saved row. */
static time_t s_now;

static void v_card(char *b, size_t n, void *c)
{
    (void)c;
    cygm_sd_status_t s = {0};
    scr_sd_read(&s);
    scr_text_sd_card(&s, b, n);
}

static void v_saved(char *b, size_t n, void *c)
{
    (void)c;
    cygm_sd_status_t s = {0};
    scr_sd_read(&s);
    cygm_snapshot_t snap;
    if (cygm_get_snapshot(&snap)) {
        s_now = snap.time_valid ? snap.now : 0;
    }
    scr_text_sd_saved(&s, s_now, b, n);
}

static void v_days(char *b, size_t n, void *c)
{
    (void)c;
    cygm_sd_status_t s = {0};
    scr_sd_read(&s);
    scr_text_sd_days(&s, b, n);
}

/* ---- Format card ---- */

static void hold_gone_cb(lv_event_t *e)
{
    if (lv_event_get_target(e) == P.hold) {
        P.hold = NULL;
    }
}

/* The hold card, if it is still up (Cancel, an idle return or another card may have closed it). A finger still
 * on its button (a refusal comes at the end of the fill, and a quick failure may too) must not tap the row under
 * it when it lifts, as the alarm card's presses are swallowed (ui_alarm.c). */
static void hold_close(void)
{
    lv_obj_t *h = P.hold;
    P.hold = NULL;
    if (!h) {
        return;
    }
    for (lv_indev_t *in = lv_indev_get_next(NULL); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER && in->proc.state == LV_INDEV_STATE_PRESSED) {
            lv_indev_wait_release(in);
        }
    }
    lv_obj_del(h);
}

/* Deferred: the hold card fires from inside the kit's hold timer, and its card must not be deleted there. */
static void format_refused(void *arg)
{
    (void)arg;
    hold_close();
    kit_toast("The card is not ready. Try again in a minute.", NULL, NULL);
}

static void format_fired(void *c)
{
    (void)c;
    const bool ok = cygm_sd_format();
    printf("SDUI format asked: %s\n", ok ? "accepted" : "refused");
    if (ok) {
        P.fmt_wait = true;
        P.fmt_seen = false;
    } else {
        scr_later(format_refused, NULL);
    }
}

static const kit_hold_card_t k_format_card = {
    .title = "Format card",
    .line = "Hold the button for two seconds.",
    .note = "Everything on the card is erased: every saved day, and anything else you keep on it. This cannot be "
            "undone.",
    .button = "Erase and format",
    .fired_button = "Formatting...",
    .fn = format_fired,
};

static void format_open(void *c)
{
    (void)c;
    kit_hold_card(&k_format_card);
    /* The kit has no call that closes one card and leaves the page: kit_hold_card() puts the card's backdrop on
     * the active screen as its newest child, so the page keeps that object to close the card when the format
     * ends. Its DELETE (Cancel, an idle return, the page closing) forgets it. */
    lv_obj_t *scr = lv_scr_act();
    const uint32_t n = scr ? lv_obj_get_child_cnt(scr) : 0;
    P.hold = n ? lv_obj_get_child(scr, (int32_t)n - 1) : NULL;
    if (P.hold) {
        lv_obj_add_event_cb(P.hold, hold_gone_cb, LV_EVENT_DELETE, NULL);
    }
}

/* A format asked for here (or seen running) has ended: the card closes if it is still up, the toast says how.
 * Ending without FORMATTING ever seen means core_net found the card changed and did not start: a failure. */
static void format_ended(const cygm_sd_status_t *s)
{
    const uint8_t result = P.fmt_seen ? s->format_result : CYGM_SD_FMT_FAILED;
    P.fmt_wait = false;
    P.fmt_seen = false;
    hold_close();
    kit_toast(scr_text_sd_format_result(result), NULL, NULL);
    printf("SDUI format done: %s state=%u day_files=%u\n", result == CYGM_SD_FMT_OK ? "ok" : "failed",
           (unsigned)s->state, (unsigned)s->day_files);
}

static void draw(const cygm_sd_status_t *s)
{
    const bool fmt = s->state == CYGM_SD_FORMATTING;
    const char *line = scr_text_sd_problem(s);
    ui_set_text(P.line, line);
    ui_set_hidden(P.line, !line[0]);
    ui_set_hidden(P.card, fmt);
    ui_set_hidden(P.days, s->state != CYGM_SD_MOUNTED);
    ui_set_hidden(P.toggle, fmt);
    ui_set_hidden(P.format, !scr_text_sd_can_format(s));
    if (P.drawn_ok && s->state != P.drawn_state) {
        /* What changed is at the top (the Card row, the line); rows hidden below a scrolled view leave it part
         * way under the header otherwise. */
        lv_obj_scroll_to_y(P.body, 0, LV_ANIM_OFF);
    }
    P.drawn = s->seq;
    P.drawn_state = s->state;
    if (fmt) {
        P.fmt_wait = true;
        P.fmt_seen = true;
    } else if (P.fmt_wait && (P.fmt_seen || !scr_text_sd_can_format(s))) {
        format_ended(s);
    }
}

static void print_state(const cygm_sd_status_t *s, const char *what)
{
    char w[48];
    scr_text_sd_row(s, w, sizeof(w));
    printf("SDUI page %s state=%u logging=%d \"%s\"\n", what, (unsigned)s->state, s->logging, w);
}

static void poll_cb(lv_timer_t *t)
{
    (void)t;
    cygm_sd_status_t s;
    if (!P.line || !scr_sd_read(&s) || (P.drawn_ok && s.seq == P.drawn)) {
        return;
    }
    const bool moved = !P.drawn_ok || s.state != P.drawn_state;
    draw(&s);
    P.drawn_ok = true;
    if (moved) {
        print_state(&s, "now");
    }
}

static void page_delete_cb(lv_event_t *e)
{
    /* Only the page that owns the state frees it: an older page can still be deleted after a new one opened. */
    if (lv_event_get_target(e) != P.line) {
        return;
    }
    if (P.timer) {
        lv_timer_del(P.timer);
    }
    memset(&P, 0, sizeof(P));
}

void scr_sd_open(const ui_flow_t *flow)
{
    (void)flow;
    const kit_page_opts_t o = {.idle_ms = SD_IDLE_MS};
    lv_obj_t *b = kit_page_open("Memory card", &o);
    if (!b) {
        return;
    }
    if (P.timer) {
        lv_timer_del(P.timer);
    }
    memset(&P, 0, sizeof(P));
    P.body = b;
    P.card = kit_row_info(b, "Card", v_card);
    P.line = scr_text(b, "", COLOR_TEXT_WHITE);
    lv_obj_add_event_cb(P.line, page_delete_cb, LV_EVENT_DELETE, NULL);
    kit_row_info(b, "Saved", v_saved);
    P.days = kit_row_info(b, "Day files", v_days);
    P.toggle = kit_row_setting(b, "Save readings to the card", CYGM_SETTING_SYSTEM_SD_LOGGING);
    P.format = kit_row_action(b, "Format card", format_open, NULL, KIT_HOLD_NONE);
    kit_note(b, k_note);
    cygm_sd_status_t s = {0};
    const bool have = scr_sd_read(&s);
    draw(&s);
    P.drawn_ok = have;
    P.timer = lv_timer_create(poll_cb, SD_POLL_MS, NULL);
    print_state(&s, "open");
}
