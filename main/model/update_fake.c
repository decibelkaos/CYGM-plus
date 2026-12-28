/*
 * Simulated firmware update service (cygm_update.h) for the synthetic model, so the Update page, the
 * System row and the home chip can be built and photographed on CONFIG_CYGM_MODEL_FAKE=y. Built only
 * in that configuration; the real service is main/core/core_update.c.
 *
 * A check "finds" 2.0.99 after 1.5 s; an install walks DOWNLOADING 0..100 % over 6 s and WRITING_VOICE
 * 0..100 % over 3 s, holds READY for 3 s and returns to IDLE (the fake build never restarts). The
 * console (console_ops.c) chooses what checks and installs do until it is told otherwise:
 *   updfake found          a check offers 2.0.99 (the default)
 *   updfake none           a check finds nothing newer
 *   updfake fail <reason>  NO_NETWORK, NO_TIME, MANIFEST, MANIFEST_BAD, URL_REFUSED end the check FAILED;
 *                          BUSY refuses the install; MEMORY fails it at 0 %, DOWNLOAD at 40 %, IMAGE_BAD at
 *                          the end of the download, VOICE at 50 % of the voice bank, FLASH at the boot switch
 * Like ops_fake.c the state settles lazily, whenever the seq or the status is read, so it needs no task.
 * Nothing touches flash, NVS or the network.
 */
#include "sdkconfig.h"

#if CONFIG_CYGM_MODEL_FAKE

#include <stdio.h>
#include <string.h>

#include "cygm_update.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#define FAKE_EPOCH_BASE 1793750000   /* the fake model's clock (model_fake.c) */
#define CHECK_MS        1500
#define DOWNLOAD_MS     6000
#define VOICE_MS        3000
#define READY_MS        3000

typedef enum { UF_FOUND = 0, UF_NONE, UF_FAIL } uf_mode_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static cygm_update_status_t s_st = {.seq = 1};
static int64_t s_t0;                 /* when the current state began, esp_timer microseconds */
static uint8_t s_mode = UF_FOUND;
static uint8_t s_fail;               /* the reason UF_FAIL gives */

static time_t fake_now(void) { return (time_t)(FAKE_EPOCH_BASE + esp_timer_get_time() / 1000000); }

static bool fails_check(uint8_t r)
{
    return r == CYGM_UPD_R_NO_NETWORK || r == CYGM_UPD_R_NO_TIME || r == CYGM_UPD_R_MANIFEST ||
           r == CYGM_UPD_R_MANIFEST_BAD || r == CYGM_UPD_R_URL_REFUSED || r == CYGM_UPD_R_NONE;
}

static bool fail_is(uint8_t r) { return s_mode == UF_FAIL && s_fail == r; }

static void clear_offer(void)
{
    s_st.version[0] = s_st.stage[0] = s_st.date[0] = '\0';
    s_st.channel = 0;
    s_st.voice_included = false;
}

/* Caller holds s_mux. */
static void enter(uint8_t state, int64_t at)
{
    s_st.state = state;
    s_st.percent = 0;
    s_t0 = at;
    s_st.seq++;
}

static void fail(uint8_t reason, int64_t at)
{
    s_st.reason = reason;
    enter(CYGM_UPD_FAILED, at);
}

static void set_percent(int64_t ms, int64_t span)
{
    const uint8_t p = (uint8_t)(ms >= span ? 100 : ms * 100 / span);
    if (p != s_st.percent) {
        s_st.percent = p;
        s_st.seq++;
    }
}

/* Moves the state on to where the clock says it is now, through as many steps as have passed.
 * Caller holds s_mux. */
static void settle(int64_t now)
{
    for (;;) {
        const int64_t ms = (now - s_t0) / 1000;
        switch (s_st.state) {
        case CYGM_UPD_CHECKING:
            if (ms < CHECK_MS) {
                return;
            }
            if (s_mode == UF_FAIL && fails_check(s_fail)) {
                fail(s_fail, now);
                return;
            }
            s_st.checked_at = fake_now();
            s_st.reason = CYGM_UPD_R_NONE;
            if (s_mode == UF_NONE) {
                enter(CYGM_UPD_UP_TO_DATE, now);
                return;
            }
            snprintf(s_st.version, sizeof(s_st.version), "2.0.99");
            snprintf(s_st.stage, sizeof(s_st.stage), "Beta");
            snprintf(s_st.date, sizeof(s_st.date), "2026-11-08");
            s_st.voice_included = true;
            enter(CYGM_UPD_AVAILABLE, now);
            return;
        case CYGM_UPD_DOWNLOADING:
            if (fail_is(CYGM_UPD_R_MEMORY)) {
                fail(CYGM_UPD_R_MEMORY, now);
                return;
            }
            if (fail_is(CYGM_UPD_R_DOWNLOAD) && ms * 100 >= DOWNLOAD_MS * 40) {
                fail(CYGM_UPD_R_DOWNLOAD, now);
                return;
            }
            if (ms < DOWNLOAD_MS) {
                set_percent(ms, DOWNLOAD_MS);
                return;
            }
            if (fail_is(CYGM_UPD_R_IMAGE_BAD)) {
                fail(CYGM_UPD_R_IMAGE_BAD, now);
                return;
            }
            enter(s_st.voice_included ? CYGM_UPD_WRITING_VOICE : CYGM_UPD_READY, s_t0 + DOWNLOAD_MS * 1000LL);
            break;
        case CYGM_UPD_WRITING_VOICE:
            if (fail_is(CYGM_UPD_R_VOICE) && ms * 100 >= VOICE_MS * 50) {
                fail(CYGM_UPD_R_VOICE, now);
                return;
            }
            if (ms < VOICE_MS) {
                set_percent(ms, VOICE_MS);
                return;
            }
            if (fail_is(CYGM_UPD_R_FLASH)) {
                fail(CYGM_UPD_R_FLASH, now);
                return;
            }
            enter(CYGM_UPD_READY, s_t0 + VOICE_MS * 1000LL);
            break;
        case CYGM_UPD_READY:
            if (ms < READY_MS) {
                return;
            }
            clear_offer();   /* the fake build does not restart */
            enter(CYGM_UPD_IDLE, s_t0 + READY_MS * 1000LL);
            return;
        default:
            return;
        }
    }
}

uint32_t cygm_update_seq(void)
{
    taskENTER_CRITICAL(&s_mux);
    settle(esp_timer_get_time());
    const uint32_t seq = s_st.seq;
    taskEXIT_CRITICAL(&s_mux);
    return seq;
}

bool cygm_update_status(cygm_update_status_t *out)
{
    taskENTER_CRITICAL(&s_mux);
    settle(esp_timer_get_time());
    *out = s_st;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

static bool running(uint8_t state)
{
    return state == CYGM_UPD_CHECKING || state == CYGM_UPD_DOWNLOADING || state == CYGM_UPD_WRITING_VOICE ||
           state == CYGM_UPD_READY;
}

bool cygm_update_check(bool beta)
{
    const int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_mux);
    settle(now);
    const bool ok = !running(s_st.state);
    if (ok) {
        clear_offer();
        s_st.channel = beta ? 1 : 0;   /* the fake's offer says it came from the channel asked for */
        s_st.reason = CYGM_UPD_R_NONE;
        enter(CYGM_UPD_CHECKING, now);
    }
    taskEXIT_CRITICAL(&s_mux);
    printf("UPDFAKE check beta=%d %s\n", beta, ok ? "started" : "refused: an update is running");
    return ok;
}

bool cygm_update_install(void)
{
    const int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_mux);
    settle(now);
    const bool offered = s_st.state == CYGM_UPD_AVAILABLE;
    const bool ok = offered && !fail_is(CYGM_UPD_R_BUSY);
    if (ok) {
        enter(CYGM_UPD_DOWNLOADING, now);
    }
    taskEXIT_CRITICAL(&s_mux);
    printf("UPDFAKE install %s\n", ok ? "started" : offered ? "refused: busy" : "refused: nothing offered");
    return ok;
}

bool cygm_update_cancel(void)
{
    const int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_mux);
    settle(now);
    const bool ok = !running(s_st.state);
    if (ok) {
        clear_offer();
        enter(CYGM_UPD_IDLE, now);
    }
    taskEXIT_CRITICAL(&s_mux);
    printf("UPDFAKE cancel %s\n", ok ? "done" : "refused: an update is running");
    return ok;
}

/* ---- console hooks (console_ops.c), not part of the contract ---- */

void update_fake_set(int mode, uint8_t reason)
{
    taskENTER_CRITICAL(&s_mux);
    s_mode = (uint8_t)mode;
    s_fail = reason;
    taskEXIT_CRITICAL(&s_mux);
}

void update_fake_print(void)
{
    cygm_update_status_t s;
    cygm_update_status(&s);
    static const char *const k_mode[] = {"found", "none", "fail"};
    printf("UPDFAKE mode=%s fail_reason=%u seq=%lu state=%u reason=%u percent=%u channel=%u version=\"%.*s\" "
           "stage=\"%.*s\" date=\"%.*s\" checked_at=%lld rollback_pending=%d voice_included=%d\n",
           k_mode[s_mode < 3 ? s_mode : 0], (unsigned)s_fail, (unsigned long)s.seq, (unsigned)s.state,
           (unsigned)s.reason, (unsigned)s.percent, (unsigned)s.channel, (int)sizeof(s.version), s.version,
           (int)sizeof(s.stage), s.stage, (int)sizeof(s.date), s.date, (long long)s.checked_at, s.rollback_pending,
           s.voice_included);
}

#endif /* CONFIG_CYGM_MODEL_FAKE */
