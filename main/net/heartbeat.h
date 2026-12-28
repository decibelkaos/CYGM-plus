/*
 * The cygm.me device heartbeat: one HTTPS GET that puts this unit on the site's device map and in its
 * online count. Always on, by the owner's decision; it carries the weather place only when the user
 * has set one. The URL and the schedule are heartbeat_url.h (pure, host-tested).
 *
 * Optional by design: a beat runs on the network task after the glucose cycle, takes the network lock
 * only briefly, passes the same memory gate as the other optional fetches (core_mem_ok), and when
 * either says no it is skipped, never retried in a loop: the next period tries again. It never
 * touches glucose state. Nothing it logs or prints names the id, the coordinates or the city.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "heartbeat_url.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The network task, every pass. Beats on a Wi-Fi connect (once the clock is set: certificates are
 * checked against it) and then every 11 to 13 minutes while Wi-Fi stays up; also serves a beat asked
 * for with heartbeat_force(). The caller must not hold the network lock. */
void heartbeat_step(int64_t now_ms, bool wifi_up, bool clock_set, const hb_place_t *place);

/* Any other task (the bench console's `hb`): asks the network task for a beat now and waits up to
 * `wait_ms` for it. True with its result in *out, false if it had not run by then (it still runs). */
bool heartbeat_force(uint32_t wait_ms, hb_result_t *out);

/* "hb=<last result> n=<beats answered 200> fail=<failed> skip=<skipped> last_s=<seconds since the
 * last answered beat, -1 none> http=<last status, 0 none> loc=<1 if the last request carried the
 * place>", for `status`. */
void heartbeat_status(char *out, size_t size);

#ifdef __cplusplus
}
#endif
