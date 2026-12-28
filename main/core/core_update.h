/*
 * The firmware update service's core side (spec D.11, track W8): the status cache behind
 * cygm_update.h, the checks, the install task and the rollback self-test. Real build only; the fake
 * build's cygm_update_* are model/update_fake.c. The rules are update_rules.h, the HTTP and flash work
 * net/ota_client.h.
 *
 * Commands (cygm_update.h), as implemented here:
 *   cygm_update_check(beta)  false while a check or an install runs (nothing changes). Otherwise true
 *                            and CHECKING at once; core_net fetches within a second. Wi-Fi down, no
 *                            clock or the memory gate end it FAILED (NO_NETWORK, NO_TIME, MEMORY).
 *   cygm_update_install()    false and nothing changes when the state is not AVAILABLE. False and
 *                            FAILED with the reason when a guard refuses (BUSY: an alarm, a sign-in or
 *                            reset, an unconfirmed image; NO_TIME; NO_NETWORK) or the memory gate does
 *                            (MEMORY). True and DOWNLOADING otherwise.
 *   cygm_update_cancel()     true only in AVAILABLE (back to IDLE).
 * CYGM_FAULT_UPDATE is set while the state is FAILED, and stays set through a new check until one ends
 * UP_TO_DATE or AVAILABLE. core_net applies it to the snapshot within a second.
 *
 * The automatic check: 90 s after the boot's first good glucose fetch, then every 24 h (an hour after
 * one that failed), public manifest only, on core_net under the network lock and the memory gate, never
 * while an alarm is active, and never while an offer is waiting (so a beta found by hand stays offered).
 * A unit with no glucose source never checks by itself.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* core_start(), before the core's tasks: the work buffers (PSRAM) and the image's rollback state. */
void core_update_start(void);

/* core_net, every pass, after the heartbeat, without the network lock held: the self-test, a check
 * asked for by hand, the automatic schedule, and the fault bit. */
void core_update_net_step(int64_t now_ms);

/* core_net: a glucose fetch (glucose true) or a weather fetch answered. The first glucose one starts
 * the automatic schedule; either passes the rollback self-test. */
void core_update_note_fetch(bool glucose, int64_t now_ms);

/* The console's second line: the running image, its slot and state, the self-test, the schedule and
 * the voice bank on the unit, as key=value pairs. */
void core_update_describe(char *out, size_t size);

#ifdef __cplusplus
}
#endif
