/*
 * Wi-Fi screens (spec C.1 NET-1 and NET-3, D.3, D.4).
 *
 * The page stack is three deep and the settings root is the first page, so the whole manager is
 * one page, short lists first: the status row, the saved networks (each listed once, the one in
 * use with its signal), the other networks nearby, the 2.4 GHz note, Scan again and Add hidden
 * network. One sub-page sits above it at a time: the join page, a saved network's page, or the
 * status page; a saved network's Join replaces its page with the join, so the stack never grows.
 * Opened from the home Wi-Fi icon, the status page is itself the first page and can open the
 * manager above it.
 *
 * A passphrase is never kept: the keyboard's text goes straight into cygm_wifi_join(), which
 * copies it, and the kit wipes the text when on_ok returns; a retry asks for it again. Network
 * names are never logged: log lines carry lengths, tickets and reason codes only.
 *
 * Each page's state is allocated through LVGL (PSRAM) and freed on LV_EVENT_DELETE of its body,
 * because the alarm takeover can delete the active screen at any time. Callbacks that can run
 * after a page has gone (a keyboard's cancel, a deferred action) reach state only through the
 * static pointers below, which those DELETE handlers clear.
 */
#include "scr_wifi.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"

#include "cygm_model.h"
#include "cygm_ops.h"
#include "scr_wifi_common.h"
#include "scr_wifi_rules.h"
#include "ui_kit.h"
#include "ui_theme.h"

#define POLL_MS       NETUI_POLL_MS
#define SCAN_MAX      20          /* cygm_wifi_scan_results() returns at most this many */
#define SAVED_MAX     8
#define ROW_H         56
#define ROW_INSET     NETUI_ROW_INSET
#define LABEL_PCT     76          /* row labels leave the right of the row to the lock and bars */
#define SLOW_TICKS    (120000 / POLL_MS)   /* a join holds the network task for about a minute */
#define BAR_OFF       0x2B3A5C

static const char k_no_page[] = "Cannot open this page now.";
static const char k_no_enterprise[] = "Work or school sign-in is not supported yet.";
static const char k_slow[] = "Still trying. This is taking longer than usual.";

/* The saved list in priority order (tried first, first). */
static size_t read_saved(cygm_saved_net_t *v, size_t max)
{
    const size_t n = cygm_wifi_saved(v, max);
    for (size_t i = 1; i < n; i++) {
        const cygm_saved_net_t x = v[i];
        size_t j = i;
        while (j > 0 && v[j - 1].priority > x.priority) {
            v[j] = v[j - 1];
            j--;
        }
        v[j] = x;
    }
    return n;
}

/* cygm_wifi_saved() also answers 0 on a lock miss, so an empty list is believed only on the second
 * read in a row, when the list had networks or nothing was believed yet. False: ignore this read. */
static bool saved_believe(size_t n, size_t had, bool *known, uint8_t *zero)
{
    if (n == 0 && (had > 0 || !*known) && ++*zero < 2) {
        return false;
    }
    *zero = 0;
    *known = true;
    return true;
}

/* The snapshot carries no network name, so the one in use is taken to be the saved network that
 * connected last. */
static const char *current_ssid(const cygm_saved_net_t *v, size_t n, bool connected)
{
    if (!connected) {
        return NULL;
    }
    const cygm_saved_net_t *best = NULL;
    for (size_t i = 0; i < n; i++) {
        if (v[i].last_ok && (!best || v[i].last_ok > best->last_ok)) {
            best = &v[i];
        }
    }
    return best ? best->ssid : NULL;
}

/* ---------------- state ---------------- */

typedef struct {
    lv_obj_t *body, *list, *list_msg, *saved_head, *saved_box;
    lv_timer_t *timer;
    uint32_t scan_ticket;
    uint16_t scan_miss;          /* ticks with no answer about the scan (or no ticket given) */
    uint8_t scan_reads;          /* empty result reads left before "none found" is believed */
    bool scanning, scan_lost;
    uint16_t scan_reason;        /* the last scan's failure, 0 none */
    cygm_ap_t ap[SCAN_MAX];
    size_t n_ap;
    cygm_saved_net_t saved[SAVED_MAX];
    size_t n_saved;
    uint8_t saved_zero;
    bool saved_known;            /* a saved-list read has been believed */
    cygm_snapshot_t snap;
    bool have_snap;
    uint8_t tick;
} root_t;

/* J_OPEN_SAVED: refused before any join, a saved name with no password (netui_open_saved_text()). */
typedef enum { J_RUNNING, J_OK, J_FAILED, J_INVALID, J_OPEN_SAVED } jphase_t;

typedef struct {
    lv_obj_t *body, *head, *text, *actions;
    lv_timer_t *timer;
    char ssid[NETUI_SSID_MAX + 1];
    bool hidden, secured, forced, known_secured;
    uint32_t ticket;
    uint16_t ticks;              /* ticks the ticket has read RUNNING */
    uint16_t miss;               /* ticks in a row with no answer about the ticket */
    uint8_t phase, shown_phase;
    uint16_t reason, shown_reason;
    bool shown;
} join_t;

enum { E_OP_NONE, E_OP_PRIO, E_OP_FORGET };

typedef struct {
    lv_obj_t *body, *card, *head, *text;   /* the card says why an operation did not work */
    lv_timer_t *timer;
    char ssid[NETUI_SSID_MAX + 1];
    int pos, count;              /* place in the order (0 = tried first) of count */
    bool found;
    uint8_t auth;                /* from the last scan, when it found the network */
    uint32_t ticket;
    uint8_t op;                  /* E_OP_* while a ticket runs */
    uint8_t tick;
    uint16_t miss;
} ent_t;

typedef struct {
    lv_obj_t *body, *head, *text;
    lv_timer_t *timer;
    cygm_saved_net_t saved[SAVED_MAX];
    size_t n_saved;
    uint8_t saved_zero;
    bool saved_known;
    bool is_root;
    uint8_t tick;
} stat_t;

static root_t *s_root;
static join_t *s_join;
static ent_t *s_ent;
static stat_t *s_stat;

/* The network a password is being typed for (a name, not a credential). */
static struct {
    char ssid[NETUI_SSID_MAX + 1];
    bool hidden;
} s_pend;

#if CONFIG_CYGM_BENCH_CONSOLE
/* What the status page reads in place of the snapshot (scr_wifi_force_status(), bench only). */
static struct {
    bool on, connected;
    int8_t rssi;
    uint32_t faults;
    uint16_t reason;
} s_force;
#endif

static void root_saved_refresh(void);
static void ent_open(int index);
static void stat_open(const ui_flow_t *flow, bool is_root);
static void ask_password(const char *ssid, bool hidden);

/* ---------------- join page ---------------- */

static void join_delete_cb(lv_event_t *e)
{
    join_t *j = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != j->body) {
        return;
    }
    if (j->timer) {
        lv_timer_del(j->timer);
    }
    if (s_join == j) {
        s_join = NULL;
    }
    lv_mem_free(j);
}

static void join_close_async(void *arg)
{
    (void)arg;
    if (s_join && netui_page_active(s_join->body)) {
        kit_page_close();
        root_saved_refresh();
    }
}

static void join_retry_async(void *arg);

/* Row actions run inside the click of a row that join_render() may delete: defer them. */
static void act_retry(void *ctx)
{
    (void)ctx;
    lv_async_call(join_retry_async, NULL);
}

static void act_close(void *ctx)
{
    (void)ctx;
    lv_async_call(join_close_async, NULL);
}

static void join_render(join_t *j)
{
    char head[64];
    char text[64];
    const char *t = text;
    text[0] = '\0';
    switch (j->phase) {
    case J_RUNNING:
        snprintf(head, sizeof(head), "Joining %s...", j->ssid);
        t = j->ticks > SLOW_TICKS ? k_slow : "This can take up to a minute.";
        break;
    case J_OK:
        /* The title is the outcome; the body adds only what the title does not say. */
        snprintf(head, sizeof(head), "%s", netui_join_title(j->reason, true));
        if (j->reason == CYGM_R_WIFI_NO_INTERNET) {
            t = netui_reason_rest(j->reason);
        } else {
            cygm_snapshot_t s;
            if (cygm_get_snapshot(&s) && s.wifi_connected) {
                snprintf(text, sizeof(text), "Signal: %s.", netui_signal_word(netui_signal(s.wifi_rssi)));
            } else {
                t = lv_label_get_text(j->text);   /* lock miss: keep the line shown */
            }
        }
        break;
    case J_INVALID:
        snprintf(head, sizeof(head), "Check the password");
        t = netui_pass_text((netui_pass_t)j->reason);
        break;
    case J_OPEN_SAVED:
        snprintf(head, sizeof(head), "%s", netui_open_saved_title());
        t = netui_open_saved_text(j->known_secured);
        break;
    default:
        snprintf(head, sizeof(head), "%s", netui_join_title(j->reason, false));
        t = netui_reason_rest(j->reason);
        break;
    }
    ui_set_text(j->head, head);
    if (t != lv_label_get_text(j->text)) {
        ui_set_text(j->text, t);
    }
    if (j->shown && j->shown_phase == j->phase && j->shown_reason == j->reason) {
        return;
    }
    j->shown = true;
    j->shown_phase = j->phase;
    j->shown_reason = j->reason;
    lv_obj_clean(j->actions);
    if (j->phase == J_OK) {
        kit_row_action(j->actions, "Done", act_close, NULL, KIT_HOLD_NONE);
    } else if (j->phase == J_OPEN_SAVED) {
        kit_row_action(j->actions, "Choose another network", act_close, NULL, KIT_HOLD_NONE);
    } else if (j->phase != J_RUNNING) {
        /* The passphrase is not kept, so on a secured network both actions ask for it again; the
         * label follows what went wrong. */
        const bool pw = j->phase == J_INVALID || (j->secured && j->reason == CYGM_R_WIFI_WRONG_PASSWORD);
        kit_row_action(j->actions, pw ? "Change password" : "Try again", act_retry, NULL, KIT_HOLD_NONE);
        kit_row_action(j->actions, "Choose another network", act_close, NULL, KIT_HOLD_NONE);
    }
}

static void join_tick(lv_timer_t *t)
{
    join_t *j = t->user_data;
    if (j->phase == J_RUNNING && !j->forced) {
        uint16_t reason = CYGM_R_NONE;
        const cygm_op_state_t st = netui_poll(j->ticket, &j->miss, &reason, netui_keep_awake(j->ticks));
        if (st == CYGM_OP_OK || st == CYGM_OP_FAILED) {
            j->phase = st == CYGM_OP_OK ? J_OK : J_FAILED;
            j->reason = reason;
            printf("NETUI join ticket=%lu %s reason=%u\n", (unsigned long)j->ticket,
                   j->phase == J_OK ? "ok" : "failed", (unsigned)j->reason);
        } else if (st == CYGM_OP_IDLE) {
            j->phase = J_FAILED;
            j->reason = CYGM_R_WIFI_TIMEOUT;
            printf("NETUI join ticket=%lu: no answer about it for %u s\n", (unsigned long)j->ticket,
                   (unsigned)(NETUI_LOST_TICKS * POLL_MS / 1000));
        } else if (j->ticks < UINT16_MAX) {
            j->ticks++;
        }
    }
    join_render(j);
}

/* The join page for ssid: the one on screen when the password was typed again over it, else a
 * new page above the Wi-Fi list. */
static join_t *join_page(const char *ssid, bool hidden, bool secured)
{
    join_t *j = s_join;
    if (!(j && netui_page_active(j->body))) {
        lv_obj_t *body = kit_page_open(ssid, NULL);
        if (!body) {
            printf("NETUI join page not opened\n");
            kit_toast(k_no_page, NULL, NULL);
            return NULL;
        }
        j = lv_mem_alloc(sizeof(*j));
        if (!j) {
            printf("NETUI join page: no memory\n");
            kit_page_close();
            return NULL;
        }
        memset(j, 0, sizeof(*j));
        j->body = body;
        lv_obj_add_event_cb(body, join_delete_cb, LV_EVENT_DELETE, j);
        netui_message_card(body, &j->head, &j->text);
        j->actions = netui_column(body);
        j->timer = lv_timer_create(join_tick, POLL_MS, j);
        s_join = j;
    }
    if (ssid != j->ssid) {   /* a retry passes the page's own name: never copy a buffer onto itself */
        snprintf(j->ssid, sizeof(j->ssid), "%s", ssid);
    }
    j->hidden = hidden;
    j->secured = secured;
    j->forced = false;
    j->ticket = 0;
    j->ticks = 0;
    j->miss = 0;
    return j;
}

/* Whether ssid is saved, and its entry. A read of 0 may be a 2 ms lock miss, so the service is asked
 * again and the Wi-Fi page's own copy is consulted before "not saved" is believed. */
static bool saved_entry(const char *ssid, cygm_saved_net_t *out)
{
    cygm_saved_net_t v[SAVED_MAX];
    size_t n = 0;
    for (int i = 0; i < 3 && n == 0; i++) {
        n = cygm_wifi_saved(v, SAVED_MAX);
    }
    const cygm_saved_net_t *list = v;
    if (n == 0 && s_root) {
        list = s_root->saved;
        n = s_root->n_saved;
    }
    for (size_t i = 0; i < n; i++) {
        if (strcmp(list[i].ssid, ssid) == 0) {
            *out = list[i];
            return true;
        }
    }
    return false;
}

/* Every join from these screens goes through here. A saved name is never joined with no password:
 * the core would keep the empty one in place of the stored password (and drop the WPA2-only mark
 * for the attempt), and an open access point can broadcast any name. */
static void join_start(const char *ssid, const char *pass, bool hidden, bool secured)
{
    join_t *j = join_page(ssid, hidden, secured);
    if (!j) {
        return;
    }
    cygm_saved_net_t e;
    if ((pass == NULL || pass[0] == '\0') && saved_entry(ssid, &e)) {
        printf("NETUI join refused: no password for a saved name (name_len=%u wpa2_only=%d)\n",
               (unsigned)strlen(ssid), e.wpa2_only);
        j->known_secured = e.wpa2_only;
        j->phase = J_OPEN_SAVED;
        j->reason = CYGM_R_NONE;
        join_render(j);
        return;
    }
    const uint32_t t = cygm_wifi_join(ssid, pass, hidden);
    printf("NETUI join start ticket=%lu name_len=%u pass_len=%u hidden=%d\n", (unsigned long)t, (unsigned)strlen(ssid),
           (unsigned)(pass ? strlen(pass) : 0), hidden);
    j->ticket = t;
    j->phase = t ? J_RUNNING : J_FAILED;
    j->reason = t ? CYGM_R_NONE : CYGM_R_BUSY;
    join_render(j);
}

static void join_retry_async(void *arg)
{
    (void)arg;
    join_t *j = s_join;
    if (!j || !netui_page_active(j->body)) {
        return;
    }
    if (j->secured) {
        ask_password(j->ssid, j->hidden);
    } else {
        join_start(j->ssid, NULL, j->hidden, false);
    }
}

/* ---------------- the keyboards ---------------- */

static void pass_ok(const char *text, void *ctx)
{
    (void)ctx;
    const netui_pass_t v = netui_pass_check(text, s_pend.hidden);
    printf("NETUI password typed len=%u check=%d\n", (unsigned)strlen(text), (int)v);
    if (v != NETUI_PASS_OK) {
        join_t *j = join_page(s_pend.ssid, s_pend.hidden, true);
        if (j) {
            j->phase = J_INVALID;
            j->reason = (uint16_t)v;
            join_render(j);
        }
        return;
    }
    /* A hidden network's retry asks for the password again even when none was typed: "wrong
     * password" on a network first tried as open needs one. */
    join_start(s_pend.ssid, text[0] ? text : NULL, s_pend.hidden, text[0] != '\0' || s_pend.hidden);
}

static void entry_cancel(void *ctx)
{
    (void)ctx;
    printf("NETUI entry cancelled\n");
}

/* A hidden network's password may be empty (an open network); a listed secured one may not. */
static void ask_password(const char *ssid, bool hidden)
{
    if (ssid != s_pend.ssid) {
        snprintf(s_pend.ssid, sizeof(s_pend.ssid), "%s", ssid);
    }
    s_pend.hidden = hidden;
    const kit_text_req_t req = {
        .title = s_pend.ssid,
        .max_len = NETUI_PASS_KEY,
        .secret = true,
        .on_ok = pass_ok,
        .on_cancel = entry_cancel,
        .min_len = hidden ? 0 : NETUI_PASS_MIN,
    };
    kit_keyboard_open(&req);
}

static void hidden_name_ok(const char *text, void *ctx)
{
    (void)ctx;
    const netui_ssid_t v = netui_ssid_check(text);
    printf("NETUI hidden name typed len=%u check=%d\n", (unsigned)strlen(text), (int)v);
    if (v != NETUI_SSID_OK) {
        kit_toast(netui_ssid_text(v), NULL, NULL);
        return;
    }
    ask_password(text, true);
}

/* A join from the list or from a saved network's page: an open network at once, a secured one
 * through the password entry (none is kept, so a saved one asks again). */
static void join_network(const char *ssid, uint8_t auth)
{
    switch (netui_auth_kind(auth)) {
    case NETUI_AUTH_OPEN:
        join_start(ssid, NULL, false, false);
        break;
    case NETUI_AUTH_PASSWORD:
        ask_password(ssid, false);
        break;
    default:
        kit_toast(k_no_enterprise, NULL, NULL);
        break;
    }
}

static void hidden_start(void *ctx)
{
    (void)ctx;
    const kit_text_req_t req = {
        .title = "Hidden network name",
        .max_len = NETUI_SSID_MAX,
        .secret = false,
        .on_ok = hidden_name_ok,   /* refuses an empty name with its own sentence */
        .on_cancel = entry_cancel,
    };
    kit_keyboard_open(&req);
}

/* ---------------- a saved network's page ---------------- */

static void ent_delete_cb(lv_event_t *e)
{
    ent_t *x = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != x->body) {
        return;
    }
    if (x->timer) {
        lv_timer_del(x->timer);
    }
    if (s_ent == x) {
        s_ent = NULL;
    }
    lv_mem_free(x);
}

/* Finds the network in the saved list again: its place, and whether it is still saved. */
static void ent_reload(ent_t *x)
{
    cygm_saved_net_t v[SAVED_MAX];
    const size_t n = read_saved(v, SAVED_MAX);
    if (n == 0) {
        return;   /* a lock miss reads as empty; keep what is shown */
    }
    x->found = false;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(v[i].ssid, x->ssid) == 0) {
            x->pos = (int)i;
            x->found = true;
        }
    }
    x->count = (int)n;
}

static void ent_order_value(char *out, size_t n, void *ctx)
{
    (void)ctx;
    const ent_t *x = s_ent;
    if (!x || !x->found) {
        snprintf(out, n, "Not saved");
        return;
    }
    char o[16];
    netui_ordinal(x->pos + 1, o, sizeof(o));
    snprintf(out, n, "Tried %s of %d", o, x->count);
}

/* The page's own operation still runs: say so rather than ignore the tap. */
static bool ent_busy(const ent_t *x)
{
    if (x->op == E_OP_NONE) {
        return false;
    }
    netui_toast_reason(CYGM_R_BUSY);
    return true;
}

/* What did not work and why: the reason table's whole sentence, cause and next step. */
static void ent_show_fail(ent_t *x, const char *what, uint16_t reason)
{
    ui_set_text(x->head, what);
    ui_set_text(x->text, cygm_reason_text(reason));
    ui_set_hidden(x->card, false);
    lv_obj_scroll_to_y(x->body, 0, LV_ANIM_OFF);
}

static void ent_move(int dir)
{
    ent_t *x = s_ent;
    if (!x || ent_busy(x)) {
        return;
    }
    const int to = x->pos + dir;
    if (to < 0 || to >= x->count) {
        kit_toast(dir < 0 ? "Already tried first." : "Already tried last.", NULL, NULL);
        return;
    }
    x->ticket = cygm_wifi_set_priority(x->ssid, (uint8_t)to);
    printf("NETUI priority ticket=%lu %d->%d\n", (unsigned long)x->ticket, x->pos, to);
    if (!x->ticket) {
        netui_toast_reason(CYGM_R_BUSY);
        return;
    }
    ui_set_hidden(x->card, true);
    x->op = E_OP_PRIO;
    x->miss = 0;
}

static void ent_up(void *ctx) { (void)ctx; ent_move(-1); }
static void ent_down(void *ctx) { (void)ctx; ent_move(+1); }

/* The confirmation card's button (KIT_HOLD_CONFIRM): runs after the card closed. */
static void ent_forget(void *ctx)
{
    (void)ctx;
    ent_t *x = s_ent;
    if (!x || ent_busy(x)) {
        return;
    }
    x->ticket = cygm_wifi_forget(x->ssid);
    printf("NETUI forget ticket=%lu\n", (unsigned long)x->ticket);
    if (!x->ticket) {
        netui_toast_reason(CYGM_R_BUSY);
        return;
    }
    ui_set_hidden(x->card, true);
    x->op = E_OP_FORGET;
    x->miss = 0;
}

static void ent_close_forgotten(void *arg)
{
    (void)arg;
    if (s_ent && netui_page_active(s_ent->body)) {
        kit_page_close();
        root_saved_refresh();
        kit_toast("Network forgotten.", NULL, NULL);
    }
}

/* Join replaces this page with the join, as Sign in again does on the account page: from the
 * settings root this page is the third, the most the stack holds. */
static void ent_join_async(void *arg)
{
    (void)arg;
    const ent_t *x = s_ent;
    if (!x || !netui_page_active(x->body)) {
        return;
    }
    char ssid[NETUI_SSID_MAX + 1];
    snprintf(ssid, sizeof(ssid), "%s", x->ssid);
    const uint8_t auth = x->auth;
    printf("NETUI saved network join name_len=%u auth=%u\n", (unsigned)strlen(ssid), (unsigned)auth);
    kit_page_close();
    join_network(ssid, auth);
}

/* Inside the click of a row on the page it replaces: deferred. */
static void ent_join(void *ctx)
{
    (void)ctx;
    if (s_ent && !ent_busy(s_ent)) {
        lv_async_call(ent_join_async, NULL);
    }
}

static void ent_tick(lv_timer_t *t)
{
    ent_t *x = t->user_data;
    if (x->op != E_OP_NONE) {
        uint16_t reason = CYGM_R_NONE;
        const cygm_op_state_t st = netui_poll(x->ticket, &x->miss, &reason, false);
        if (st != CYGM_OP_RUNNING) {
            const uint8_t op = x->op;
            x->op = E_OP_NONE;
            printf("NETUI %s ticket=%lu %s reason=%u\n", op == E_OP_FORGET ? "forget" : "priority",
                   (unsigned long)x->ticket, st == CYGM_OP_OK ? "ok" : st == CYGM_OP_IDLE ? "lost" : "failed",
                   (unsigned)reason);
            if (st != CYGM_OP_OK) {
                /* A ticket nothing answered about has no reason: the generic sentence. */
                ent_show_fail(x, op == E_OP_FORGET ? "Not forgotten" : "Order not changed",
                              st == CYGM_OP_IDLE ? UINT16_MAX : reason);
            } else if (op == E_OP_FORGET) {
                lv_async_call(ent_close_forgotten, NULL);
                return;
            }
            ent_reload(x);
        }
    }
    if (++x->tick % 4 == 0) {
        ent_reload(x);
    }
}

/* The last scan's entry for ssid: the network is in range. NULL when the scan did not find it. */
static const cygm_ap_t *scan_find(const root_t *r, const char *ssid)
{
    for (size_t i = 0; i < r->n_ap; i++) {
        if (strcmp(r->ap[i].ssid, ssid) == 0) {
            return &r->ap[i];
        }
    }
    return NULL;
}

/* The saved network the device is connected to. */
static bool in_use(const root_t *r, const char *ssid)
{
    const char *cur = current_ssid(r->saved, r->n_saved, r->have_snap && r->snap.wifi_connected);
    return cur && strcmp(cur, ssid) == 0;
}

static void ent_open(int index)
{
    root_t *r = s_root;
    if (!r || index < 0 || (size_t)index >= r->n_saved) {
        return;
    }
    lv_obj_t *body = kit_page_open(r->saved[index].ssid, NULL);
    if (!body) {
        printf("NETUI saved page not opened\n");
        kit_toast(k_no_page, NULL, NULL);
        return;
    }
    ent_t *x = lv_mem_alloc(sizeof(*x));
    if (!x) {
        kit_page_close();
        return;
    }
    memset(x, 0, sizeof(*x));
    x->body = body;
    snprintf(x->ssid, sizeof(x->ssid), "%s", r->saved[index].ssid);
    x->pos = index;
    x->count = (int)r->n_saved;
    x->found = true;
    lv_obj_add_event_cb(body, ent_delete_cb, LV_EVENT_DELETE, x);
    s_ent = x;
    x->card = netui_message_card(body, &x->head, &x->text);
    ui_set_hidden(x->card, true);
    /* The actions first, where the finger is; the order, used least, last. Join only for a network
     * the last scan found that is not the one in use, and never as an open join: a saved name seen
     * as open may be another access point using it, and joining it would replace the stored
     * password (join_start() refuses it too). Auto-join and WPA2-only are not shown: the operations
     * service has no way to change them. */
    const cygm_ap_t *ap = scan_find(r, x->ssid);
    if (ap && !in_use(r, x->ssid)) {
        if (netui_auth_kind(ap->auth) == NETUI_AUTH_OPEN) {
            lv_obj_t *head, *text;
            netui_message_card(body, &head, &text);
            ui_set_text(head, netui_open_saved_title());
            ui_set_text(text, netui_open_saved_text(r->saved[index].wpa2_only));
            printf("NETUI saved page: the scan sees this name open; no join offered\n");
        } else {
            x->auth = ap->auth;
            kit_row_action(body, "Join this network", ent_join, NULL, KIT_HOLD_NONE);
        }
    }
    kit_row_action_ex(body, "Forget network", ent_forget, NULL, KIT_HOLD_CONFIRM,
                      "The device deletes this network and its password. If it is connected to it now, it "
                      "disconnects.");
    kit_row_info(body, "Order", ent_order_value);
    kit_row_action(body, "Move up", ent_up, NULL, KIT_HOLD_NONE);
    kit_row_action(body, "Move down", ent_down, NULL, KIT_HOLD_NONE);
    x->timer = lv_timer_create(ent_tick, POLL_MS, x);
    printf("NETUI saved page open pos=%d of %d\n", x->pos, x->count);
}

/* ---------------- the Wi-Fi list (root) ---------------- */

static bool is_saved(const root_t *r, const char *ssid)
{
    for (size_t i = 0; i < r->n_saved; i++) {
        if (strcmp(r->saved[i].ssid, ssid) == 0) {
            return true;
        }
    }
    return false;
}

static void ap_value(const cygm_ap_t *ap, char *out, size_t n)
{
    const netui_auth_t kind = netui_auth_kind(ap->auth);
    snprintf(out, n, "%s, %s", netui_signal_phrase(netui_signal(ap->rssi), true),
             kind == NETUI_AUTH_OPEN ? "open" : kind == NETUI_AUTH_PASSWORD ? "secured" : "sign-in not supported");
}

static void draw_bars(lv_obj_t *row, int lit)
{
    for (int b = 0; b < 3; b++) {
        lv_obj_t *o = ui_plain(row);
        const lv_coord_t h = (lv_coord_t)(6 + 5 * b);
        lv_obj_set_size(o, 5, h);
        lv_obj_align(o, LV_ALIGN_RIGHT_MID, (lv_coord_t)(-34 - (2 - b) * 8), (lv_coord_t)((16 - h) / 2));
        lv_obj_set_style_radius(o, 1, 0);
        lv_obj_set_style_bg_color(o, lv_color_hex(b < lit ? COLOR_ACCENT_LIGHT : BAR_OFF), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
}

/* The symbol font has no padlock: a shackle (three sides of a rounded box) over a body. */
static void draw_lock(lv_obj_t *row)
{
    lv_obj_t *sh = ui_plain(row);
    lv_obj_set_size(sh, 8, 9);
    lv_obj_set_style_border_width(sh, 2, 0);
    lv_obj_set_style_border_color(sh, lv_color_hex(COLOR_TEXT_GRAY), 0);
    lv_obj_set_style_border_opa(sh, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(sh, LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_LEFT | LV_BORDER_SIDE_RIGHT, 0);
    lv_obj_set_style_radius(sh, 4, 0);
    lv_obj_align(sh, LV_ALIGN_RIGHT_MID, -68, -5);
    lv_obj_t *bd = ui_plain(row);
    lv_obj_set_size(bd, 12, 9);
    lv_obj_set_style_radius(bd, 2, 0);
    lv_obj_set_style_bg_color(bd, lv_color_hex(COLOR_TEXT_GRAY), 0);
    lv_obj_set_style_bg_opa(bd, LV_OPA_COVER, 0);
    lv_obj_align(bd, LV_ALIGN_RIGHT_MID, -66, 3);
}

static void ap_click_cb(lv_event_t *e)
{
    root_t *r = s_root;
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (!r || i < 0 || (size_t)i >= r->n_ap) {
        return;
    }
    const cygm_ap_t *ap = &r->ap[i];
    printf("NETUI network %d chosen name_len=%u auth=%u\n", i, (unsigned)strlen(ap->ssid), (unsigned)ap->auth);
    join_network(ap->ssid, ap->auth);
}

static void ap_row(root_t *r, int i)
{
    const cygm_ap_t *ap = &r->ap[i];
    lv_obj_t *o = ui_plain(r->list);
    lv_obj_set_size(o, LV_PCT(100), ROW_H);
    ui_glass_card(o);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_add_event_cb(o, ap_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    lv_obj_t *t = ui_label(o, &lv_font_montserrat_16, COLOR_TEXT_WHITE, ap->ssid);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_size(t, LV_PCT(LABEL_PCT), lv_font_montserrat_16.line_height);
    lv_obj_set_pos(t, ROW_INSET, 8);
    char v[64];
    ap_value(ap, v, sizeof(v));
    lv_obj_t *vl = ui_label(o, &lv_font_montserrat_14, COLOR_TEXT_GRAY, v);
    lv_label_set_long_mode(vl, LV_LABEL_LONG_DOT);
    lv_obj_set_size(vl, LV_PCT(LABEL_PCT), lv_font_montserrat_14.line_height);
    lv_obj_set_pos(vl, ROW_INSET, 30);
    draw_bars(o, netui_signal_bars(netui_signal(ap->rssi)));
    if (netui_auth_kind(ap->auth) != NETUI_AUTH_OPEN) {
        draw_lock(o);
    }
    lv_obj_t *c = ui_label(o, &lv_font_montserrat_16, COLOR_TEXT_GRAY, LV_SYMBOL_RIGHT);
    lv_obj_align(c, LV_ALIGN_RIGHT_MID, -14, 0);
}

static const char k_empty[] =
    "No networks found. If the router has a 5 GHz band, give its 2.4 GHz band a name of its own, turn off "
    "band steering while you set up, and check that the network's name is not hidden (or use Add hidden "
    "network below).";

/* Networks nearby: the ones not saved (a saved network is listed once, under Saved networks). */
static void root_list_render(root_t *r)
{
    lv_obj_clean(r->list);
    size_t shown = 0;
    for (size_t i = 0; i < r->n_ap; i++) {
        if (!is_saved(r, r->ap[i].ssid)) {
            ap_row(r, (int)i);
            shown++;
        }
    }
    const char *msg = NULL;
    if (r->scanning) {
        msg = "Scanning for networks...";
    } else if (r->scan_lost) {
        msg = "The scan did not finish. Tap Scan again.";
    } else if (r->scan_reason) {
        msg = cygm_reason_text(r->scan_reason);
    } else if (r->n_ap == 0) {
        msg = k_empty;
    } else if (shown == 0) {
        msg = "No other networks nearby.";
    }
    ui_set_hidden(r->list_msg, msg == NULL);
    ui_set_text(r->list_msg, msg ? msg : "");
}

static void saved_value(char *out, size_t n, void *ctx)
{
    const root_t *r = s_root;
    const int i = (int)(intptr_t)ctx;
    if (!r || i < 0 || (size_t)i >= r->n_saved) {
        out[0] = '\0';
        return;
    }
    /* The state in words, with "secured" or "open" as the scan sees the name, so a saved network
     * offered by an open access point shows it; the order is the rows' order and is spelled out on
     * the network's page. */
    const cygm_ap_t *ap = scan_find(r, r->saved[i].ssid);
    if (in_use(r, r->saved[i].ssid)) {
        snprintf(out, n, "Connected, %s%s%s", netui_signal_phrase(netui_signal(r->snap.wifi_rssi), false),
                 ap ? ", " : "", ap ? netui_auth_word(ap->auth) : "");
    } else if (ap) {
        snprintf(out, n, "In range, %s, %s", netui_signal_phrase(netui_signal(ap->rssi), false),
                 netui_auth_word(ap->auth));
    } else if (r->n_ap > 0 || !r->scanning) {
        snprintf(out, n, "Not seen nearby");   /* a hidden network never shows in a scan, in range or not */
    } else {
        snprintf(out, n, "Saved");   /* no scan has answered yet */
    }
}

static void saved_open(void *ctx)
{
    ent_open((int)(intptr_t)ctx);
}

static void root_saved_render(root_t *r)
{
    lv_obj_clean(r->saved_box);
    for (size_t i = 0; i < r->n_saved; i++) {
        kit_row_nav(r->saved_box, r->saved[i].ssid, saved_value, saved_open, (void *)(intptr_t)i);
    }
    /* Nothing saved (the first run): the section takes no room; the status row says so. */
    ui_set_hidden(r->saved_head, r->n_saved == 0);
    ui_set_hidden(r->saved_box, r->n_saved == 0);
}

/* Re-reads the saved list; redraws both lists when it changed. */
static void root_saved_update(root_t *r)
{
    cygm_saved_net_t v[SAVED_MAX];
    const size_t n = read_saved(v, SAVED_MAX);
    const bool was_known = r->saved_known;
    if (!saved_believe(n, r->n_saved, &r->saved_known, &r->saved_zero)) {
        return;
    }
    bool same = n == r->n_saved && was_known;
    for (size_t i = 0; same && i < n; i++) {
        same = strcmp(v[i].ssid, r->saved[i].ssid) == 0 && v[i].priority == r->saved[i].priority &&
               v[i].last_ok == r->saved[i].last_ok;
    }
    if (same) {
        return;
    }
    memcpy(r->saved, v, n * sizeof(v[0]));
    r->n_saved = n;
    root_saved_render(r);
    root_list_render(r);
}

static void root_saved_refresh(void)
{
    if (s_root) {
        root_saved_update(s_root);
    }
}

static void scan_start(root_t *r)
{
    r->scan_ticket = cygm_wifi_scan();
    r->scan_miss = 0;
    r->scan_reads = 0;
    r->scanning = true;
    r->scan_lost = false;
    r->scan_reason = CYGM_R_NONE;
    printf("NETUI scan start ticket=%lu\n", (unsigned long)r->scan_ticket);
    root_list_render(r);
}

static void scan_poll(root_t *r)
{
    if (!r->scanning) {
        return;
    }
    if (r->scan_ticket == 0) {
        r->scan_ticket = cygm_wifi_scan();   /* another scan was running: ask again */
        if (r->scan_ticket == 0 && ++r->scan_miss > NETUI_LOST_TICKS) {
            r->scanning = false;
            r->scan_reason = CYGM_R_BUSY;
            printf("NETUI scan: still busy after %u s\n", (unsigned)(NETUI_LOST_TICKS * POLL_MS / 1000));
            root_list_render(r);
        }
        return;
    }
    if (r->scan_reads == 0) {
        /* RUNNING can last while the scan waits behind a join: keep "Scanning..." until it ends. */
        uint16_t reason = CYGM_R_NONE;
        const cygm_op_state_t st = netui_poll(r->scan_ticket, &r->scan_miss, &reason, false);
        if (st == CYGM_OP_RUNNING) {
            return;
        }
        if (st == CYGM_OP_IDLE) {
            r->scanning = false;
            r->scan_lost = true;
            printf("NETUI scan ticket=%lu: no answer about it\n", (unsigned long)r->scan_ticket);
            root_list_render(r);
            return;
        }
        r->scan_reason = st == CYGM_OP_OK ? CYGM_R_NONE : reason;
        r->scan_reads = 3;
    }
    /* Straight into the page's list: a read of 0 writes nothing, so the old list stays meanwhile. */
    const size_t n = cygm_wifi_scan_results(r->ap, SCAN_MAX);
    if (n == 0 && r->scan_reason == CYGM_R_NONE && --r->scan_reads > 0) {
        return;   /* a lock miss also reads as no networks: ask again next tick */
    }
    r->n_ap = n;
    r->scanning = false;
    r->scan_reads = 0;
    printf("NETUI scan ticket=%lu done reason=%u found=%u\n", (unsigned long)r->scan_ticket, (unsigned)r->scan_reason,
           (unsigned)n);
    root_list_render(r);
}

static void status_value(char *out, size_t n, void *ctx)
{
    (void)ctx;
    const root_t *r = s_root;
    if (!r || !r->have_snap) {
        out[0] = '\0';
        return;
    }
    const netui_status_t st = netui_net_status(&r->snap, r->saved_known ? (int)r->n_saved : -1);
    if (st.state != NETUI_ST_CONNECTED) {
        snprintf(out, n, "%s", netui_state_title(st.state));
        return;
    }
    /* The settings root's words; which network is the saved row that says "Connected". */
    snprintf(out, n, "Connected, %s", netui_signal_phrase(netui_signal(r->snap.wifi_rssi), false));
}

static void status_open_child(void *ctx)
{
    (void)ctx;
    stat_open(NULL, false);
}

static void scan_again(void *ctx)
{
    (void)ctx;
    root_t *r = s_root;
    if (r && !r->scanning) {
        scan_start(r);
    }
}

static void scan_value(char *out, size_t n, void *ctx)
{
    (void)ctx;
    const root_t *r = s_root;
    if (!r || r->scanning) {
        snprintf(out, n, "Scanning...");
    } else {
        snprintf(out, n, "%u found", (unsigned)r->n_ap);
    }
}

static void hidden_value(char *out, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(out, n, "Its exact name: letters, digits and symbols; no accents");
}

static void root_tick(lv_timer_t *t)
{
    root_t *r = t->user_data;
    if (cygm_get_snapshot(&r->snap)) {
        r->have_snap = true;
    }
    scan_poll(r);
    if (++r->tick % 4 == 0) {
        root_saved_update(r);
    }
}

static void root_delete_cb(lv_event_t *e)
{
    root_t *r = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != r->body) {
        return;
    }
    if (r->timer) {
        lv_timer_del(r->timer);
    }
    if (s_root == r) {
        s_root = NULL;
    }
    lv_mem_free(r);
}

void scr_wifi_open(const ui_flow_t *flow)
{
    kit_page_opts_t o;
    if (!netui_flow_opts(flow, &o)) {
        netui_flow_failed(flow, &o);
        return;
    }
    lv_obj_t *body = kit_page_open("Wi-Fi", &o);
    if (!body) {
        netui_flow_failed(flow, &o);
        return;
    }
    root_t *r = lv_mem_alloc(sizeof(*r));
    if (!r) {
        netui_note(body, &lv_font_montserrat_16, "Not enough memory to show the networks.");
        return;
    }
    memset(r, 0, sizeof(*r));
    r->body = body;
    lv_obj_add_event_cb(body, root_delete_cb, LV_EVENT_DELETE, r);
    s_root = r;
    if (cygm_get_snapshot(&r->snap)) {
        r->have_snap = true;
    }
    r->n_saved = read_saved(r->saved, SAVED_MAX);
    r->saved_known = r->n_saved > 0;   /* an empty first read may be a lock miss (root_saved_update) */

    /* Short lists before the long one: the saved networks (a handful) stay in reach above the scan
     * list (up to 20); the 2.4 GHz note sits where a missing network is looked for. */
    kit_row_nav(body, "Status", status_value, status_open_child, NULL);
    r->saved_head = netui_section(body, "Saved networks");
    r->saved_box = netui_column(body);
    netui_section(body, "Networks nearby");
    r->list = netui_column(body);
    r->list_msg = netui_note(body, &lv_font_montserrat_16, "");
    netui_note(body, &lv_font_montserrat_14, "This device uses 2.4 GHz Wi-Fi only.");
    kit_row_nav(body, LV_SYMBOL_REFRESH "  Scan again", scan_value, scan_again, NULL);
    kit_row_nav(body, "Add hidden network", hidden_value, hidden_start, NULL);

    r->n_ap = cygm_wifi_scan_results(r->ap, SCAN_MAX);   /* the last scan's list until this one ends */
    root_saved_render(r);
    r->timer = lv_timer_create(root_tick, POLL_MS, r);
    printf("NETUI wifi open wizard=%d saved=%u\n", flow ? flow->wizard : 0, (unsigned)r->n_saved);
    scan_start(r);
}

/* ---------------- status label page (NET-3) ---------------- */

static void stat_delete_cb(lv_event_t *e)
{
    stat_t *s = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != s->body) {
        return;
    }
    if (s->timer) {
        lv_timer_del(s->timer);
    }
    if (s_stat == s) {
        s_stat = NULL;
    }
    lv_mem_free(s);
}

static void stat_render(stat_t *s)
{
    cygm_snapshot_t snap;
    if (!cygm_get_snapshot(&snap)) {
        return;   /* lock miss: keep what is shown */
    }
#if CONFIG_CYGM_BENCH_CONSOLE
    if (s_force.on) {
        snap.wifi_connected = s_force.connected;
        snap.wifi_rssi = s_force.rssi;
        snap.faults = s_force.faults;
        snap.last_reason = s_force.reason;
        snap.state = CYGM_DATA_OK;
    }
#endif
    const netui_status_t st = netui_net_status(&snap, s->saved_known ? (int)s->n_saved : -1);
    ui_set_text(s->head, netui_state_title(st.state));
    char text[160];
    if (st.state == NETUI_ST_CONNECTED && st.reason == CYGM_R_NONE) {
        const char *cur = current_ssid(s->saved, s->n_saved, snap.wifi_connected);
        if (cur) {
            snprintf(text, sizeof(text), "Network: %s. Signal: %s.", cur, netui_rssi_word(snap.wifi_rssi));
        } else {
            snprintf(text, sizeof(text), "Signal: %s.", netui_rssi_word(snap.wifi_rssi));
        }
    } else {
        snprintf(text, sizeof(text), "%s", netui_status_body(st));
    }
    ui_set_text(s->text, text);
}

static void stat_tick(lv_timer_t *t)
{
    stat_t *s = t->user_data;
    if (++s->tick % 4 == 0) {
        cygm_saved_net_t v[SAVED_MAX];
        const size_t n = read_saved(v, SAVED_MAX);
        if (saved_believe(n, s->n_saved, &s->saved_known, &s->saved_zero)) {
            memcpy(s->saved, v, n * sizeof(v[0]));
            s->n_saved = n;
        }
    }
    stat_render(s);
}

static void stat_retry(void *ctx)
{
    (void)ctx;
    cygm_wifi_retry_now();
    printf("NETUI retry now\n");
    kit_toast("Trying to connect now.", NULL, NULL);
}

static void stat_networks(void *ctx)
{
    (void)ctx;
    scr_wifi_open(NULL);
}

static void stat_open(const ui_flow_t *flow, bool is_root)
{
    kit_page_opts_t o;
    if (!netui_flow_opts(flow, &o)) {
        netui_flow_failed(flow, &o);
        return;
    }
    lv_obj_t *body = kit_page_open("Wi-Fi status", &o);
    if (!body) {
        netui_flow_failed(flow, &o);
        return;
    }
    stat_t *s = lv_mem_alloc(sizeof(*s));
    if (!s) {
        netui_note(body, &lv_font_montserrat_16, "Not enough memory to show the status.");
        return;
    }
    memset(s, 0, sizeof(*s));
    s->body = body;
    s->is_root = is_root;
    s->n_saved = read_saved(s->saved, SAVED_MAX);
    s->saved_known = s->n_saved > 0;
    lv_obj_add_event_cb(body, stat_delete_cb, LV_EVENT_DELETE, s);
    s_stat = s;
    netui_message_card(body, &s->head, &s->text);
    kit_row_action(body, "Retry now", stat_retry, NULL, KIT_HOLD_NONE);
    if (is_root) {
        kit_row_nav(body, "Wi-Fi networks", NULL, stat_networks, NULL);
    }
    stat_render(s);
    s->timer = lv_timer_create(stat_tick, POLL_MS, s);
    printf("NETUI wifi status open root=%d\n", is_root);
}

void scr_wifi_status_open(const ui_flow_t *flow)
{
    stat_open(flow, true);
}

/* ---------------- bench console evidence (console_netui.c) ---------------- */

#if CONFIG_CYGM_BENCH_CONSOLE
void scr_wifi_force_status(bool on, bool connected, int8_t rssi, uint32_t faults, uint16_t reason)
{
    s_force.on = on;
    s_force.connected = connected;
    s_force.rssi = rssi;
    s_force.faults = faults;
    s_force.reason = reason;
    if (s_stat) {
        stat_render(s_stat);
    }
}

bool scr_wifi_show_join(const char *ssid, bool secured, netui_show_t what, uint16_t reason)
{
    kit_close_all();
    scr_wifi_open(NULL);
    if (!s_root) {
        return false;
    }
    join_t *j = join_page(ssid, false, secured);
    if (!j) {
        return false;
    }
    j->forced = true;
    j->phase = what == NETUI_SHOW_RUNNING ? J_RUNNING
             : what == NETUI_SHOW_OK      ? J_OK
             : what == NETUI_SHOW_INVALID ? J_INVALID
                                          : J_FAILED;
    j->reason = reason;
    join_render(j);
    return true;
}

bool scr_wifi_show_saved(void)
{
    kit_close_all();
    scr_wifi_open(NULL);
    if (!s_root || s_root->n_saved == 0) {
        return false;
    }
    ent_open(0);
    return s_ent != NULL;
}
#endif /* CONFIG_CYGM_BENCH_CONSOLE */
