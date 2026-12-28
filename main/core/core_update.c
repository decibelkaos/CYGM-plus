/*
 * The firmware update service: see core_update.h for the command contract and cygm_update.h for the
 * UI's side. Checks run on core_net (its loop calls core_update_net_step()); an install runs on its
 * own task, upd_task, created for the install and deleted after it, with an internal stack because it
 * writes flash (spec D.6 R4). The status cache is a small struct under a spinlock, copied out whole,
 * with a sequence number, as core_battery.c keeps its view.
 *
 * Nothing restarts on a failure: the state goes FAILED with its reason, the fault bit goes up, the
 * network lock is released and the unit carries on with the image it runs.
 */
#include "sdkconfig.h"

#if !CONFIG_CYGM_MODEL_FAKE

#include "core_update.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "core_internal.h"
#include "core_mem.h"
#include "core_ops.h"
#include "core_sd.h"
#include "cygm_update.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net_lock.h"
#include "ota_client.h"
#include "time_sntp.h"
#include "update_rules.h"
#include "version.h"

static const char *TAG = "UPDATE";

#define UPD_TASK_STACK      8192      /* internal: the task writes flash (D.6 R4) */
#define UPD_TASK_PRIO       3
#define UPD_TASK_CORE       0
#define UPD_INSTALL_LOCK_MS 30000     /* core_net may be inside a fetch or a Wi-Fi join */
#define UPD_CHECK_LOCK_MS   10000
#define UPD_READY_MS        3000      /* READY stays on screen this long before the restart */
#define UPD_MEM_RETRY_MS    (5LL * 60 * 1000)
#define CORE_READ_WAIT_MS   50        /* the core lock is never held across I/O */

typedef struct {
    char body[UPD_MANIFEST_MAX];
    upd_manifest_t pub, beta;
    upd_manifest_t offer;             /* the offered image; written only in CHECKING, read only after AVAILABLE */
} upd_work_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
/* Under s_mux. */
static cygm_update_status_t s_st;
static bool s_req, s_req_beta;        /* a check asked for by hand, served by core_net */
static bool s_fault;                  /* CYGM_FAULT_UPDATE as it should be */
static int64_t s_auto_next_ms;        /* written by core_net; the console reads it */

static upd_work_t *s_w;               /* PSRAM; NULL until started, and every command refuses */
static bool s_pending;                /* the running image is PENDING_VERIFY (rollback armed) */
static bool s_selftest_done;          /* core_net only */
static bool s_fetch_ok;               /* core_net only: a glucose or weather fetch answered this boot */
static bool s_fault_applied;          /* core_net only */
static esp_err_t s_img_err;
static esp_ota_img_states_t s_img_state;
static TaskHandle_t s_task;

/* ---------------- the status cache ---------------- */

static void clear_offer_locked(void)
{
    memset(s_st.version, 0, sizeof(s_st.version));
    memset(s_st.stage, 0, sizeof(s_st.stage));
    memset(s_st.date, 0, sizeof(s_st.date));
    s_st.channel = 0;
    s_st.voice_included = false;
}

/* Caller holds s_mux. False, and nothing changes, for a change update_rules refuses. */
static bool apply_locked(uint8_t to, uint8_t reason, uint8_t percent)
{
    if (!upd_transition_ok(s_st.state, to)) return false;
    if (s_st.state == to && s_st.reason == reason && s_st.percent == percent) return true;
    if (to == CYGM_UPD_IDLE || to == CYGM_UPD_CHECKING || to == CYGM_UPD_UP_TO_DATE) clear_offer_locked();
    if (to == CYGM_UPD_FAILED) s_fault = true;
    if (to == CYGM_UPD_UP_TO_DATE || to == CYGM_UPD_AVAILABLE) s_fault = false;
    s_st.state = to;
    s_st.reason = reason;
    s_st.percent = percent;
    s_st.seq++;
    return true;
}

static bool set_state(uint8_t to, uint8_t reason, uint8_t percent)
{
    taskENTER_CRITICAL(&s_mux);
    uint8_t from = s_st.state;
    bool ok = apply_locked(to, reason, percent);
    taskEXIT_CRITICAL(&s_mux);
    if (!ok) ESP_LOGE(TAG, "State change %s -> %s refused", upd_state_name(from), upd_state_name(to));
    return ok;
}

static uint8_t percent_now(void)
{
    taskENTER_CRITICAL(&s_mux);
    uint8_t p = s_st.percent;
    taskEXIT_CRITICAL(&s_mux);
    return p;
}

static void fail(cygm_update_reason_t why)
{
    set_state(CYGM_UPD_FAILED, why, percent_now());
    ESP_LOGW(TAG, "Update failed: %s", upd_reason_name(why));
}

/* core_net: the snapshot's CYGM_FAULT_UPDATE follows s_fault. */
static void sync_fault(void)
{
    taskENTER_CRITICAL(&s_mux);
    bool want = s_fault;
    taskEXIT_CRITICAL(&s_mux);
    if (want == s_fault_applied) return;
    CORE_LOCK();
    if (want) {
        g_core.faults |= CYGM_FAULT_UPDATE;
    } else {
        g_core.faults &= ~(uint32_t)CYGM_FAULT_UPDATE;
    }
    CORE_UNLOCK();
    s_fault_applied = want;
}

/* ---------------- the UI's side (cygm_update.h) ---------------- */

bool cygm_update_status(cygm_update_status_t *out)
{
    if (out == NULL) return false;
    taskENTER_CRITICAL(&s_mux);
    *out = s_st;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

uint32_t cygm_update_seq(void) { return s_st.seq; }   /* one aligned 32-bit read */

static void wake_net(void)
{
    if (g_net_task) xTaskNotify(g_net_task, 0, eNoAction);
}

bool cygm_update_check(bool beta)
{
    if (s_w == NULL) return false;
    taskENTER_CRITICAL(&s_mux);
    bool ok = upd_check_accepted(s_st.state) && apply_locked(CYGM_UPD_CHECKING, CYGM_UPD_R_NONE, 0);
    if (ok) {
        s_req = true;
        s_req_beta = beta;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (ok) {
        ESP_LOGI(TAG, "Check asked for (%s)", beta ? "public and beta" : "public");
        wake_net();
    }
    return ok;
}

/* What the guards look at, but the state and rollback_pending (read under s_mux). False when the core
 * lock did not answer within `wait`. */
static bool read_guards(upd_guard_in_t *g, TickType_t wait)
{
    memset(g, 0, sizeof(*g));
    g->time_valid = time_synced();
    g->op_running = core_ops_running(OPK_SIGNIN) || core_ops_running(OPK_RESET);
    if (g_core_lock == NULL || xSemaphoreTake(g_core_lock, wait) != pdTRUE) return false;
    g->alarm_active = g_core.alarm.active || g_core.alarm.sounding;
    g->wifi_up = g_core.wifi;
    xSemaphoreGive(g_core_lock);
    return true;
}

static void upd_task(void *arg);

bool cygm_update_install(void)
{
    if (s_w == NULL) return false;
    upd_guard_in_t g;
    bool answered = read_guards(&g, pdMS_TO_TICKS(CORE_READ_WAIT_MS));
    if (!answered) g.alarm_active = true;   // unknown counts as busy
    cygm_update_reason_t why;
    taskENTER_CRITICAL(&s_mux);
    g.state = s_st.state;
    g.rollback_pending = s_st.rollback_pending;   // until marked valid the IDF refuses to write the other slot
    upd_install_t d = upd_install_decide(&g, &why);
    if (d == UPD_INSTALL_START) {
        apply_locked(CYGM_UPD_DOWNLOADING, CYGM_UPD_R_NONE, 0);
    } else if (d == UPD_INSTALL_REFUSED) {
        apply_locked(CYGM_UPD_FAILED, why, 0);
    }
    taskEXIT_CRITICAL(&s_mux);

    if (d == UPD_INSTALL_NO_OFFER) {
        ESP_LOGW(TAG, "Install refused: no offer (%s)", upd_state_name(g.state));
        return false;
    }
    if (d == UPD_INSTALL_REFUSED) {
        ESP_LOGW(TAG, "Install refused: %s (alarm %d, sign-in or reset %d, unconfirmed image %d, clock %d, Wi-Fi %d)",
                 upd_reason_name(why), g.alarm_active, g.op_running, g.rollback_pending, g.time_valid, g.wifi_up);
        return false;
    }
    if (!core_mem_ok("update install") ||
        xTaskCreatePinnedToCore(upd_task, "upd_task", UPD_TASK_STACK, NULL, UPD_TASK_PRIO, &s_task, UPD_TASK_CORE) !=
            pdPASS) {
        fail(CYGM_UPD_R_MEMORY);
        return false;
    }
    return true;
}

bool cygm_update_cancel(void)
{
    taskENTER_CRITICAL(&s_mux);
    bool ok = upd_cancel_accepted(s_st.state) && apply_locked(CYGM_UPD_IDLE, CYGM_UPD_R_NONE, 0);
    taskEXIT_CRITICAL(&s_mux);
    if (ok) ESP_LOGI(TAG, "Offer dropped");
    return ok;
}

/* ---------------- checks (core_net) ---------------- */

/* The bank on the unit already equals the offer's: nothing to write. */
static bool voice_current(const upd_manifest_t *m)
{
    uint8_t have[UPD_SHA_BYTES];
    return ota_voice_sha256(m->voice_size, have) && memcmp(have, m->voice_sha, sizeof(have)) == 0;
}

/* One manifest, fetched and parsed into *m. Network lock held. */
static cygm_update_reason_t read_manifest(const char *which, const char *link, upd_manifest_t *m)
{
    size_t n = 0;
    cygm_update_reason_t r = ota_fetch_manifest(link, s_w->body, sizeof(s_w->body), &n);
    if (r == CYGM_UPD_R_NONE) r = upd_manifest_parse(s_w->body, n, false, m);
    if (r == CYGM_UPD_R_NONE) {
        ESP_LOGI(TAG, "%s manifest: %s %s %s%s", which, m->version, m->stage, m->date, m->has_voice ? ", voice bank" : "");
    } else {
        ESP_LOGW(TAG, "%s manifest: %s (%u bytes)", which, upd_reason_name(r), (unsigned)n);
    }
    return r;
}

/* A check already in CHECKING: fetch, parse, decide. True when it ended UP_TO_DATE or AVAILABLE. */
static bool run_check(bool beta, bool by_hand)
{
    upd_guard_in_t g;
    read_guards(&g, portMAX_DELAY);
    cygm_update_reason_t r = upd_check_guard(&g);
    if (r == CYGM_UPD_R_NONE && by_hand && !core_mem_ok("update check")) r = CYGM_UPD_R_MEMORY;
    if (r == CYGM_UPD_R_NONE && !net_lock_take(UPD_CHECK_LOCK_MS)) r = CYGM_UPD_R_NO_NETWORK;
    if (r != CYGM_UPD_R_NONE) {
        fail(r);
        return false;
    }
    cygm_update_reason_t rp = read_manifest("Public", UPD_PUBLIC_URL, &s_w->pub);
    cygm_update_reason_t rb = beta ? read_manifest("Beta", UPD_BETA_URL, &s_w->beta) : CYGM_UPD_R_NONE;
    net_lock_give();

    const upd_ver_t running = {CYGM_VERSION_MAJOR, CYGM_VERSION_MINOR, CYGM_VERSION_PATCH};
    int offer = upd_pick_offer(&running, rp == CYGM_UPD_R_NONE ? &s_w->pub : NULL,
                               beta && rb == CYGM_UPD_R_NONE ? &s_w->beta : NULL);
    cygm_update_reason_t why;
    cygm_update_state_t end = upd_check_end(offer, rp, rb, &why);
    bool voice = false;
    if (end == CYGM_UPD_AVAILABLE) {
        s_w->offer = offer == 0 ? s_w->pub : s_w->beta;
        voice = s_w->offer.has_voice && !voice_current(&s_w->offer);
    }
    if (end == CYGM_UPD_FAILED) {
        fail(why);
        return false;
    }
    const time_t at = time_synced() ? time(NULL) : 0;
    _Static_assert(sizeof(s_st.version) == sizeof(s_w->offer.version) && sizeof(s_st.stage) == sizeof(s_w->offer.stage) &&
                       sizeof(s_st.date) == sizeof(s_w->offer.date),
                   "the offer's strings copy whole into the status");
    taskENTER_CRITICAL(&s_mux);
    bool ok = apply_locked(end, CYGM_UPD_R_NONE, 0);
    if (ok) {
        s_st.checked_at = at;
        if (end == CYGM_UPD_AVAILABLE) {
            memcpy(s_st.version, s_w->offer.version, sizeof(s_st.version));
            memcpy(s_st.stage, s_w->offer.stage, sizeof(s_st.stage));
            memcpy(s_st.date, s_w->offer.date, sizeof(s_st.date));
            s_st.channel = (uint8_t)offer;
            s_st.voice_included = voice;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    if (end == CYGM_UPD_AVAILABLE) {
        ESP_LOGW(TAG, "Offer: %s from the %s manifest%s (running %s)", s_w->offer.version, offer ? "beta" : "public",
                 voice ? ", with a new voice bank" : "", CYGM_VERSION_STRING);
    } else {
        ESP_LOGI(TAG, "Up to date (%s)%s", CYGM_VERSION_STRING, by_hand ? "" : ", automatic check");
    }
    return ok;
}

static void selftest_step(int64_t now_ms)
{
    if (!s_pending || s_selftest_done) return;
    upd_selftest_t t = upd_selftest(true, s_fetch_ok, now_ms);
    if (t == UPD_ST_WAIT) return;
    s_selftest_done = true;
    if (t == UPD_ST_EXPIRED) {
        ESP_LOGE(TAG, "Self-test: not passed within 10 minutes; the image stays unconfirmed and the next reset "
                      "returns to the previous one");
        return;
    }
    esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGW(TAG, "Self-test passed (%s at %lld s): image marked valid: %s", s_fetch_ok ? "a fetch answered" : "uptime",
             (long long)(now_ms / 1000), esp_err_to_name(e));
    if (e == ESP_OK) {
        taskENTER_CRITICAL(&s_mux);
        s_st.rollback_pending = false;
        s_st.seq++;
        taskEXIT_CRITICAL(&s_mux);
    }
}

void core_update_note_fetch(bool glucose, int64_t now_ms)
{
    s_fetch_ok = true;
    if (!glucose) return;
    taskENTER_CRITICAL(&s_mux);
    bool first = s_auto_next_ms == 0;
    if (first) s_auto_next_ms = now_ms + UPD_FIRST_DELAY_MS;
    taskEXIT_CRITICAL(&s_mux);
    if (first) ESP_LOGI(TAG, "First update check in %lld s", (long long)(UPD_FIRST_DELAY_MS / 1000));
}

static void set_auto_next(int64_t at)
{
    taskENTER_CRITICAL(&s_mux);
    s_auto_next_ms = at;
    taskEXIT_CRITICAL(&s_mux);
}

void core_update_net_step(int64_t now_ms)
{
    if (s_w == NULL) return;
    selftest_step(now_ms);

    taskENTER_CRITICAL(&s_mux);
    bool req = s_req, beta = s_req_beta;
    s_req = false;
    upd_auto_in_t a = {.now_ms = now_ms, .next_ms = s_auto_next_ms, .state = s_st.state};
    taskEXIT_CRITICAL(&s_mux);

    if (req) {
        run_check(beta, true);
    } else if (a.next_ms != 0 && now_ms >= a.next_ms) {
        upd_guard_in_t g;
        read_guards(&g, portMAX_DELAY);
        a.wifi_up = g.wifi_up;
        a.time_valid = g.time_valid;
        a.alarm_active = g.alarm_active;
        switch (upd_auto_decide(&a)) {
        case UPD_AUTO_WAIT:
            break;
        case UPD_AUTO_SKIP:
            set_auto_next(upd_auto_next(now_ms, true));
            ESP_LOGI(TAG, "Automatic check skipped (%s)", upd_state_name(a.state));
            break;
        case UPD_AUTO_RUN:
            if (!core_mem_ok("update check")) {
                set_auto_next(now_ms + UPD_MEM_RETRY_MS);
                break;
            }
            taskENTER_CRITICAL(&s_mux);
            bool started = upd_check_accepted(s_st.state) && apply_locked(CYGM_UPD_CHECKING, CYGM_UPD_R_NONE, 0);
            taskEXIT_CRITICAL(&s_mux);
            if (started) set_auto_next(upd_auto_next(core_now_ms(), run_check(false, false)));
            break;
        }
    }
    sync_fault();
}

/* ---------------- install (upd_task) ---------------- */

static void progress_app(uint8_t p) { set_state(CYGM_UPD_DOWNLOADING, CYGM_UPD_R_NONE, p); }
static void progress_voice(uint8_t p) { set_state(CYGM_UPD_WRITING_VOICE, CYGM_UPD_R_NONE, p); }

static void upd_task(void *arg)
{
    (void)arg;
    const upd_manifest_t *o = &s_w->offer;
    ESP_LOGW(TAG, "Installing %s; glucose fetches wait until it ends", o->version);
    cygm_update_reason_t r = CYGM_UPD_R_NONE;
    const bool locked = net_lock_take(UPD_INSTALL_LOCK_MS);
    if (!locked) r = CYGM_UPD_R_NO_NETWORK;

    const esp_partition_t *part = NULL;
    if (r == CYGM_UPD_R_NONE) {
        part = esp_ota_get_next_update_partition(NULL);
        if (part == NULL) r = CYGM_UPD_R_FLASH;
    }
    if (r == CYGM_UPD_R_NONE) r = ota_download_app(o->firmware_url, part, progress_app);
    if (r == CYGM_UPD_R_NONE) r = ota_check_slot(part);
    if (r == CYGM_UPD_R_NONE && o->has_voice) {
        bool same = voice_current(o);
        taskENTER_CRITICAL(&s_mux);
        if (s_st.voice_included == same) {
            s_st.voice_included = !same;
            s_st.seq++;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (same) {
            ESP_LOGI(TAG, "Voice bank already current; not written");
        } else {
            set_state(CYGM_UPD_WRITING_VOICE, CYGM_UPD_R_NONE, 0);
            r = ota_download_voice(o->voice_url, o->voice_size, o->voice_sha, progress_voice);
        }
    }
    if (r == CYGM_UPD_R_NONE) {
        esp_err_t e = esp_ota_set_boot_partition(part);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_set_boot_partition: %s", esp_err_to_name(e));
            r = CYGM_UPD_R_FLASH;
        }
    }
    const unsigned stack_free = (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t));
    if (r == CYGM_UPD_R_NONE) {
        set_state(CYGM_UPD_READY, CYGM_UPD_R_NONE, 100);
        ESP_LOGW(TAG, "%s written to %s; restarting in %d s (upd_task stack free %u of %d)", o->version, part->label,
                 UPD_READY_MS / 1000, stack_free, UPD_TASK_STACK);
        // The lock stays held: nothing starts a request during the restart.
        vTaskDelay(pdMS_TO_TICKS(UPD_READY_MS));
        core_sd_flush_wait(1000);   // the card's buffered rows, written by core_net
        esp_restart();
    }
    fail(r);
    ESP_LOGW(TAG, "Still running %s; the other slot is not marked for boot (upd_task stack free %u of %d)",
             CYGM_VERSION_STRING, stack_free, UPD_TASK_STACK);
    if (locked) net_lock_give();
    s_task = NULL;
    vTaskDelete(NULL);
}

/* ---------------- boot and the console ---------------- */

static const char *img_state_name(void)
{
    if (s_img_err != ESP_OK) return "none";   // no otadata entry: installed by USB
    switch (s_img_state) {
    case ESP_OTA_IMG_NEW: return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending_verify";
    case ESP_OTA_IMG_VALID: return "valid";
    case ESP_OTA_IMG_INVALID: return "invalid";
    case ESP_OTA_IMG_ABORTED: return "aborted";
    case ESP_OTA_IMG_UNDEFINED: return "undefined";
    default: return "?";
    }
}

void core_update_start(void)
{
    if (s_w != NULL) return;
    s_w = heap_caps_calloc(1, sizeof(*s_w), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_w == NULL) {
        ESP_LOGE(TAG, "No PSRAM for the update service; updates are off this boot");
        return;
    }
    const esp_partition_t *run = esp_ota_get_running_partition();
    s_img_err = run ? esp_ota_get_state_partition(run, &s_img_state) : ESP_ERR_NOT_FOUND;
    // Only PENDING_VERIFY is a trial boot. A unit with an older bootloader (no rollback) leaves a new
    // image in NEW, which it never rolls back: nothing to confirm.
    s_pending = s_img_err == ESP_OK && s_img_state == ESP_OTA_IMG_PENDING_VERIFY;
    s_st.rollback_pending = s_pending;
    ESP_LOGI(TAG, "Running %s from %s, image state %s%s", CYGM_VERSION_STRING, run ? run->label : "?",
             img_state_name(), s_pending ? ": kept once the self-test passes" : "");
}

void core_update_describe(char *out, size_t size)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    taskENTER_CRITICAL(&s_mux);
    int64_t next_ms = s_auto_next_ms;
    taskEXIT_CRITICAL(&s_mux);
    long long auto_in = next_ms ? (long long)((next_ms - core_now_ms()) / 1000) : -1LL;
    char voice[96];
    ota_voice_describe(voice, sizeof(voice));
    snprintf(out, size, "running=%d.%d.%d slot=%s next_slot=%s img=%s selftest=%s fetch_ok=%d auto_in_s=%lld task=%d %s",
             CYGM_VERSION_MAJOR, CYGM_VERSION_MINOR, CYGM_VERSION_PATCH, run ? run->label : "?", next ? next->label : "?",
             img_state_name(), !s_pending ? "none" : (s_selftest_done ? "done" : "waiting"), s_fetch_ok ? 1 : 0, auto_in,
             s_task != NULL ? 1 : 0, voice);
}

#endif /* !CONFIG_CYGM_MODEL_FAKE */
