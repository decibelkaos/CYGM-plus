/*
 * The Update page (W8): the installed version and the last check, the line that says what is happening,
 * the progress of an install, Install (hold, then confirm) while a version is offered, Check now, and
 * Beta versions (system.beta_updates). The words are in scr_settings_text.c, where the host tests pin
 * them.
 *
 * The page polls like the Reset flow: a 250 ms timer compares cygm_update_seq() with the status drawn
 * and redraws only on a change; every row exists from the open and is shown or hidden by state. The
 * install runs on the core's own task, so Back, the idle return or an alarm closing the page does not
 * stop it, and reopening shows the live state.
 */
#include "scr_update.h"

#include <stdio.h>
#include <string.h>

#include "cygm_model.h"
#include "kit_widgets.h"
#include "scr_settings.h"
#include "scr_settings_text.h"
#include "ui_theme.h"
#include "version.h"

#define UPD_POLL_MS 250
#define UPD_ROW_H   56   /* the kit's row height */
#define UPD_INSET   14   /* the kit's inset of a row's words from its left edge */
#define UPD_BAR_H   10

static const char k_install_card[] =
    "Downloads the new version, checks it and restarts the unit. New readings wait until it restarts. Keep it "
    "plugged in.";

/* ---- the status cache ---- */

static cygm_update_status_t s_cache;
static bool s_have;

bool scr_update_read(cygm_update_status_t *out)
{
    if (!s_have || cygm_update_seq() != s_cache.seq) {
        cygm_update_status_t st;
        if (cygm_update_status(&st)) {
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
    lv_obj_t *line;              /* the sentence; its DELETE frees the page's state */
    lv_obj_t *prog, *prog_txt, *bar;
    lv_obj_t *install, *check;
    lv_timer_t *timer;
    uint32_t drawn;              /* the seq on screen */
    uint8_t drawn_state;
    bool drawn_ok;
} P;

/* The clock as last read: a missed snapshot read does not drop the age from the first row. */
static time_t s_now;

static void v_installed(char *b, size_t n, void *c)
{
    (void)c;
    cygm_update_status_t s = {0};
    scr_update_read(&s);
    cygm_snapshot_t snap;
    if (cygm_get_snapshot(&snap)) {
        s_now = snap.time_valid ? snap.now : 0;
    }
    scr_text_update_installed(b, n, CYGM_VERSION_MAJOR, CYGM_VERSION_MINOR, CYGM_VERSION_PATCH, CYGM_VERSION_STAGE,
                              s.checked_at, s_now);
}

static void set_check_enabled(bool on)
{
    if (!P.check || lv_obj_has_state(P.check, LV_STATE_DISABLED) == !on) {
        return;
    }
    /* A disabled object is not hit-tested, so a tap falls through to the body. The title is the row's
     * first label; grey keeps 4.5:1 on the card where the dim token does not. */
    if (on) {
        lv_obj_clear_state(P.check, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(P.check, LV_STATE_DISABLED);
    }
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(P.check); i++) {
        lv_obj_t *l = lv_obj_get_child(P.check, (int32_t)i);
        if (lv_obj_check_type(l, &lv_label_class)) {
            ui_set_text_color(l, on ? COLOR_ACCENT_LIGHT : COLOR_TEXT_GRAY);
            break;
        }
    }
}

static void draw(const cygm_update_status_t *s)
{
    char b[200];
    const bool busy = s->state == CYGM_UPD_DOWNLOADING || s->state == CYGM_UPD_WRITING_VOICE;
    scr_text_update_line(s, b, sizeof(b));
    ui_set_text(P.line, b);
    ui_set_text_color(P.line, s->state == CYGM_UPD_FAILED ? COLOR_TEXT_RED : COLOR_TEXT_WHITE);
    ui_set_hidden(P.line, !b[0]);
    if (P.prog) {
        ui_set_hidden(P.prog, !busy);
        if (busy) {
            scr_text_update_state(s, b, sizeof(b));
            ui_set_text(P.prog_txt, b);
            const int32_t v = s->percent > 100 ? 100 : s->percent;
            if (lv_bar_get_value(P.bar) != v) {
                lv_bar_set_value(P.bar, v, LV_ANIM_OFF);
            }
        }
    }
    if (P.install) {
        ui_set_hidden(P.install, s->state != CYGM_UPD_AVAILABLE);
    }
    if (P.check) {
        ui_set_hidden(P.check, busy || s->state == CYGM_UPD_READY);
        set_check_enabled(s->state != CYGM_UPD_CHECKING);
    }
    P.drawn = s->seq;
    P.drawn_state = s->state;
}

static void poll_cb(lv_timer_t *t)
{
    (void)t;
    cygm_update_status_t s;
    if (!P.line || !scr_update_read(&s) || (P.drawn_ok && s.seq == P.drawn)) {
        return;
    }
    const bool moved = !P.drawn_ok || s.state != P.drawn_state;
    draw(&s);
    P.drawn_ok = true;
    if (moved) {
        /* One line per state, not per percent. */
        char st[32];
        scr_text_update_state(&s, st, sizeof(st));
        printf("UPDUI page state=%u reason=%u \"%s\"\n", (unsigned)s.state, (unsigned)s.reason, st);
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

static void do_check(void *c)
{
    (void)c;
    cygm_update_status_t s;
    if (scr_update_read(&s) && s.state == CYGM_UPD_CHECKING) {
        return;
    }
    const bool beta = scr_get_i(CYGM_SETTING_SYSTEM_BETA_UPDATES, 0) != 0;
    const bool ok = cygm_update_check(beta);
    printf("UPDUI check now beta=%d: %s\n", beta, ok ? "accepted" : "refused");
    if (!ok) {
        kit_toast("Could not check now. Try again in a minute.", NULL, NULL);
    }
}

static void do_install(void *c)
{
    (void)c;
    const bool ok = cygm_update_install();
    printf("UPDUI install confirmed: %s\n", ok ? "accepted" : "refused");
    if (ok) {
        return;
    }
    cygm_update_status_t u;
    if (scr_update_read(&u) && u.state == CYGM_UPD_FAILED) {
        return;   /* the service said why; the page shows its reason */
    }
    cygm_snapshot_t s;
    bool alarm = false, time_ok = true, wifi = true;
    if (cygm_get_snapshot(&s)) {
        alarm = s.alarm_active;
        time_ok = s.time_valid;
        wifi = s.wifi_connected;
    }
    char b[64];
    scr_text_update_refused(b, sizeof(b), alarm, time_ok, wifi);
    kit_toast(b, NULL, NULL);
}

/* A row of the kit's height and card: the progress words over a bar the width of the row's inside. */
static lv_obj_t *progress_row(lv_obj_t *body)
{
    lv_obj_t *o = ui_plain(body);
    lv_obj_set_size(o, LV_PCT(100), UPD_ROW_H);
    ui_glass_card(o);
    lv_obj_set_style_pad_hor(o, UPD_INSET, 0);
    P.prog_txt = ui_label(o, &lv_font_montserrat_16, COLOR_TEXT_WHITE, "");
    lv_obj_set_pos(P.prog_txt, 0, 8);
    lv_obj_t *bar = lv_bar_create(o);
    lv_obj_remove_style_all(bar);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(bar, LV_PCT(100), UPD_BAR_H);
    lv_obj_set_pos(bar, 0, 34);
    lv_obj_set_style_anim_time(bar, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, UPD_BAR_H / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_mix(lv_color_hex(CYGM_EDGE), ui_card_color(), CYGM_EDGE_OPA), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, UPD_BAR_H / 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar, lv_color_hex(COLOR_ACCENT_BLUE), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, 0, LV_ANIM_OFF);
    P.bar = bar;
    return o;
}

void scr_update_open(const ui_flow_t *flow)
{
    (void)flow;
    lv_obj_t *b = kit_page_open("Update", NULL);
    if (!b) {
        return;
    }
    if (P.timer) {
        lv_timer_del(P.timer);
    }
    memset(&P, 0, sizeof(P));
    kit_row_info(b, "Installed", v_installed);
    P.line = scr_text(b, "", COLOR_TEXT_WHITE);
    lv_obj_add_event_cb(P.line, page_delete_cb, LV_EVENT_DELETE, NULL);
    P.prog = progress_row(b);
    P.install = kit_row_action_ex(b, "Install", do_install, NULL, KIT_HOLD_CONFIRM, k_install_card);
    P.check = kit_row_action(b, "Check now", do_check, NULL, KIT_HOLD_NONE);
    kit_row_setting(b, "Beta versions", CYGM_SETTING_SYSTEM_BETA_UPDATES);
    kit_note(b, "Beta versions are found only when you check by hand.");
    cygm_update_status_t s = {0};
    const bool have = scr_update_read(&s);
    draw(&s);
    P.drawn_ok = have;
    P.timer = lv_timer_create(poll_cb, UPD_POLL_MS, NULL);
    printf("UPDUI page open state=%u\n", (unsigned)s.state);
}
