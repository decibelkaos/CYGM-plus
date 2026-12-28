/*
 * Past days (W15), the core's side: cygm_days.h on the unit. Real build only; the synthetic build's service
 * is model/days_fake.c. The rules (dates, a day's start and end, the source, the list merge, the day file's
 * rows, the thinning) are days_rules.h.
 *
 * A day the ring holds is copied on the asking task, at once, under the ring lock (binary searches, no scan).
 * A day from the card is read on core_net in steps: each step reads 4 KB pieces for at most 300 ms, every piece
 * one core_sd_read() (open, seek, read, close under the card lock), so no file stays open between pieces and
 * the card writer gets in between any two; only the offset and the partial line are kept. A step that leaves
 * more to read wakes core_net again (NET_EVT_DAYS), so the next one follows the pass's other work instead of
 * waiting a second for it.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* core_net, once, after core_sd_start(): the locks and the list's buffers. */
void core_days_start(void);

/* core_net, every pass and when NET_EVT_DAYS wakes it: one step of a card read when one is under way, else
 * the list when it is due. */
void core_days_step(int64_t now_ms);

/* The console's `days load`: the last card read's figures and the list's make-up, one line. */
void core_days_describe(char *out, size_t size);

#ifdef __cplusplus
}
#endif
