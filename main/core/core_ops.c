/*
 * The operations service (cygm_ops.h) for the real core: tickets, one pending slot per kind,
 * the status table and the result views. Every operation itself runs in the network task
 * (core_net.c); a request only copies its arguments, wakes that task and returns.
 */
#include "sdkconfig.h"

#if !CONFIG_CYGM_MODEL_FAKE

#include <stdio.h>
#include <string.h>

#include "board_config.h"
#include "core_history.h"
#include "core_internal.h"
#include "core_ops.h"
#include "core_sd.h"
#include "driver/rtc_io.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_tls_errors.h"
#include "ops_rules.h"
#include "power_off.h"
#include "tz_rules.h"

static const char *TAG = "CORE_OPS";

// The pure rules compare against these by value (ops_rules.h).
_Static_assert(OPS_E_FAIL == ESP_FAIL && OPS_E_NO_MEM == ESP_ERR_NO_MEM && OPS_E_INVALID_ARG == ESP_ERR_INVALID_ARG &&
               OPS_E_INVALID_STATE == ESP_ERR_INVALID_STATE && OPS_E_INVALID_SIZE == ESP_ERR_INVALID_SIZE &&
               OPS_E_NOT_FOUND == ESP_ERR_NOT_FOUND && OPS_E_NOT_SUPPORTED == ESP_ERR_NOT_SUPPORTED &&
               OPS_E_TIMEOUT == ESP_ERR_TIMEOUT && OPS_E_INVALID_RESPONSE == ESP_ERR_INVALID_RESPONSE &&
               OPS_E_INVALID_VERSION == ESP_ERR_INVALID_VERSION && OPS_E_NOT_FINISHED == ESP_ERR_NOT_FINISHED &&
               OPS_E_NOT_ALLOWED == ESP_ERR_NOT_ALLOWED, "esp_err_t values");
_Static_assert(OPS_E_HTTP_BASE == ESP_ERR_HTTP_BASE && OPS_E_HTTP_EAGAIN == ESP_ERR_HTTP_EAGAIN &&
               OPS_E_HTTP_READ_TIMEOUT == ESP_ERR_HTTP_READ_TIMEOUT, "esp_http_client error values");
_Static_assert(OPS_E_TLS_BASE == ESP_ERR_ESP_TLS_BASE && OPS_E_TLS_CONN_TIMEOUT == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT &&
               OPS_E_TLS_HS_TIMEOUT == ESP_ERR_ESP_TLS_SERVER_HANDSHAKE_TIMEOUT &&
               OPS_E_TLS_HANDSHAKE == ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED, "esp-tls error values");
_Static_assert((int)CYGM_SRC_DEXCOM == (int)CGM_PROVIDER_DEXCOM && (int)CYGM_SRC_LIBRE == (int)CGM_PROVIDER_LIBRE &&
               (int)CYGM_SRC_NIGHTSCOUT == (int)CGM_PROVIDER_NIGHTSCOUT, "source and provider numbering");

#define TEST_SEEN_WAIT_MS 3000   /* a test the engine has not started by then was refused */
#define SRC_ACCOUNT_MAX   63     /* Dexcom user name, LibreLinkUp email (stored_username/_email[64]) */

typedef struct {
    uint32_t ticket;
    cygm_op_state_t state;
    uint16_t reason;
    bool pending;                /* RUNNING and not yet taken by core_net */
    core_ops_args_t args;
} slot_t;

typedef struct {
    cygm_saved_net_t net[CYGM_WIFI_LIST_MAX];
    size_t n;
} saved_view_t;

typedef struct {
    slot_t slot[OPK_COUNT];
    cygm_ap_t scan[OPS_SCAN_MAX];
    size_t scan_n;
    cygm_place_t place[CORE_OPS_MAX_PLACES];
    size_t place_n;
    saved_view_t saved;
    cygm_source_status_t src;
    bool src_valid;
    int64_t test_started_ms;
    bool test_seen;
} ops_state_t;

static SemaphoreHandle_t s_mx;
static ops_state_t *s;          /* PSRAM */
static uint32_t s_next_ticket = 1;
static volatile bool s_retry_now;

static const char *const k_kind[OPK_COUNT] = {
    "scan", "join", "forget", "priority", "signin", "signout", "place", "choose", "test", "reset",
};

const char *core_ops_kind_name(ops_kind_t kind) { return kind < OPK_COUNT ? k_kind[kind] : "?"; }

void core_ops_init(void)
{
    if (s_mx != NULL) return;
    s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM);
    SemaphoreHandle_t mx = xSemaphoreCreateMutex();
    if (s == NULL || mx == NULL) {
        ESP_LOGE(TAG, "Operations unavailable: out of memory");
        return;
    }
    s_mx = mx;
}

static bool lock(uint32_t ms)
{
    return s_mx != NULL && xSemaphoreTake(s_mx, ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(ms)) == pdTRUE;
}

static void unlock(void) { xSemaphoreGive(s_mx); }

static void wake_net(void)
{
    if (g_net_task) xTaskNotify(g_net_task, NET_EVT_OPS, eSetBits);
}

static uint32_t new_ticket(void)
{
    uint32_t t = s_next_ticket++;
    if (s_next_ticket == 0) s_next_ticket = 1;
    return t;
}

/* Claim `kind`'s slot for a new request. Caller holds the mutex. NULL when one is running. */
static slot_t *claim(ops_kind_t kind)
{
    slot_t *sl = &s->slot[kind];
    if (sl->state == CYGM_OP_RUNNING) return NULL;
    ops_wipe(&sl->args, sizeof(sl->args));
    sl->ticket = new_ticket();
    sl->state = CYGM_OP_RUNNING;
    sl->reason = CYGM_R_NONE;
    sl->pending = true;
    return sl;
}

/* A request refused on its arguments: a ticket that has already failed. Caller holds the mutex. */
static uint32_t refuse(ops_kind_t kind, uint16_t reason)
{
    slot_t *sl = &s->slot[kind];
    if (sl->state == CYGM_OP_RUNNING) return 0;
    ops_wipe(&sl->args, sizeof(sl->args));
    sl->ticket = new_ticket();
    sl->state = CYGM_OP_FAILED;
    sl->reason = reason;
    sl->pending = false;
    return sl->ticket;
}

static bool fits(const char *str, size_t size) { return str != NULL && strlen(str) < size; }

/* Copy a request's strings into its slot, post it and return the ticket (0 = busy). */
static uint32_t post(ops_kind_t kind, const core_ops_args_t *args)
{
    if (!lock(UINT32_MAX)) return 0;
    slot_t *sl = claim(kind);
    uint32_t t = 0;
    if (sl != NULL) {
        if (args) sl->args = *args;
        t = sl->ticket;
    }
    unlock();
    if (t) {
        ESP_LOGI(TAG, "Operation %s posted (ticket %u)", k_kind[kind], (unsigned)t);
        wake_net();
    }
    return t;
}

bool core_ops_take(ops_kind_t kind, core_ops_args_t *args)
{
    if (!lock(UINT32_MAX)) return false;
    slot_t *sl = &s->slot[kind];
    bool had = sl->pending;
    if (had) {
        *args = sl->args;
        ops_wipe(&sl->args, sizeof(sl->args));
        sl->pending = false;
    }
    unlock();
    return had;
}

void core_ops_finish(ops_kind_t kind, bool ok, uint16_t reason)
{
    if (!lock(UINT32_MAX)) return;
    slot_t *sl = &s->slot[kind];
    uint32_t t = sl->ticket;
    bool running = sl->state == CYGM_OP_RUNNING;
    if (running) {
        sl->state = ok ? CYGM_OP_OK : CYGM_OP_FAILED;
        sl->reason = reason;
        sl->pending = false;
    }
    unlock();
    if (running) {
        ESP_LOGI(TAG, "Operation %s (ticket %u) %s, reason %u", k_kind[kind], (unsigned)t, ok ? "ok" : "failed",
                 (unsigned)reason);
    }
}

bool core_ops_running(ops_kind_t kind)
{
    if (s == NULL || kind >= OPK_COUNT || !lock(UINT32_MAX)) return false;
    bool running = s->slot[kind].state == CYGM_OP_RUNNING;
    unlock();
    return running;
}

bool core_ops_retry_requested(void)
{
    bool r = s_retry_now;
    s_retry_now = false;
    return r;
}

/* ---------------- contract ---------------- */

static void test_observe(int64_t now_ms, uint32_t wait_ms);

bool cygm_op_status(uint32_t ticket, cygm_op_status_t *out)
{
    if (ticket == 0 || out == NULL) return false;
    test_observe(core_now_ms(), 0);   // try-locks only: the 2 ms budget is the status read's
    if (!lock(2)) return false;
    bool found = false;
    for (int k = 0; k < OPK_COUNT && !found; k++) {
        const slot_t *sl = &s->slot[k];
        if (sl->ticket == ticket) {
            out->ticket = ticket;
            out->state = sl->state;
            out->reason = sl->reason;
            found = true;
        }
    }
    unlock();
    return found;
}

uint32_t cygm_wifi_scan(void) { return post(OPK_SCAN, NULL); }

size_t cygm_wifi_scan_results(cygm_ap_t *out, size_t max)
{
    if (out == NULL || !lock(2)) return 0;
    size_t n = s->scan_n < max ? s->scan_n : max;
    memcpy(out, s->scan, n * sizeof(*out));
    unlock();
    return n;
}

uint32_t cygm_wifi_join(const char *ssid, const char *pass, bool hidden)
{
    if (s_mx == NULL) return 0;
    if (ssid == NULL || ssid[0] == '\0' || !fits(ssid, CYGM_MAX_SSID_LEN) || (pass && !fits(pass, CYGM_WIFI_PASS_LEN))) {
        if (!lock(UINT32_MAX)) return 0;
        uint32_t t = refuse(OPK_JOIN, CYGM_R_BAD_INPUT);
        unlock();
        return t;
    }
    core_ops_args_t a;
    memset(&a, 0, sizeof(a));
    memcpy(a.ssid, ssid, strlen(ssid));
    if (pass) memcpy(a.pass, pass, strlen(pass));
    a.hidden = hidden;
    uint32_t t = post(OPK_JOIN, &a);
    ops_wipe(&a, sizeof(a));
    return t;
}

size_t cygm_wifi_saved(cygm_saved_net_t *out, size_t max)
{
    if (out == NULL || !lock(2)) return 0;
    size_t n = s->saved.n < max ? s->saved.n : max;
    memcpy(out, s->saved.net, n * sizeof(*out));
    unlock();
    return n;
}

static uint32_t post_ssid(ops_kind_t kind, const char *ssid, uint8_t priority)
{
    if (s_mx == NULL) return 0;
    if (ssid == NULL || ssid[0] == '\0' || !fits(ssid, CYGM_MAX_SSID_LEN)) {
        if (!lock(UINT32_MAX)) return 0;
        uint32_t t = refuse(kind, CYGM_R_BAD_INPUT);
        unlock();
        return t;
    }
    core_ops_args_t a;
    memset(&a, 0, sizeof(a));
    memcpy(a.ssid, ssid, strlen(ssid));
    a.priority = priority;
    return post(kind, &a);
}

uint32_t cygm_wifi_forget(const char *ssid) { return post_ssid(OPK_FORGET, ssid, 0); }

uint32_t cygm_wifi_set_priority(const char *ssid, uint8_t priority) { return post_ssid(OPK_PRIORITY, ssid, priority); }

void cygm_wifi_retry_now(void)
{
    s_retry_now = true;
    wake_net();
}

uint32_t cygm_source_signin(cygm_source_t src, const char *a, const char *b)
{
    if (s_mx == NULL) return 0;
    core_ops_args_t args;
    memset(&args, 0, sizeof(args));
    // Dexcom and LibreLinkUp keep the account for their own re-sign-in in 64-byte buffers; a longer
    // name would sign in once and then be refused, truncated, at every session refresh.
    size_t a_max = src == CYGM_SRC_NIGHTSCOUT ? sizeof(args.a) : SRC_ACCOUNT_MAX + 1;
    if ((int)src < 0 || (int)src >= CGM_PROVIDER_COUNT || a == NULL || a[0] == '\0' || !fits(a, a_max) ||
        (b != NULL && !fits(b, sizeof(args.b)))) {
        if (!lock(UINT32_MAX)) return 0;
        uint32_t t = refuse(OPK_SIGNIN, CYGM_R_BAD_INPUT);
        unlock();
        return t;
    }
    args.source = (int)src;
    memcpy(args.a, a, strlen(a));
    if (b) memcpy(args.b, b, strlen(b));
    uint32_t t = post(OPK_SIGNIN, &args);
    ops_wipe(&args, sizeof(args));
    return t;
}

uint32_t cygm_source_signout(void) { return post(OPK_SIGNOUT, NULL); }

bool cygm_source_status(cygm_source_status_t *out)
{
    if (out == NULL || !lock(2)) return false;
    bool ok = s->src_valid;
    if (ok) *out = s->src;
    unlock();
    return ok;
}

uint32_t cygm_place_search(const char *query)
{
    if (s_mx == NULL) return 0;
    size_t len = query ? strlen(query) : 0;
    if (len < 2 || len > 100) {
        if (!lock(UINT32_MAX)) return 0;
        uint32_t t = refuse(OPK_PLACE_SEARCH, CYGM_R_BAD_INPUT);
        unlock();
        return t;
    }
    core_ops_args_t a;
    memset(&a, 0, sizeof(a));
    memcpy(a.query, query, len);
    return post(OPK_PLACE_SEARCH, &a);
}

size_t cygm_place_results(cygm_place_t *out, size_t max)
{
    if (out == NULL || !lock(2)) return 0;
    size_t n = s->place_n < max ? s->place_n : max;
    memcpy(out, s->place, n * sizeof(*out));
    unlock();
    return n;
}

uint32_t cygm_place_choose(int index)
{
    if (s_mx == NULL) return 0;
    core_ops_args_t a;
    memset(&a, 0, sizeof(a));
    a.index = index;
    if (!lock(UINT32_MAX)) return 0;
    bool valid = index >= 0 && (size_t)index < s->place_n;
    uint32_t t = valid ? 0 : refuse(OPK_PLACE_CHOOSE, CYGM_R_PLACE_NONE);
    unlock();
    return valid ? post(OPK_PLACE_CHOOSE, &a) : t;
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
    if (s_mx == NULL) return 0;
    if (kind <= CYGM_ALARM_NONE || kind > CYGM_ALARM_RATE_FALL || kind == CYGM_ALARM_TEST) {
        if (!lock(UINT32_MAX)) return 0;
        uint32_t t = refuse(OPK_ALARM_TEST, CYGM_R_BAD_INPUT);
        unlock();
        return t;
    }
    if (!lock(UINT32_MAX)) return 0;
    slot_t *sl = claim(OPK_ALARM_TEST);
    uint32_t t = 0;
    if (sl != NULL) {
        t = sl->ticket;
        sl->pending = false;   // nothing for core_net to take: core_tick runs it
        s->test_started_ms = core_now_ms();
        s->test_seen = false;
        if (!core_request_alarm_test((cygm_alarm_kind_t)kind)) {
            sl->state = CYGM_OP_FAILED;
            sl->reason = CYGM_R_BUSY;
        }
    }
    unlock();
    if (t) ESP_LOGI(TAG, "Alarm test of kind %d requested (ticket %u)", kind, (unsigned)t);
    return t;
}

uint32_t cygm_reset(cygm_reset_level_t level)
{
    if (s_mx == NULL) return 0;
    if (level != CYGM_RESET_SETTINGS && level != CYGM_RESET_SIGNOUT_NETWORKS && level != CYGM_RESET_EVERYTHING) {
        if (!lock(UINT32_MAX)) return 0;
        uint32_t t = refuse(OPK_RESET, CYGM_R_BAD_INPUT);
        unlock();
        return t;
    }
    core_ops_args_t a;
    memset(&a, 0, sizeof(a));
    a.level = level;
    return post(OPK_RESET, &a);
}

static void restart_cb(void *arg)
{
    (void)arg;
    // The card's buffered rows: written by core_net (this esp_timer stack is too small for FATFS); a
    // timeout loses at most the last minute of rows and never holds the restart.
    core_sd_flush_wait(1000);
    ESP_LOGW(TAG, "Restarting at the user's request");
    esp_restart();
}

void cygm_restart(void)
{
    static esp_timer_handle_t t;
    if (t == NULL) {
        const esp_timer_create_args_t a = { .callback = restart_cb, .name = "restart" };
        if (esp_timer_create(&a, &t) != ESP_OK) {
            restart_cb(NULL);
            return;
        }
    }
    ESP_LOGI(TAG, "Restart requested");
    if (esp_timer_start_once(t, 700 * 1000) != ESP_OK) {
        restart_cb(NULL);
    }
}

static void power_off_cb(void *arg)
{
    (void)arg;
    const gpio_num_t wake = (gpio_num_t)PIN_TOUCH_INT;
    core_sd_flush_wait(1000);   // as in restart_cb: the card is written on core_net, never here
    ESP_LOGW(TAG, "Powering off at the user's request");
    power_off_board_quiet();
    /* esp_deep_sleep_start() runs no shutdown handler, so the history's (core_history.c) runs here. */
    core_history_maybe_flush(true);
    /* Off is a deep sleep a touch ends. The bench on the owner's unit, 2026-11-08: the charger never
     * takes the supply away from the sleeping chip, a short press of the back key does nothing, and
     * with no wake source armed (2.0.25, 2.0.26) the unit on battery came back only when the cable
     * went in (the 15 s hold of the back key works with the cable in, not on battery). So a wake the
     * user can always reach is required, and the touch line is the only input the chip has: it goes
     * low on a touch (two taps in practice: the first wakes the panel's touch half). The controller
     * drives the line; the pull-up keeps it from floating low, and RTC_PERIPH stays powered so the
     * pull-up holds. Seen working on 2.0.24. */
    rtc_gpio_pullup_en(wake);
    rtc_gpio_pulldown_dis(wake);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    const esp_err_t err = esp_sleep_enable_ext0_wakeup(wake, 0);
    if (err != ESP_OK) {
        /* A sleep nothing can wake would leave a unit on battery dark until a cable is found. */
        ESP_LOGE(TAG, "Touch wake on GPIO%d not armed (%s); restarting instead", (int)wake, esp_err_to_name(err));
        esp_restart();
    }
    ESP_LOGI(TAG, "Deep sleep; a touch (GPIO%d low) wakes it", (int)wake);
    esp_deep_sleep_start();
}

void cygm_power_off(void)
{
    static esp_timer_handle_t t;
    if (t == NULL) {
        const esp_timer_create_args_t a = { .callback = power_off_cb, .name = "power_off" };
        if (esp_timer_create(&a, &t) != ESP_OK) {
            power_off_cb(NULL);
            return;
        }
    }
    if (esp_timer_is_active(t)) {
        return;
    }
    ESP_LOGI(TAG, "Power off requested");
    if (esp_timer_start_once(t, 700 * 1000) != ESP_OK) {
        power_off_cb(NULL);
    }
}

/* ---------------- views ---------------- */

void core_ops_set_scan(const cygm_ap_t *aps, size_t n)
{
    if (!lock(UINT32_MAX)) return;
    if (n > OPS_SCAN_MAX) n = OPS_SCAN_MAX;
    memcpy(s->scan, aps, n * sizeof(*aps));
    s->scan_n = n;
    unlock();
}

void core_ops_set_places(const cygm_place_t *places, size_t n)
{
    if (!lock(UINT32_MAX)) return;
    if (n > CORE_OPS_MAX_PLACES) n = CORE_OPS_MAX_PLACES;
    memcpy(s->place, places, n * sizeof(*places));
    s->place_n = n;
    unlock();
}

bool core_ops_place(int index, cygm_place_t *out)
{
    if (!lock(UINT32_MAX)) return false;
    bool ok = index >= 0 && (size_t)index < s->place_n;
    if (ok) *out = s->place[index];
    unlock();
    return ok;
}

void core_ops_set_saved(const cygm_wifi_list_t *list)
{
    uint8_t order[OPS_WIFI_MAX];
    int n = ops_wl_order((const ops_wlist_t *)list, NULL, order);
    if (!lock(UINT32_MAX)) return;
    saved_view_t v;
    memset(&v, 0, sizeof(v));
    for (int k = 0; k < n; k++) {
        const cygm_wifi_entry_t *e = &list->net[order[k]];
        cygm_saved_net_t *o = &v.net[v.n++];
        memcpy(o->ssid, e->ssid, sizeof(o->ssid));
        o->ssid[sizeof(o->ssid) - 1] = '\0';
        o->priority = e->priority;
        o->auto_join = (e->flags & CYGM_WIFI_F_AUTO_JOIN) != 0;
        o->wpa2_only = (e->flags & CYGM_WIFI_F_WPA2_ONLY) != 0;
        // last_ok is not stored (the blob has no field for it); it lives here, by name.
        for (size_t j = 0; j < s->saved.n; j++) {
            if (strcmp(s->saved.net[j].ssid, o->ssid) == 0) o->last_ok = s->saved.net[j].last_ok;
        }
    }
    s->saved = v;
    unlock();
}

void core_ops_note_connected(const char *ssid, time_t when)
{
    if (ssid == NULL || !lock(UINT32_MAX)) return;
    for (size_t j = 0; j < s->saved.n; j++) {
        if (strcmp(s->saved.net[j].ssid, ssid) == 0) s->saved.net[j].last_ok = when;
    }
    unlock();
}

void core_ops_set_source(const cygm_source_status_t *src)
{
    if (!lock(UINT32_MAX)) return;
    time_t last_ok = s->src_valid && s->src.source == src->source ? s->src.last_ok : 0;
    s->src = *src;
    if (s->src.last_ok == 0) s->src.last_ok = last_ok;
    s->src_valid = true;
    unlock();
}

void core_ops_source_result(uint16_t reason, time_t ok_at)
{
    if (!lock(UINT32_MAX)) return;
    s->src.last_reason = reason;
    if (ok_at) s->src.last_ok = ok_at;
    unlock();
}

/* Follow a running alarm test through the alarm kind core_tick last published: OK once it has been
 * seen and has ended, FAILED if it was never seen within TEST_SEEN_WAIT_MS. Called from the
 * network task's pass and from every cygm_op_status() poll, so a test that runs while the network
 * task is held up in a join is still seen. Takes g_core_lock and then the ops mutex, never both. */
static void test_observe(int64_t now_ms, uint32_t wait_ms)
{
    if (s_mx == NULL || g_core_lock == NULL || s->slot[OPK_ALARM_TEST].state != CYGM_OP_RUNNING) return;
    if (xSemaphoreTake(g_core_lock, wait_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(wait_ms)) != pdTRUE) return;
    cygm_alarm_kind_t kind = g_core.alarm.kind;
    xSemaphoreGive(g_core_lock);   // a read: nothing to announce
    if (!lock(wait_ms)) return;
    slot_t *sl = &s->slot[OPK_ALARM_TEST];
    bool ended = false;
    if (sl->state == CYGM_OP_RUNNING) {
        if (kind == CYGM_ALARM_TEST) {
            s->test_seen = true;
        } else if (s->test_seen || now_ms - s->test_started_ms > TEST_SEEN_WAIT_MS) {
            sl->state = s->test_seen ? CYGM_OP_OK : CYGM_OP_FAILED;
            sl->reason = s->test_seen ? CYGM_R_NONE : CYGM_R_BUSY;
            ended = true;
        }
    }
    uint32_t t = sl->ticket;
    bool ok = sl->state == CYGM_OP_OK;
    unlock();
    if (ended) ESP_LOGI(TAG, "Operation test (ticket %u) %s", (unsigned)t, ok ? "ok" : "failed: never started");
}

void core_ops_tick(int64_t now_ms) { test_observe(now_ms, UINT32_MAX); }

void core_ops_print(void)
{
    if (!lock(UINT32_MAX)) {
        printf("OPS not started\n");
        return;
    }
    static const char *const st[] = {"idle", "running", "ok", "failed"};
    for (int k = 0; k < OPK_COUNT; k++) {
        const slot_t *sl = &s->slot[k];
        printf("OPS %-8s ticket=%u state=%s reason=%u%s\n", k_kind[k], (unsigned)sl->ticket, st[sl->state],
               (unsigned)sl->reason, sl->pending ? " pending" : "");
    }
    printf("OPS source configured=%d source=%d account=%s region=%u last_ok=%ld last_reason=%u\n", s->src.configured,
           (int)s->src.source, s->src.account_masked, (unsigned)s->src.region, (long)s->src.last_ok,
           (unsigned)s->src.last_reason);
    printf("OPS saved=%u scan=%u places=%u\n", (unsigned)s->saved.n, (unsigned)s->scan_n, (unsigned)s->place_n);
    unlock();
}

#endif /* !CONFIG_CYGM_MODEL_FAKE */
