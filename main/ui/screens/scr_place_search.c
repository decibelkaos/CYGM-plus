/*
 * Place search (WX-1): the kit keyboard takes a city or postal code (2-100 characters),
 * cygm_place_search() looks it up, up to five results are listed as "Nuremberg, Bavaria" over
 * "Germany, UTC+01:00", and choosing one calls cygm_place_choose(), which saves the place, its zone
 * and the Wi-Fi country. Failures read as the operation's reason sentence (cygm_reason.c).
 * First-run step 4: Skip opens the zone list instead.
 *
 * The query, the results and the place names stay out of every log line (they say where the user
 * lives); the page's state is allocated on open and freed with its body.
 */
#include "scr_settings.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cygm_model.h"
#include "cygm_ops.h"
#include "scr_setup_logic.h"
#include "tz_rules.h"
#include "ui_theme.h"

#define POLL_MS     250
#define MAX_RESULTS 5

static const char k_hint[] = "Type a city name or postal code, then search.";

typedef enum { PH_IDLE = 0, PH_SEARCHING, PH_RESULTS, PH_CHOOSING } phase_t;

typedef struct {
    lv_obj_t *body, *status;
    lv_timer_t *timer;
    lv_obj_t *rows[MAX_RESULTS];
    uint32_t ticket;
    uint8_t phase;
    bool rebuild;
    uint8_t empty_reads;          /* an OK search read back as no results: a lock miss is retried */
    int chosen;
    size_t n;
    cygm_place_t res[MAX_RESULTS];
    char query[101];
} loc_t;

static loc_t *s_loc;
static scr_flow_t s_flow;
static char s_country[3];
static bool s_chose;              /* a place was saved since this page last opened */

const char *scr_place_country(void)
{
    return s_country;
}

static void set_status(loc_t *L, const char *text)
{
    ui_set_text(L->status, text);
}

/* ---- choosing ---- */

static void choose(void *ctx)
{
    loc_t *L = s_loc;
    const int i = (int)(uintptr_t)ctx;
    if (!L || L->phase == PH_CHOOSING || L->phase == PH_SEARCHING || i < 0 || (size_t)i >= L->n) {
        return;
    }
    const uint32_t t = cygm_place_choose(i);
    if (!t) {
        set_status(L, cygm_reason_text(CYGM_R_BUSY));
        return;
    }
    L->ticket = t;
    L->phase = PH_CHOOSING;
    L->chosen = i;
    set_status(L, "Saving...");
    printf("SETUP place: result %d of %u chosen\n", i + 1, (unsigned)L->n);
}

static void chosen_close(void *arg)
{
    (void)arg;
    loc_t *L = s_loc;
    if (!L) {
        return;   /* the page went (idle return, the takeover) before this pass */
    }
    /* In the wizard the next step says enough; a toast there would cover its first rows. The name is
     * shown, never logged. */
    const bool wizard = scr_flow_wizard(&s_flow);
    char msg[128];
    const cygm_place_t *p = &L->res[L->chosen];
    if (p->admin1[0]) {
        snprintf(msg, sizeof(msg), "Place changed to %s, %s.", p->name, p->admin1);
    } else {
        snprintf(msg, sizeof(msg), "Place changed to %s.", p->name);
    }
    kit_page_close();
    if (wizard) {
        scr_flow_exit(&s_flow, UI_FLOW_NEXT);
    } else {
        kit_toast(msg, NULL, NULL);
    }
}

static void result_value(char *buf, size_t n, void *ctx)
{
    const int i = (int)(uintptr_t)ctx;
    if (!s_loc || (size_t)i >= s_loc->n) {
        buf[0] = '\0';
        return;
    }
    const cygm_place_t *p = &s_loc->res[i];
    const char *country = setup_country_name(p->country);
    cygm_snapshot_t s;
    int32_t off;
    char o[16] = "";
    if (cygm_get_snapshot(&s) && setup_tz_offset(tz_posix_lookup(p->tz), s.now, &off)) {
        setup_fmt_utc_offset(off, o, sizeof(o));
    }
    snprintf(buf, n, o[0] ? "%s, %s" : "%s", country ? country : p->country, o);
}

static void rebuild_rows(loc_t *L)
{
    for (int i = 0; i < MAX_RESULTS; i++) {
        if (L->rows[i]) {
            lv_obj_del(L->rows[i]);
            L->rows[i] = NULL;
        }
    }
    for (size_t i = 0; i < L->n; i++) {
        const cygm_place_t *p = &L->res[i];
        char title[96];
        if (p->admin1[0]) {
            snprintf(title, sizeof(title), "%s, %s", p->name, p->admin1);
        } else {
            snprintf(title, sizeof(title), "%s", p->name);
        }
        L->rows[i] = kit_row_nav(L->body, title, result_value, choose, (void *)(uintptr_t)i);
    }
}

/* ---- searching ---- */

static void search_ok(const char *text, void *ctx)
{
    (void)ctx;
    loc_t *L = s_loc;
    if (!L) {
        return;
    }
    snprintf(L->query, sizeof(L->query), "%s", text);
    const uint32_t t = cygm_place_search(text);
    L->n = 0;
    L->rebuild = true;
    if (!t) {
        L->phase = PH_IDLE;
        set_status(L, cygm_reason_text(CYGM_R_BUSY));
        return;
    }
    L->ticket = t;
    L->phase = PH_SEARCHING;
    set_status(L, "Searching...");
    printf("SETUP place search started (%u characters)\n", (unsigned)strlen(text));
}

static void open_keyboard(void *ctx)
{
    (void)ctx;
    loc_t *L = s_loc;
    if (!L || L->phase == PH_SEARCHING || L->phase == PH_CHOOSING) {
        return;
    }
    const kit_text_req_t r = {
        .title = "City or postal code", .initial = L->query, .max_len = 100, .secret = false,
        .on_ok = search_ok, .min_len = 2,
    };
    kit_keyboard_open(&r);
}

static void search_value(char *buf, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(buf, n, "%s", (s_loc && s_loc->query[0]) ? s_loc->query : "City or postal code");
}

static void poll_cb(lv_timer_t *tm)
{
    loc_t *L = tm->user_data;
    if (L->phase == PH_SEARCHING || L->phase == PH_CHOOSING) {
        cygm_op_status_t st;
        if (cygm_op_status(L->ticket, &st) && (st.state == CYGM_OP_OK || st.state == CYGM_OP_FAILED)) {
            if (L->phase == PH_SEARCHING) {
                L->n = st.state == CYGM_OP_OK ? cygm_place_results(L->res, MAX_RESULTS) : 0;
                /* The results are copied under a short try-lock that answers 0 on a miss: an OK
                 * search reads them again for a second before it says nothing was found. */
                if (st.state == CYGM_OP_OK && L->n == 0 && ++L->empty_reads < 4) {
                    return;
                }
                L->empty_reads = 0;
                L->phase = L->n ? PH_RESULTS : PH_IDLE;
                L->rebuild = true;
                set_status(L, L->n ? "Choose your place."
                                   : cygm_reason_text(st.state == CYGM_OP_OK ? CYGM_R_PLACE_NONE : st.reason));
                printf("SETUP place search: %s, %u results\n", st.state == CYGM_OP_OK ? "ok" : "failed", (unsigned)L->n);
            } else if (st.state == CYGM_OP_OK) {
                snprintf(s_country, sizeof(s_country), "%s", L->res[L->chosen].country);
                s_chose = true;
                L->phase = PH_RESULTS;
                printf("SETUP place saved\n");
                scr_later(chosen_close, NULL);
            } else {
                L->phase = PH_RESULTS;
                set_status(L, cygm_reason_text(st.reason));
                printf("SETUP place not saved: reason %u\n", (unsigned)st.reason);
            }
        }
    }
    if (L->rebuild) {
        L->rebuild = false;
        rebuild_rows(L);
    }
}

static void body_delete_cb(lv_event_t *e)
{
    loc_t *L = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != L->body) {
        return;
    }
    if (L->timer) {
        lv_timer_del(L->timer);
    }
    if (s_loc == L) {
        s_loc = NULL;
    }
    memset(L, 0, sizeof(*L));
    lv_mem_free(L);
}

/* ---- the page ---- */

static void on_back(void *c) { (void)c; scr_flow_exit(&s_flow, UI_FLOW_BACK); }

static void on_skip(void *c)
{
    (void)c;
    /* Step 4's Skip opens the manual zone list, which ends the step. */
    const ui_flow_t f = s_flow.f;
    s_flow.has = false;
    scr_zone_open(&f);
}

static void on_next(void *c)
{
    (void)c;
    /* A place chosen on this page, or one saved before (a lock miss reads as one: the step then
     * ends as done rather than sending someone with a place to the zone list). */
    char name[64] = "";
    const bool read = cygm_setting_get_s(CYGM_SETTING_PLACE_NAME, name, sizeof(name));
    if (s_chose || name[0] || !read) {
        scr_flow_exit(&s_flow, UI_FLOW_NEXT);
    } else {
        on_skip(NULL);
    }
}

void scr_location_open(const ui_flow_t *flow)
{
    scr_flow_keep(&s_flow, flow);
    const bool wizard = scr_flow_wizard(&s_flow);
    s_chose = false;
    loc_t *L = lv_mem_alloc(sizeof(*L));
    if (!L) {
        scr_flow_exit(&s_flow, UI_FLOW_BACK);
        return;
    }
    memset(L, 0, sizeof(*L));
    const kit_page_opts_t o = scr_flow_opts(&s_flow, on_back, on_next, on_skip);
    lv_obj_t *b = kit_page_open(wizard ? "Your place" : "Place", &o);
    if (!b) {
        lv_mem_free(L);
        scr_flow_exit(&s_flow, UI_FLOW_BACK);
        return;
    }
    L->body = b;
    s_loc = L;
    lv_obj_add_event_cb(b, body_delete_cb, LV_EVENT_DELETE, L);
    if (wizard) {
        scr_text(b, "Your place sets the clock's time zone and the weather. Skip to choose a time zone from a list.",
                 COLOR_TEXT_GRAY);
    }
    kit_row_nav(b, "Search", search_value, open_keyboard, NULL);
    L->status = scr_text(b, k_hint, COLOR_ACCENT_LIGHT);
    L->timer = lv_timer_create(poll_cb, POLL_MS, L);
    /* Off the wizard this page is only ever opened to search, so the keyboard comes up with it (in the
     * wizard the page explains itself first). */
    if (!wizard) {
        scr_later(open_keyboard, NULL);
    }
    printf("SETUP location open%s\n", wizard ? " (wizard)" : "");
}
