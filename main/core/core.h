/*
 * Data-core functions outside the UI contract, for the bench console and for
 * later stages. Like the contract's commands, every one returns at once.
 */
#pragma once

#include <stdbool.h>

#include "cgm_types.h"
#include "esp_err.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One line for the bench console: Wi-Fi, provider, data state, ages, alarm, heap, PSRAM,
 * history count. Never contains a credential, a network name or a place. The buffer is static:
 * print it before calling again. */
const char *core_status_line(void);

/* The UI reports a touch, so the alarm engine's 30-minute unattended stand-down knows someone
 * is there. Until something calls this, the device counts as unattended since boot. */
void core_note_user_activity(void);

/* Ask the network task to sign in to `p` with these credentials (copied, then wiped after the
 * attempt). On failure the previous provider stays signed in and nothing is saved. The result
 * shows in the snapshot's data state and in the log. ESP_ERR_INVALID_STATE if a request is
 * still pending, ESP_ERR_INVALID_ARG if a string does not fit. */
esp_err_t core_request_signin(cgm_provider_t p, const char *a, const char *b);

#if CONFIG_CYGM_SELFTEST
/* Run the device-side checks (timezone rules against tzdata vectors on this C library) and
 * print PASS/FAIL lines. Blocks for well under a second. */
void core_selftest(void);
#endif

#ifdef __cplusplus
}
#endif
