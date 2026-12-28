/*
 * Simulated memory card service (cygm_sd.h) for the synthetic model, so the System row and the Memory card
 * page can be built and photographed on CONFIG_CYGM_MODEL_FAKE=y. Built only in that configuration; the real
 * service is main/core/core_sd.c.
 *
 * The state stays where the console (console_ops.c) puts it:
 *   sdfake none|mounted|format|unusable|suspended   the card's state; mounted is a card sold as 8 GB
 *                                                   (7,580 MB, 7,372 MB free) holding 12 day files
 *   sdfake rows <saved> <lost>                       the counts since boot; saved > 0 marks a save now
 *   sdfake days <n>                                  the day files on the card
 *   sdfake formatfail                                the next format ends FAILED, in NEEDS_FORMAT
 *   sdfake show                                      the status as the UI reads it
 * `logging` follows system.sd_logging (505), read whenever the seq or the status is read, so the toggle on
 * the page moves the seq like the real service. cygm_sd_format() takes the real service's accept rule
 * (sd_rules.c), shows FORMATTING for 4 s and ends MOUNTED and empty (format_result OK), or as sdfake formatfail
 * says. The end is noticed when the status is next read. Nothing touches a card, a file or NVS.
 */
#include "sdkconfig.h"

#if CONFIG_CYGM_MODEL_FAKE

#include <stdio.h>
#include <string.h>

#include "cygm_sd.h"
#include "cygm_settings.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "sd_rules.h"

#define FAKE_EPOCH_BASE 1793750000   /* the fake model's clock (model_fake.c) */
#define FAKE_TOTAL_MB   7580
#define FAKE_FREE_MB    7372
#define FAKE_EMPTY_MB   7576         /* free on the same card just formatted */
#define FAKE_DAY_FILES  12
#define FAKE_FORMAT_US  (4 * 1000 * 1000)

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static cygm_sd_status_t s_st = {.seq = 1, .logging = true};
static int64_t s_format_end_us;      /* while FORMATTING: when it ends */
static bool s_format_fail;           /* the format running ends FAILED */
static bool s_fail_next;             /* sdfake formatfail: the next one will */

static time_t fake_now(void) { return (time_t)(FAKE_EPOCH_BASE + esp_timer_get_time() / 1000000); }

/* Brings `logging` in line with the setting, and ends a format whose time is up. A missed read keeps the value
 * read last. */
static void follow(void)
{
    int32_t v;
    const bool have = cygm_setting_get_i(CYGM_SETTING_SYSTEM_SD_LOGGING, &v);
    const int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_mux);
    if (have && s_st.logging != (v != 0)) {
        s_st.logging = v != 0;
        s_st.seq++;
    }
    if (s_st.state == CYGM_SD_FORMATTING && now >= s_format_end_us) {
        s_st.state = s_format_fail ? CYGM_SD_NEEDS_FORMAT : CYGM_SD_MOUNTED;
        s_st.total_mb = s_format_fail ? 0 : FAKE_TOTAL_MB;
        s_st.free_mb = s_format_fail ? 0 : FAKE_EMPTY_MB;
        s_st.day_files = 0;
        s_st.format_result = s_format_fail ? CYGM_SD_FMT_FAILED : CYGM_SD_FMT_OK;
        s_st.seq++;
    }
    taskEXIT_CRITICAL(&s_mux);
}

uint32_t cygm_sd_seq(void)
{
    follow();
    taskENTER_CRITICAL(&s_mux);
    const uint32_t seq = s_st.seq;
    taskEXIT_CRITICAL(&s_mux);
    return seq;
}

bool cygm_sd_status(cygm_sd_status_t *out)
{
    follow();
    taskENTER_CRITICAL(&s_mux);
    *out = s_st;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

bool cygm_sd_format(void)
{
    follow();
    const int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_mux);
    const bool ok = sd_format_ok(s_st.state, s_st.state == CYGM_SD_FORMATTING);
    if (ok) {
        s_st.state = CYGM_SD_FORMATTING;
        s_st.total_mb = s_st.free_mb = 0;
        s_st.day_files = 0;
        s_st.format_result = CYGM_SD_FMT_NONE;
        s_st.seq++;
        s_format_end_us = now + FAKE_FORMAT_US;
        s_format_fail = s_fail_next;
        s_fail_next = false;
    }
    taskEXIT_CRITICAL(&s_mux);
    printf("SDFAKE format %s\n", ok ? "accepted: formatting for 4 s" : "refused");
    return ok;
}

/* ---- console hooks (console_ops.c) and the simulator, not part of the contract ---- */

void sd_fake_set_state(uint8_t state)
{
    const bool mounted = state == CYGM_SD_MOUNTED;
    taskENTER_CRITICAL(&s_mux);
    s_st.state = state;
    s_st.total_mb = mounted ? FAKE_TOTAL_MB : 0;
    s_st.free_mb = mounted ? FAKE_FREE_MB : 0;
    s_st.day_files = mounted ? FAKE_DAY_FILES : 0;
    s_st.seq++;
    taskEXIT_CRITICAL(&s_mux);
}

void sd_fake_set_rows(uint32_t saved, uint32_t lost)
{
    const time_t now = fake_now();
    taskENTER_CRITICAL(&s_mux);
    s_st.rows_saved = saved;
    s_st.rows_lost = lost;
    s_st.last_save = saved ? now : 0;
    s_st.seq++;
    taskEXIT_CRITICAL(&s_mux);
}

void sd_fake_set_days(uint16_t days)
{
    taskENTER_CRITICAL(&s_mux);
    s_st.day_files = days;
    s_st.seq++;
    taskEXIT_CRITICAL(&s_mux);
}

void sd_fake_format_fail(void)
{
    taskENTER_CRITICAL(&s_mux);
    s_fail_next = true;
    taskEXIT_CRITICAL(&s_mux);
}

/* Forgets the last format's result and a pending formatfail (the simulator's scenarios start clean). */
void sd_fake_format_reset(void)
{
    taskENTER_CRITICAL(&s_mux);
    s_fail_next = false;
    if (s_st.format_result != CYGM_SD_FMT_NONE) {
        s_st.format_result = CYGM_SD_FMT_NONE;
        s_st.seq++;
    }
    taskEXIT_CRITICAL(&s_mux);
}

void sd_fake_print(void)
{
    cygm_sd_status_t s;
    cygm_sd_status(&s);
    static const char *const k_state[] = {"none", "mounted", "format", "unusable", "suspended", "formatting"};
    printf("SDFAKE seq=%lu state=%u %s logging=%d total_mb=%lu free_mb=%lu rows_saved=%lu rows_lost=%lu "
           "day_files=%u last_save=%lld format=%s fail_next=%d\n",
           (unsigned long)s.seq, (unsigned)s.state, s.state <= CYGM_SD_FORMATTING ? k_state[s.state] : "?",
           s.logging, (unsigned long)s.total_mb, (unsigned long)s.free_mb, (unsigned long)s.rows_saved,
           (unsigned long)s.rows_lost, (unsigned)s.day_files, (long long)s.last_save,
           sd_format_result_name(s.format_result), s_fail_next);
}

#endif /* CONFIG_CYGM_MODEL_FAKE */
