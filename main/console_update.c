/*
 * Bench console for the firmware update service (cygm_update.h), both builds:
 *
 *   update status          every field of cygm_update_status_t as key=value; the real build adds a
 *                          second line (the running image, its slot and state, the self-test, the
 *                          automatic schedule, the voice bank on the unit)
 *   update check [beta]    a check now (with "beta" the beta manifest too); waits for it to end
 *   update install         install the offered image; returns at once (follow it with update status)
 *   update cancel          drop the offer
 *
 * Bench builds only: the product console's gate (console.c) answers help, info and status alone, and
 * "update" is not one of them.
 */
#include <stdio.h>
#include <string.h>

#include "console.h"
#include "cygm_update.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "update_rules.h"

#if CONFIG_CYGM_MODEL_FAKE
/* The fake build's service is model/update_fake.c (the UI track's). Weak references let this file link
 * in a tree without it; with it, they resolve to it (a weak reference never replaces a definition). */
extern bool cygm_update_status(cygm_update_status_t *out) __attribute__((weak));
extern bool cygm_update_check(bool beta) __attribute__((weak));
extern bool cygm_update_install(void) __attribute__((weak));
extern bool cygm_update_cancel(void) __attribute__((weak));
#define SERVICE_LINKED() (cygm_update_status != NULL && cygm_update_check != NULL && \
                          cygm_update_install != NULL && cygm_update_cancel != NULL)
#else
#include "core_update.h"
#define SERVICE_LINKED() true
#endif

#define CHECK_WAIT_MS 45000   /* two manifests at 10 s each, the lock wait and the handshakes */

static const char *or_dash(const char *s) { return s[0] ? s : "-"; }

static void print_status(void)
{
    cygm_update_status_t s;
    if (!cygm_update_status(&s)) {
        printf("UPDATE status unavailable\n");
        return;
    }
    printf("UPDATE seq=%lu state=%s reason=%s percent=%u channel=%s version=%s stage=%s date=%s checked_at=%lld "
           "rollback_pending=%d voice_included=%d\n",
           (unsigned long)s.seq, upd_state_name(s.state), upd_reason_name(s.reason), (unsigned)s.percent,
           s.channel ? "beta" : "public", or_dash(s.version), or_dash(s.stage), or_dash(s.date),
           (long long)s.checked_at, s.rollback_pending ? 1 : 0, s.voice_included ? 1 : 0);
#if !CONFIG_CYGM_MODEL_FAKE
    char line[256];
    core_update_describe(line, sizeof(line));
    printf("UPDATE %s\n", line);
#endif
}

static uint8_t state_now(void)
{
    cygm_update_status_t s;
    return cygm_update_status(&s) ? s.state : CYGM_UPD_IDLE;
}

static void cmd_check(const char *arg)
{
    bool beta = !strcmp(arg, "beta");
    if (arg[0] && !beta) {
        printf("usage: update check [beta]\n");
        return;
    }
    bool ok = cygm_update_check(beta);
    printf("UPDATE check %s (%s)\n", ok ? "accepted" : "refused: a check or an install is running",
           beta ? "public and beta" : "public");
    for (int waited = 0; ok && state_now() == CYGM_UPD_CHECKING && waited < CHECK_WAIT_MS; waited += 250) {
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    print_status();
}

bool console_update_cmd(char *line)
{
    if (!strcmp(line, "help")) {
        printf("update: update status | update check [beta] | update install | update cancel\n");
        return false;
    }
    if (strcmp(line, "update") != 0 && strncmp(line, "update ", 7) != 0) return false;
    const char *sub = line[6] ? line + 7 : "";
    while (*sub == ' ') sub++;
    if (!SERVICE_LINKED()) {
        printf("UPDATE service not linked in this build (model/update_fake.c is missing)\n");
        return true;
    }
    if (!sub[0] || !strcmp(sub, "status")) {
        print_status();
    } else if (!strcmp(sub, "check") || !strncmp(sub, "check ", 6)) {
        const char *arg = sub + 5;
        while (*arg == ' ') arg++;
        cmd_check(arg);
    } else if (!strcmp(sub, "install")) {
        bool ok = cygm_update_install();
        printf("UPDATE install %s\n", ok ? "accepted: the unit restarts when it is done"
                                         : "refused: no offer, or a guard (state and reason below)");
        print_status();
    } else if (!strcmp(sub, "cancel")) {
        printf("UPDATE cancel %s\n", cygm_update_cancel() ? "done: the offer is dropped" : "refused: no offer");
        print_status();
    } else {
        printf("usage: update status | update check [beta] | update install | update cancel\n");
    }
    return true;
}
