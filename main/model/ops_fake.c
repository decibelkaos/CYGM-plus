/*
 * Simulated operations service (cygm_ops.h) for the synthetic model, so every screen can be
 * built and photographed on CONFIG_CYGM_MODEL_FAKE=y. Built only in that configuration.
 *
 * Every operation runs for a short delay and then ends with the outcome the console chose
 * (console_ops.c: "opsfake <op> ok|fail [reason]", "opsfake delay <ms>"); the default is success.
 * Outcomes are settled lazily, whenever a ticket or a list is read, so the fake needs no task.
 * The scan list and the place list are fixed and plausible; every network name starts with
 * "CYGM-", so a screenshot of a fake list carries no real network. Nothing touches NVS or the
 * radio, and a reset does not restart the fake build.
 */
#include "sdkconfig.h"

#if CONFIG_CYGM_MODEL_FAKE

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cygm_model.h"
#include "cygm_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "ops_rules.h"
#include "tz_rules.h"

#define FAKE_EPOCH_BASE 1793750000   /* the fake model's clock (model_fake.c) */

typedef enum { FK_SCAN, FK_JOIN, FK_FORGET, FK_PRIORITY, FK_SIGNIN, FK_SIGNOUT, FK_PLACE, FK_CHOOSE, FK_TEST,
               FK_RESET, FK_COUNT } fk_t;

static const char *const k_name[FK_COUNT] = {
    "scan", "join", "forget", "priority", "signin", "signout", "place", "choose", "test", "reset",
};

/* The reason a "fail" without one gives. */
static const uint16_t k_default_fail[FK_COUNT] = {
    CYGM_R_WIFI_TIMEOUT, CYGM_R_WIFI_WRONG_PASSWORD, CYGM_R_BAD_INPUT, CYGM_R_BAD_INPUT, CYGM_R_SRC_REJECTED,
    CYGM_R_BUSY, CYGM_R_PLACE_NONE, CYGM_R_PLACE_FAILED, CYGM_R_BUSY, CYGM_R_BUSY,
};

typedef struct {
    char ssid[OPS_SSID_LEN];
    uint8_t priority;
    int source;
    char account[40];   /* already masked */
} fargs_t;

typedef struct {
    uint32_t ticket;
    cygm_op_state_t state;
    uint16_t reason;
    int64_t start_us;
    fargs_t args;       /* what the operation applies when it settles */
} fslot_t;

typedef struct {
    bool ok;
    uint16_t reason;   /* with ok: a warning such as "connected, no internet" */
} outcome_t;

static const cygm_ap_t k_scan[] = {
    {"CYGM-BENCH", -48, 3, false},
    {"CYGM-FAKE-2G", -61, 7, false},
    {"CYGM-GUEST", -70, 0, false},
    {"CYGM-FAKE-UPSTAIRS", -77, 4, false},
    {"CYGM-FAKE-FAR", -86, 3, false},
};

static const cygm_place_t k_places[] = {
    {"Springfield", "Missouri", "US", "America/Chicago", 37215330, -93298240},
    {"Springfield", "Massachusetts", "US", "America/New_York", 42101480, -72589810},
    {"Springfield", "Illinois", "US", "America/Chicago", 39801720, -89643710},
    {"Nuremberg", "Bavaria", "DE", "Europe/Berlin", 49454210, 11077520},
    {"Ottawa", "Ontario", "CA", "America/Toronto", 45411800, -75630400},
};

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static fslot_t s_slot[FK_COUNT];
static outcome_t s_outcome[FK_COUNT] = {
    {true, 0}, {true, 0}, {true, 0}, {true, 0}, {true, 0}, {true, 0}, {true, 0}, {true, 0}, {true, 0}, {true, 0},
};
static uint32_t s_delay_ms = 1500;
static uint32_t s_next_ticket = 1;

static cygm_saved_net_t s_saved[OPS_WIFI_MAX] = {{"CYGM-BENCH", 0, true, false, FAKE_EPOCH_BASE}};
static size_t s_saved_n = 1;
static cygm_ap_t s_scan[OPS_SCAN_MAX];
static size_t s_scan_n;
static cygm_place_t s_places[5];
static size_t s_places_n;
static cygm_source_status_t s_src = {true, CYGM_SRC_DEXCOM, "c***@e***.com", 1, FAKE_EPOCH_BASE, CYGM_R_NONE};

static time_t fake_now(void) { return (time_t)(FAKE_EPOCH_BASE + esp_timer_get_time() / 1000000); }

static int saved_find(const char *ssid)
{
    for (size_t i = 0; i < s_saved_n; i++) {
        if (strcmp(s_saved[i].ssid, ssid) == 0) return (int)i;
    }
    return -1;
}

static void saved_renumber(void)
{
    for (size_t i = 0; i < s_saved_n; i++) s_saved[i].priority = (uint8_t)i;
}

/* An operation's effect on the fake state. Caller holds s_mux. */
static uint16_t apply(fk_t k, const fargs_t *a)
{
    switch (k) {
    case FK_SCAN:
        s_scan_n = sizeof(k_scan) / sizeof(k_scan[0]);
        memcpy(s_scan, k_scan, sizeof(k_scan));
        for (size_t i = 0; i < s_scan_n; i++) s_scan[i].saved = saved_find(s_scan[i].ssid) >= 0;
        break;
    case FK_JOIN:
        if (saved_find(a->ssid) < 0) {
            if (s_saved_n == OPS_WIFI_MAX) s_saved_n--;   // full: the last one makes room
            memset(&s_saved[s_saved_n], 0, sizeof(s_saved[0]));
            memcpy(s_saved[s_saved_n].ssid, a->ssid, sizeof(a->ssid));
            s_saved[s_saved_n].auto_join = true;
            s_saved_n++;
            saved_renumber();
        }
        s_saved[saved_find(a->ssid)].last_ok = fake_now();
        break;
    case FK_FORGET: {
        int i = saved_find(a->ssid);
        if (i < 0) return CYGM_R_BAD_INPUT;
        memmove(&s_saved[i], &s_saved[i + 1], (s_saved_n - (size_t)i - 1) * sizeof(s_saved[0]));
        s_saved_n--;
        saved_renumber();
        break;
    }
    case FK_PRIORITY: {
        int i = saved_find(a->ssid);
        if (i < 0) return CYGM_R_BAD_INPUT;
        cygm_saved_net_t moved = s_saved[i];
        memmove(&s_saved[i], &s_saved[i + 1], (s_saved_n - (size_t)i - 1) * sizeof(s_saved[0]));
        size_t pos = a->priority < s_saved_n - 1 ? a->priority : s_saved_n - 1;
        memmove(&s_saved[pos + 1], &s_saved[pos], (s_saved_n - 1 - pos) * sizeof(s_saved[0]));
        s_saved[pos] = moved;
        saved_renumber();
        break;
    }
    case FK_SIGNIN:
        s_src.configured = true;
        s_src.source = (cygm_source_t)a->source;
        memcpy(s_src.account_masked, a->account, sizeof(s_src.account_masked));
        s_src.region = s_src.source == CYGM_SRC_DEXCOM ? 1 : 0;
        s_src.last_ok = fake_now();
        s_src.last_reason = CYGM_R_NONE;
        break;
    case FK_SIGNOUT:
        s_src.configured = false;
        s_src.account_masked[0] = '\0';
        s_src.region = 0;
        s_src.last_reason = CYGM_R_NONE;
        break;
    case FK_PLACE:
        s_places_n = sizeof(k_places) / sizeof(k_places[0]);
        memcpy(s_places, k_places, sizeof(k_places));
        break;
    default:
        break;
    }
    return CYGM_R_NONE;
}

/* End every operation whose delay has run out. Caller holds s_mux. */
static void settle_locked(void)
{
    int64_t now = esp_timer_get_time();
    for (int k = 0; k < FK_COUNT; k++) {
        fslot_t *sl = &s_slot[k];
        if (sl->state != CYGM_OP_RUNNING || now - sl->start_us < (int64_t)s_delay_ms * 1000) continue;
        const outcome_t *o = &s_outcome[k];
        if (o->ok) {
            uint16_t refused = apply((fk_t)k, &sl->args);
            sl->state = refused ? CYGM_OP_FAILED : CYGM_OP_OK;
            sl->reason = refused ? refused : o->reason;
        } else {
            sl->state = CYGM_OP_FAILED;
            sl->reason = o->reason ? o->reason : k_default_fail[k];
            if (k == FK_SIGNIN) s_src.last_reason = sl->reason;
            if (k == FK_PLACE) s_places_n = 0;
        }
        ops_wipe(&sl->args, sizeof(sl->args));
    }
}

/* Start an operation of kind k with its arguments, or 0 when one is running. refuse != 0: a ticket
 * that has already failed with that reason (its arguments did not fit). */
static uint32_t start_with(fk_t k, uint16_t refuse, const fargs_t *args)
{
    uint32_t t = 0;
    taskENTER_CRITICAL(&s_mux);
    settle_locked();
    fslot_t *sl = &s_slot[k];
    if (sl->state != CYGM_OP_RUNNING) {
        t = s_next_ticket++;
        if (s_next_ticket == 0) s_next_ticket = 1;
        sl->ticket = t;
        sl->state = refuse ? CYGM_OP_FAILED : CYGM_OP_RUNNING;
        sl->reason = refuse;
        sl->start_us = esp_timer_get_time();
        if (args) sl->args = *args;
        else memset(&sl->args, 0, sizeof(sl->args));
    }
    taskEXIT_CRITICAL(&s_mux);
    return t;
}

static uint32_t start(fk_t k, uint16_t refuse) { return start_with(k, refuse, NULL); }

static bool fits(const char *s, size_t size) { return s != NULL && s[0] != '\0' && strlen(s) < size; }

/* ---------------- contract ---------------- */

bool cygm_op_status(uint32_t ticket, cygm_op_status_t *out)
{
    if (ticket == 0 || out == NULL) return false;
    bool found = false;
    taskENTER_CRITICAL(&s_mux);
    settle_locked();
    for (int k = 0; k < FK_COUNT && !found; k++) {
        if (s_slot[k].ticket == ticket) {
            out->ticket = ticket;
            out->state = s_slot[k].state;
            out->reason = s_slot[k].reason;
            found = true;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    return found;
}

uint32_t cygm_wifi_scan(void) { return start(FK_SCAN, 0); }

size_t cygm_wifi_scan_results(cygm_ap_t *out, size_t max)
{
    if (out == NULL) return 0;
    taskENTER_CRITICAL(&s_mux);
    settle_locked();
    size_t n = s_scan_n < max ? s_scan_n : max;
    memcpy(out, s_scan, n * sizeof(*out));
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

static uint32_t start_ssid(fk_t k, const char *ssid, uint8_t priority)
{
    if (!fits(ssid, OPS_SSID_LEN)) return start(k, CYGM_R_BAD_INPUT);
    fargs_t a;
    memset(&a, 0, sizeof(a));
    snprintf(a.ssid, sizeof(a.ssid), "%s", ssid);
    a.priority = priority;
    return start_with(k, 0, &a);
}

uint32_t cygm_wifi_join(const char *ssid, const char *pass, bool hidden)
{
    (void)hidden;
    if (pass != NULL && strlen(pass) >= OPS_PASS_LEN) return start(FK_JOIN, CYGM_R_BAD_INPUT);
    return start_ssid(FK_JOIN, ssid, 0);   // the passphrase is never kept
}

size_t cygm_wifi_saved(cygm_saved_net_t *out, size_t max)
{
    if (out == NULL) return 0;
    taskENTER_CRITICAL(&s_mux);
    settle_locked();
    size_t n = s_saved_n < max ? s_saved_n : max;
    memcpy(out, s_saved, n * sizeof(*out));
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

uint32_t cygm_wifi_forget(const char *ssid) { return start_ssid(FK_FORGET, ssid, 0); }

uint32_t cygm_wifi_set_priority(const char *ssid, uint8_t priority) { return start_ssid(FK_PRIORITY, ssid, priority); }

void cygm_wifi_retry_now(void) { printf("OPSFAKE retry now (nothing to retry in the fake build)\n"); }

uint32_t cygm_source_signin(cygm_source_t src, const char *a, const char *b)
{
    if ((int)src < 0 || (int)src > CYGM_SRC_NIGHTSCOUT || !fits(a, 128) || (b != NULL && strlen(b) >= 64)) {
        return start(FK_SIGNIN, CYGM_R_BAD_INPUT);
    }
    fargs_t args;
    memset(&args, 0, sizeof(args));
    args.source = (int)src;
    ops_mask_account(a, args.account, sizeof(args.account));
    return start_with(FK_SIGNIN, 0, &args);
}

uint32_t cygm_source_signout(void) { return start(FK_SIGNOUT, 0); }

bool cygm_source_status(cygm_source_status_t *out)
{
    if (out == NULL) return false;
    taskENTER_CRITICAL(&s_mux);
    settle_locked();
    *out = s_src;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

uint32_t cygm_place_search(const char *query)
{
    size_t len = query ? strlen(query) : 0;
    return start(FK_PLACE, (len < 2 || len > 100) ? CYGM_R_BAD_INPUT : 0);
}

size_t cygm_place_results(cygm_place_t *out, size_t max)
{
    if (out == NULL) return 0;
    taskENTER_CRITICAL(&s_mux);
    settle_locked();
    size_t n = s_places_n < max ? s_places_n : max;
    memcpy(out, s_places, n * sizeof(*out));
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

uint32_t cygm_place_choose(int index)
{
    taskENTER_CRITICAL(&s_mux);
    settle_locked();
    bool valid = index >= 0 && (size_t)index < s_places_n;
    taskEXIT_CRITICAL(&s_mux);
    return start(FK_CHOOSE, valid ? 0 : CYGM_R_PLACE_NONE);
}

size_t cygm_tz_list(const char **out, size_t max, size_t offset)
{
    if (out == NULL) return 0;
    size_t total = (size_t)tz_table_size(), n = 0;
    for (size_t i = offset; i < total && n < max; i++) out[n++] = tz_table_iana((int)i);
    return n;
}

uint32_t cygm_alarm_test(int kind)
{
    bool valid = kind > CYGM_ALARM_NONE && kind <= CYGM_ALARM_RATE_FALL && kind != CYGM_ALARM_TEST;
    return start(FK_TEST, valid ? 0 : CYGM_R_BAD_INPUT);
}

uint32_t cygm_reset(cygm_reset_level_t level)
{
    bool valid = level == CYGM_RESET_SETTINGS || level == CYGM_RESET_SIGNOUT_NETWORKS || level == CYGM_RESET_EVERYTHING;
    return start(FK_RESET, valid ? 0 : CYGM_R_BAD_INPUT);
}

void cygm_restart(void)
{
    printf("OPSFAKE restart asked (the fake build does not restart)\n");
}

void cygm_power_off(void)
{
    printf("OPSFAKE power off asked (the fake build does not power off)\n");
}

/* ---------------- console hooks (console_ops.c; not part of the contract) ---------------- */

/* op: one of the names above, or "all". false for an unknown name. */
bool ops_fake_set(const char *op, bool ok, uint16_t reason)
{
    bool hit = false;
    for (int k = 0; k < FK_COUNT; k++) {
        if (strcasecmp(op, "all") == 0 || strcasecmp(op, k_name[k]) == 0) {
            s_outcome[k].ok = ok;
            s_outcome[k].reason = reason;
            hit = true;
        }
    }
    return hit;
}

void ops_fake_delay(uint32_t ms) { s_delay_ms = ms; }

void ops_fake_print(void)
{
    static const char *const st[] = {"idle", "running", "ok", "failed"};
    fslot_t slot[FK_COUNT];
    outcome_t outcome[FK_COUNT];
    taskENTER_CRITICAL(&s_mux);
    settle_locked();
    memcpy(slot, s_slot, sizeof(slot));
    memcpy(outcome, s_outcome, sizeof(outcome));
    taskEXIT_CRITICAL(&s_mux);
    for (int k = 0; k < FK_COUNT; k++) {
        printf("OPSFAKE %-8s next=%s reason=%u | ticket=%u state=%s reason=%u\n", k_name[k], outcome[k].ok ? "ok" : "fail",
               (unsigned)outcome[k].reason, (unsigned)slot[k].ticket, st[slot[k].state], (unsigned)slot[k].reason);
    }
    printf("OPSFAKE delay=%u ms saved=%u scan=%u places=%u source=%d configured=%d\n", (unsigned)s_delay_ms,
           (unsigned)s_saved_n, (unsigned)s_scan_n, (unsigned)s_places_n, (int)s_src.source, s_src.configured);
}

#endif /* CONFIG_CYGM_MODEL_FAKE */
