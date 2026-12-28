/*
 * Glucose-data screens (spec C.1 SRC-1 and SRC-3, D.3): choose the glucose service, sign in to it,
 * and its account page.
 *
 * The list of services is one page; one sub-page sits above it: the sign-in form of a service, or
 * the account page of the active one. "Signing in..." and the result are drawn on the form itself,
 * so the stack never needs a third level from the settings menu, and "Sign in again" on the account
 * page replaces that page with the form. The glucose unit is on Display, not here.
 *
 * The form opens on the account keyboard, and a valid account goes straight on to the password or
 * token, in a secret keyboard whose text goes straight into cygm_source_signin() (which copies it);
 * the kit wipes the text when on_ok returns. The account the user typed stays in the form's state
 * until the page closes and is wiped then. Nothing typed is logged: lengths, tickets and reason
 * codes only.
 *
 * Each page's state is allocated through LVGL (PSRAM) and freed on LV_EVENT_DELETE of its body,
 * because the alarm takeover can delete the active screen at any time; callbacks that can outlive
 * a page reach it only through the static pointers below, which those handlers clear.
 */
#include "scr_source.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"

#include "cygm_model.h"
#include "scr_source_rules.h"
#include "scr_wifi_common.h"
#include "ui_age.h"
#include "ui_kit.h"
#include "ui_theme.h"

#define POLL_MS       NETUI_POLL_MS
#define SLOW_TICKS    (120000 / POLL_MS)   /* a first Dexcom sign-in may try three regions */

static const char k_previous[] = "Your previous glucose service is still active.";
static const char k_no_page[] = "Cannot open this page now.";

typedef struct {
    lv_obj_t *body;
    lv_timer_t *timer;
    cygm_source_status_t st;
    bool have_st;
} sroot_t;

typedef enum { F_IDLE, F_RUNNING, F_OK, F_FAILED } fphase_t;

typedef struct {
    lv_obj_t *body, *card, *head, *text, *extra, *err;
    lv_timer_t *timer;
    cygm_source_t src;
    char typed[NETUI_URL_MAX + 1];     /* the first field as typed */
    char account[NETUI_URL_MAX + 1];   /* the same after the rule (trimmed, scheme added) */
    netui_field_t ferr;
    bool err_on;                       /* the field's message is shown once it was typed or tried */
    uint32_t ticket;
    uint16_t ticks;                    /* ticks the ticket has read RUNNING */
    uint16_t miss;                     /* ticks in a row with no answer about the ticket */
    uint8_t phase;
    uint16_t reason;
    bool previous;                     /* a service was signed in when this sign-in started */
    bool forced, forced_wait;          /* a result shown by the bench console */
} form_t;

typedef struct {
    lv_obj_t *body, *err_card, *err_text, *op_card, *op_head, *op_text;
    lv_timer_t *timer;
    cygm_source_status_t st;
    bool have_st;
    cygm_snapshot_t snap;
    bool have_snap;
    uint32_t ticket;
    uint16_t miss;
} acct_t;

static sroot_t *s_sroot;
static form_t *s_form;
static acct_t *s_acct;

static void form_open(cygm_source_t s, bool ask);
static void acct_open(void);
static void ask_secret(form_t *f);

static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = p;
    while (n--) {
        *v++ = 0;
    }
}

static void entry_cancel(void *ctx)
{
    (void)ctx;
    printf("NETUI entry cancelled\n");
}

/* ---------------- sign-in form ---------------- */

static void form_delete_cb(lv_event_t *e)
{
    form_t *f = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != f->body) {
        return;
    }
    if (f->timer) {
        lv_timer_del(f->timer);
    }
    if (s_form == f) {
        s_form = NULL;
    }
    wipe(f, sizeof(*f));
    lv_mem_free(f);
}

static void form_show_err(form_t *f)
{
    const bool show = f->err_on && f->ferr != NETUI_F_OK;
    ui_set_text(f->err, show ? netui_field_text(f->src, f->ferr) : "");
    ui_set_hidden(f->err, !show);
}

/* The live test line under a sign-in that worked. False on a lock miss: keep what is shown. */
static bool live_line(const form_t *f, char *out, size_t n)
{
    cygm_snapshot_t s;
    if (!cygm_get_snapshot(&s)) {
        return false;
    }
    if (!f->forced_wait && s.have_reading && (s.state == CYGM_DATA_OK || s.state == CYGM_DATA_STALE)) {
        netui_fmt_reading(s.mgdl, s.mmol, s.age_s, out, n);
        return true;
    }
    cygm_source_status_t st;
    if (!f->forced && cygm_source_status(&st) && st.last_reason) {
        snprintf(out, n, "%s", cygm_reason_text(st.last_reason));   /* e.g. no follower on the account */
        return true;
    }
    snprintf(out, n, "Signed in, waiting for the first reading.");
    return true;
}

static void form_render(form_t *f)
{
    if (f->phase == F_IDLE) {
        ui_set_hidden(f->card, true);
        return;
    }
    ui_set_hidden(f->card, false);
    char head[64];
    char text[192];
    const char *t = text;
    bool extra = false;
    switch (f->phase) {
    case F_RUNNING:
        snprintf(head, sizeof(head), "Signing in to %s...", netui_source_name(f->src));
        t = f->ticks > SLOW_TICKS ? "Still trying. This is taking longer than usual." : "This can take a moment.";
        break;
    case F_OK:
        snprintf(head, sizeof(head), "Signed in to %s", netui_source_name(f->src));
        if (!live_line(f, text, sizeof(text))) {
            t = NULL;
        }
        break;
    default:
        /* No follower is a sign-in that worked on an account with nothing shared: not a refusal. */
        snprintf(head, sizeof(head), "%s",
                 f->reason == CYGM_R_SRC_NO_FOLLOWER ? "No readings on this account" : "Not signed in");
        t = cygm_reason_text(f->reason);
        extra = f->previous;
        break;
    }
    ui_set_text(f->head, head);
    if (t) {
        ui_set_text(f->text, t);
    }
    ui_set_hidden(f->extra, !extra);
}

static void form_tick(lv_timer_t *t)
{
    form_t *f = t->user_data;
    if (f->phase == F_RUNNING && !f->forced) {
        uint16_t reason = CYGM_R_NONE;
        const cygm_op_state_t st = netui_poll(f->ticket, &f->miss, &reason, netui_keep_awake(f->ticks));
        if (st == CYGM_OP_OK || st == CYGM_OP_FAILED) {
            f->phase = st == CYGM_OP_OK ? F_OK : F_FAILED;
            f->reason = reason;
            printf("NETUI signin ticket=%lu %s reason=%u\n", (unsigned long)f->ticket,
                   f->phase == F_OK ? "ok" : "failed", (unsigned)f->reason);
        } else if (st == CYGM_OP_IDLE) {
            f->phase = F_FAILED;
            f->reason = CYGM_R_SRC_TIMEOUT;
            printf("NETUI signin ticket=%lu: no answer about it for %u s\n", (unsigned long)f->ticket,
                   (unsigned)(NETUI_LOST_TICKS * POLL_MS / 1000));
        } else if (f->ticks < UINT16_MAX) {
            f->ticks++;
        }
    }
    if (f->phase != F_IDLE) {
        form_render(f);
    }
}

static void field_value(char *out, size_t n, void *ctx)
{
    (void)ctx;
    const form_t *f = s_form;
    if (!f || !f->typed[0]) {
        snprintf(out, n, "Not set");
        return;
    }
    snprintf(out, n, "%s", f->ferr == NETUI_F_OK ? f->account : f->typed);
}

static void field_ok(const char *text, void *ctx)
{
    (void)ctx;
    form_t *f = s_form;
    if (!f) {
        return;
    }
    snprintf(f->typed, sizeof(f->typed), "%s", text);
    f->ferr = netui_account_check(f->src, f->typed, f->account, sizeof(f->account));
    f->err_on = true;
    printf("NETUI account typed src=%d len=%u check=%d\n", (int)f->src, (unsigned)strlen(text), (int)f->ferr);
    form_show_err(f);
    if (f->ferr == NETUI_F_OK && !(f->phase == F_RUNNING && !f->forced)) {
        ask_secret(f);   /* the next field at once; a wrong account stays on the form with its message */
    }
}

static void field_edit(void *ctx)
{
    (void)ctx;
    form_t *f = s_form;
    if (!f) {
        return;
    }
    const kit_text_req_t req = {
        .title = netui_account_label(f->src),
        .initial = f->typed,
        .max_len = netui_account_max(f->src),
        .secret = false,
        .on_ok = field_ok,
        .on_cancel = entry_cancel,
    };
    kit_keyboard_open(&req);
}

static void secret_ok(const char *text, void *ctx)
{
    (void)ctx;
    form_t *f = s_form;
    if (!f) {
        return;
    }
    cygm_source_status_t before;
    bool prev = false;
    if (cygm_source_status(&before)) {
        prev = before.configured;
    } else if (s_sroot && s_sroot->have_st) {
        prev = s_sroot->st.configured;
    }
    wipe(&before, sizeof(before));
    f->previous = prev;
    f->forced = false;
    f->forced_wait = false;
    f->ticks = 0;
    f->miss = 0;
    f->ticket = cygm_source_signin(f->src, f->account, text);
    printf("NETUI signin start ticket=%lu src=%d account_len=%u secret_len=%u previous=%d\n",
           (unsigned long)f->ticket, (int)f->src, (unsigned)strlen(f->account), (unsigned)strlen(text), prev);
    f->phase = f->ticket ? F_RUNNING : F_FAILED;
    f->reason = f->ticket ? CYGM_R_NONE : CYGM_R_BUSY;
    form_render(f);
}

static void form_signin(void *ctx)
{
    (void)ctx;
    form_t *f = s_form;
    if (!f) {
        return;
    }
    if (f->phase == F_RUNNING && !f->forced) {
        netui_toast_reason(CYGM_R_BUSY);
        return;
    }
    f->ferr = netui_account_check(f->src, f->typed, f->account, sizeof(f->account));
    f->err_on = true;
    form_show_err(f);
    if (f->ferr != NETUI_F_OK) {
        printf("NETUI signin refused: field check=%d\n", (int)f->ferr);
        return;
    }
    ask_secret(f);
}

static void ask_secret(form_t *f)
{
    uint16_t mn, mx;
    netui_secret_limits(f->src, &mn, &mx);
    const kit_text_req_t req = {
        .title = netui_secret_label(f->src),
        .max_len = mx,
        .secret = true,
        .on_ok = secret_ok,
        .on_cancel = entry_cancel,
        .min_len = mn,
    };
    kit_keyboard_open(&req);
}

/* ask: open on the account keyboard (a tap on a service or Sign in again); the bench console's
 * forced pages do not. */
static void form_open(cygm_source_t s, bool ask)
{
    lv_obj_t *body = kit_page_open(netui_source_name(s), NULL);
    if (!body) {
        printf("NETUI source form not opened\n");
        kit_toast(k_no_page, NULL, NULL);
        return;
    }
    form_t *f = lv_mem_alloc(sizeof(*f));
    if (!f) {
        kit_page_close();
        return;
    }
    memset(f, 0, sizeof(*f));
    f->body = body;
    f->src = s;
    f->ferr = NETUI_F_EMPTY;
    lv_obj_add_event_cb(body, form_delete_cb, LV_EVENT_DELETE, f);
    s_form = f;
    f->card = netui_message_card(body, &f->head, &f->text);
    f->extra = netui_wrap_label(f->card, &lv_font_montserrat_16, COLOR_TEXT_WHITE, k_previous);
    ui_set_hidden(f->card, true);
    ui_set_hidden(f->extra, true);
    netui_note(body, &lv_font_montserrat_14, netui_source_note(s));
    kit_row_nav(body, netui_account_label(s), field_value, field_edit, NULL);
    f->err = netui_note(body, &lv_font_montserrat_14, "");
    ui_set_text_color(f->err, COLOR_RED);
    ui_set_hidden(f->err, true);
    kit_row_action(body, "Sign in", form_signin, NULL, KIT_HOLD_NONE);
    f->timer = lv_timer_create(form_tick, POLL_MS, f);
    printf("NETUI source form open src=%d\n", (int)s);
    if (ask) {
        field_edit(NULL);
    }
}

/* ---------------- account page ---------------- */

static void acct_delete_cb(lv_event_t *e)
{
    acct_t *a = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != a->body) {
        return;
    }
    if (a->timer) {
        lv_timer_del(a->timer);
    }
    if (s_acct == a) {
        s_acct = NULL;
    }
    lv_mem_free(a);
}

static void acct_account_value(char *out, size_t n, void *ctx)
{
    (void)ctx;
    const acct_t *a = s_acct;
    if (!a || !a->have_st || !a->st.configured) {
        snprintf(out, n, "Not signed in");
        return;
    }
    snprintf(out, n, "%s", a->st.account_masked[0] ? a->st.account_masked : "Signed in");
}

static void acct_region_value(char *out, size_t n, void *ctx)
{
    (void)ctx;
    const acct_t *a = s_acct;
    snprintf(out, n, "%s", netui_region_text(a && a->have_st ? a->st.region : 0));
}

static void acct_reading_value(char *out, size_t n, void *ctx)
{
    (void)ctx;
    const acct_t *a = s_acct;
    if (!a || !a->have_snap || !a->snap.have_reading) {
        snprintf(out, n, "None yet");
        return;
    }
    char v[12], age[32];
    ui_fmt_glucose(a->snap.mgdl, a->snap.mmol, v, sizeof(v));
    ui_fmt_ago(a->snap.age_s, false, age, sizeof(age));
    snprintf(out, n, "%s %s, %s", v, a->snap.mmol ? "mmol/L" : "mg/dL", age);
}

static void acct_update_value(char *out, size_t n, void *ctx)
{
    (void)ctx;
    const acct_t *a = s_acct;
    if (!a || !a->have_st || !a->have_snap || !a->st.last_ok || !a->snap.time_valid) {
        snprintf(out, n, "Not yet");
        return;
    }
    const long d = (long)(a->snap.now - a->st.last_ok);
    ui_fmt_ago(d > 0 ? (int)d : 0, true, out, n);
}

static void acct_refresh(acct_t *a)
{
    if (cygm_source_status(&a->st)) {
        a->have_st = true;
    }
    if (cygm_get_snapshot(&a->snap)) {
        a->have_snap = true;
    }
    const bool err = a->have_st && a->st.last_reason != CYGM_R_NONE;
    ui_set_hidden(a->err_card, !err);
    if (err) {
        ui_set_text(a->err_text, cygm_reason_text(a->st.last_reason));
    }
}

static void acct_close_signed_out(void *arg)
{
    (void)arg;
    if (s_acct && netui_page_active(s_acct->body)) {
        kit_page_close();
        kit_toast("Signed out.", NULL, NULL);
    }
}

static void acct_tick(lv_timer_t *t)
{
    acct_t *a = t->user_data;
    if (a->ticket) {
        uint16_t reason = CYGM_R_NONE;
        const cygm_op_state_t st = netui_poll(a->ticket, &a->miss, &reason, false);
        if (st != CYGM_OP_RUNNING) {
            printf("NETUI signout ticket=%lu %s reason=%u\n", (unsigned long)a->ticket,
                   st == CYGM_OP_OK ? "ok" : st == CYGM_OP_IDLE ? "lost" : "failed", (unsigned)reason);
            a->ticket = 0;
            if (st == CYGM_OP_OK) {
                lv_async_call(acct_close_signed_out, NULL);
                return;
            }
            /* Why, and what to try: the reason table's whole sentence (a lost ticket has none). */
            ui_set_text(a->op_head, "Not signed out");
            ui_set_text(a->op_text, cygm_reason_text(st == CYGM_OP_IDLE ? UINT16_MAX : reason));
            ui_set_hidden(a->op_card, false);
            lv_obj_scroll_to_y(a->body, 0, LV_ANIM_OFF);
        }
    }
    acct_refresh(a);
}

static void acct_again_async(void *arg)
{
    (void)arg;
    acct_t *a = s_acct;
    if (!a || !netui_page_active(a->body)) {
        return;
    }
    const cygm_source_t s = a->have_st ? a->st.source : CYGM_SRC_NIGHTSCOUT;
    kit_page_close();
    form_open(s, true);
}

/* Inside the click of a row on the page it replaces: deferred. */
static void acct_again(void *ctx)
{
    (void)ctx;
    lv_async_call(acct_again_async, NULL);
}

/* The confirmation card's button (KIT_HOLD_CONFIRM): runs after the card closed. */
static void acct_signout(void *ctx)
{
    (void)ctx;
    acct_t *a = s_acct;
    if (!a) {
        return;
    }
    if (a->ticket) {
        netui_toast_reason(CYGM_R_BUSY);   /* the last sign-out still runs */
        return;
    }
    a->ticket = cygm_source_signout();
    a->miss = 0;
    printf("NETUI signout ticket=%lu\n", (unsigned long)a->ticket);
    if (!a->ticket) {
        netui_toast_reason(CYGM_R_BUSY);
        return;
    }
    ui_set_hidden(a->op_card, true);
}

static void acct_open(void)
{
    cygm_source_status_t st;
    memset(&st, 0, sizeof(st));
    bool have = cygm_source_status(&st);
    if (!have && s_sroot && s_sroot->have_st) {
        st = s_sroot->st;   /* lock miss: the list's copy from at most 250 ms ago */
        have = true;
    }
    const char *title = have && st.configured ? netui_source_name(st.source) : "Glucose data";
    lv_obj_t *body = kit_page_open(title, NULL);
    if (!body) {
        printf("NETUI account page not opened\n");
        kit_toast(k_no_page, NULL, NULL);
        return;
    }
    acct_t *a = lv_mem_alloc(sizeof(*a));
    if (!a) {
        kit_page_close();
        return;
    }
    memset(a, 0, sizeof(*a));
    a->body = body;
    a->st = st;
    a->have_st = have;
    lv_obj_add_event_cb(body, acct_delete_cb, LV_EVENT_DELETE, a);
    s_acct = a;
    /* What went wrong first, then the two actions where the finger already is, then the details. */
    a->op_card = netui_message_card(body, &a->op_head, &a->op_text);
    ui_set_hidden(a->op_card, true);
    lv_obj_t *head;
    a->err_card = netui_message_card(body, &head, &a->err_text);
    ui_set_text(head, "Last problem");
    kit_row_action(body, "Sign in again", acct_again, NULL, KIT_HOLD_NONE);
    kit_row_action_ex(body, "Sign out", acct_signout, NULL, KIT_HOLD_CONFIRM,
                      "The device stops showing readings until you sign in again. Wi-Fi networks and "
                      "settings are kept.");
    kit_row_info(body, "Account", acct_account_value);
    if (have && st.source == CYGM_SRC_DEXCOM) {
        kit_row_info(body, "Region", acct_region_value);
    }
    kit_row_info(body, "Latest reading", acct_reading_value);
    kit_row_info(body, "Last update", acct_update_value);
    acct_refresh(a);
    a->timer = lv_timer_create(acct_tick, POLL_MS, a);
    printf("NETUI account page open configured=%d src=%d\n", have && st.configured, (int)st.source);
}

/* ---------------- the glucose services (root) ---------------- */

static bool is_active(const sroot_t *r, cygm_source_t s)
{
    return r && r->have_st && r->st.configured && r->st.source == s;
}

/* The state of each service, in the settings root's words: the one in use is signed in unless its
 * sign-in was refused since. */
static void src_value(char *out, size_t n, void *ctx)
{
    const cygm_source_t s = (cygm_source_t)(intptr_t)ctx;
    const sroot_t *r = s_sroot;
    if (!is_active(r, s)) {
        snprintf(out, n, "Not signed in");
        return;
    }
    cygm_snapshot_t snap;
    const char *state = cygm_get_snapshot(&snap) && snap.state == CYGM_DATA_AUTH ? "Not signed in" : "Signed in";
    if (r->st.account_masked[0]) {
        snprintf(out, n, "%s, %s", state, r->st.account_masked);
    } else {
        snprintf(out, n, "%s", state);
    }
}

static void src_open(void *ctx)
{
    const cygm_source_t s = (cygm_source_t)(intptr_t)ctx;
    if (is_active(s_sroot, s)) {
        acct_open();
    } else {
        form_open(s, true);
    }
}

static void sroot_tick(lv_timer_t *t)
{
    sroot_t *r = t->user_data;
    if (cygm_source_status(&r->st)) {
        r->have_st = true;
    }
}

static void sroot_delete_cb(lv_event_t *e)
{
    sroot_t *r = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != r->body) {
        return;
    }
    if (r->timer) {
        lv_timer_del(r->timer);
    }
    if (s_sroot == r) {
        s_sroot = NULL;
    }
    lv_mem_free(r);
}

void scr_source_open(const ui_flow_t *flow)
{
    kit_page_opts_t o;
    if (!netui_flow_opts(flow, &o)) {
        netui_flow_failed(flow, &o);
        return;
    }
    lv_obj_t *body = kit_page_open("Glucose data", &o);
    if (!body) {
        netui_flow_failed(flow, &o);
        return;
    }
    sroot_t *r = lv_mem_alloc(sizeof(*r));
    if (!r) {
        netui_note(body, &lv_font_montserrat_16, "Not enough memory to show the glucose services.");
        return;
    }
    memset(r, 0, sizeof(*r));
    r->body = body;
    r->have_st = cygm_source_status(&r->st);
    lv_obj_add_event_cb(body, sroot_delete_cb, LV_EVENT_DELETE, r);
    s_sroot = r;
    netui_note(body, &lv_font_montserrat_14,
               "Choose the glucose service the readings come from. A new sign-in takes over only once it works.");
    for (int s = CYGM_SRC_DEXCOM; s <= CYGM_SRC_NIGHTSCOUT; s++) {
        kit_row_nav(body, netui_source_name((cygm_source_t)s), src_value, src_open, (void *)(intptr_t)s);
    }
    r->timer = lv_timer_create(sroot_tick, POLL_MS, r);
    printf("NETUI source open wizard=%d configured=%d\n", flow ? flow->wizard : 0, r->have_st && r->st.configured);
}

/* ---------------- bench console evidence (console_netui.c) ---------------- */

#if CONFIG_CYGM_BENCH_CONSOLE
bool scr_source_show_form(cygm_source_t s)
{
    kit_close_all();
    scr_source_open(NULL);
    if (!s_sroot) {
        return false;
    }
    form_open(s, false);
    return s_form != NULL;
}

bool scr_source_show_account(void)
{
    kit_close_all();
    scr_source_open(NULL);
    if (!s_sroot) {
        return false;
    }
    acct_open();
    return s_acct != NULL;
}

bool scr_source_show_result(cygm_source_t s, netui_src_show_t what, uint16_t reason, bool previous)
{
    if (!scr_source_show_form(s)) {
        return false;
    }
    form_t *f = s_form;
    /* Fictional accounts for screenshots: nothing real reaches a picture. */
    static const char *const k_example[] = {"cygm.bench", "bench@example.com", "cygm-bench.example.com"};
    snprintf(f->typed, sizeof(f->typed), "%s", k_example[s]);
    f->ferr = netui_account_check(f->src, f->typed, f->account, sizeof(f->account));
    f->forced = true;
    f->forced_wait = what == NETUI_SRC_WAIT;
    f->previous = previous;
    f->phase = what == NETUI_SRC_RUNNING ? F_RUNNING : what == NETUI_SRC_FAILED ? F_FAILED : F_OK;
    f->reason = reason;
    form_render(f);
    return true;
}
#endif /* CONFIG_CYGM_BENCH_CONSOLE */
