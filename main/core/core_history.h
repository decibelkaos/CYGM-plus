/*
 * The device's glucose history: one history_ring_t in PSRAM, saved to the littlefs `storage`
 * partition at most every 30 minutes (and at esp_restart), loaded at boot. Any unreadable or
 * corrupt file is set aside and the history starts empty.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "cygm_model.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CORE_HISTORY_BASE      "/storage"
#define CORE_HISTORY_PATH      CORE_HISTORY_BASE "/history.bin"
#define CORE_HISTORY_FLUSH_MS  (30 * 60 * 1000)

esp_err_t core_history_init(void);

bool   core_history_add(time_t t, int mgdl);      /* live reading */
bool   core_history_insert(time_t t, int mgdl);   /* provider backfill */
time_t core_history_newest_time(void);
uint32_t core_history_count(void);

/* The contract's copy: readings in the window ending at `now`, gap points where readings are
 * more than 15 min apart, newest `max` kept. Waits at most 50 ms for the ring. */
size_t core_history_copy(cygm_point_t *out, size_t max, uint32_t window_s, time_t now);

/* Newest n readings, oldest first. */
int core_history_recent(cygm_point_t *out, int n);

/* Save if there are unsaved readings and the last save is 30 min old (or `force`). */
void core_history_maybe_flush(bool force);

/* Drop every reading and delete the saved file (and the set-aside .bad copy): a sign-in to another
 * account, a sign-out and a reset must not leave the previous person's readings behind. */
void core_history_clear(void);

/* ---- W15 past days (core_days.c) ---- */

/* The oldest reading's time; 0 when the ring is empty or stayed busy for 50 ms. */
time_t core_history_oldest_time(void);

/* hr_copy_range() under the ring lock: readings with from <= t < to, oldest first, no gap points, thinned
 * to max. false (and *n 0) when the ring stayed busy for wait_ms. */
bool core_history_copy_range(cygm_point_t *out, size_t max, time_t from, time_t to, uint32_t wait_ms, size_t *n);

/* hr_days_present() under one hold of the ring lock: binary searches, never a scan. false when the ring
 * stayed busy for 1 s. */
bool core_history_days_present(const time_t *bounds, size_t n, uint8_t *present);

#ifdef __cplusplus
}
#endif
