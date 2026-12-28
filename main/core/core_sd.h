/*
 * The memory card service, the core's side (the UI's is cygm_sd.h): the mount, the day files, the status
 * cache and CYGM_FAULT_SD. Real build only. The rules (file format, buffer policy, back-off, states) are
 * sd_rules.h.
 *
 * Card I/O happens on core_net and nowhere else, but for the console's reads: core_sd_read_tail() (`sd tail`),
 * core_sd_list() and core_sd_read() (`sd ls` and `sd cat`, W13). While a format runs those answer at once
 * that the card is suspended (or being formatted), never waiting for the lock the format holds.
 * Every file operation, the mount and the unmount take the card lock. Nothing here registers a shutdown
 * handler: those run on whatever task called esp_restart(), and the restart and power-off callbacks run
 * on the esp_timer task (3,584 B), too small for FATFS and the SDMMC driver. They call
 * core_sd_flush_wait() instead, which hands the flush to core_net.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "live_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

/* core_net, once, after core_history_init() and before the Wi-Fi comes up: GPIO10 (DAT3) held up, the
 * card lock, the PSRAM buffer, then the boot probe (one mount attempt). */
void core_sd_start(void);

/* core_net, at the end of store_reading(): one row into the buffer, or counted lost. Never touches the
 * card. The battery, the heap and the uptime are read here; the rest comes from the reading. */
void core_sd_log_reading(int mgdl, int trend, time_t reading_t, int provider, int age_min, int rssi, int tier);

/* core_net, every pass after the history flush, and when NET_EVT_SD wakes it: the setting, an asked-for format
 * (cygm_sd_format(); it blocks core_net for its length), a probe when one is due or asked for, a flush when one
 * is due or asked for, a pass of the SD_KEEP_DAYS rule when one is due or asked for, the status and the fault. */
void core_sd_step(int64_t now_ms);

/* Any task: flush the buffer now. Off core_net it posts the request (NET_EVT_SD) and waits up to
 * timeout_ms for core_net to serve it; on core_net it flushes directly. Returns either way; true when
 * the flush ran (the buffer may have been empty). A timeout loses at most the buffered rows. */
bool core_sd_flush_wait(uint32_t timeout_ms);

/* The console's `sd probe`: as core_sd_flush_wait(), with a probe first when no card is mounted (the
 * drivers' own log lines left on, so a refused card says why). */
bool core_sd_probe_wait(uint32_t timeout_ms);

/* The console's `sd prune`: as core_sd_flush_wait(), then one pass of the SD_KEEP_DAYS rule now, whenever the
 * last one ran. While a format runs, these three answer false at once. */
bool core_sd_prune_wait(uint32_t timeout_ms);

/* Day files the SD_KEEP_DAYS rule has deleted since boot. */
uint32_t core_sd_pruned(void);

/* The console's `sd status` second line: the mount's internals and the service's own state. */
void core_sd_describe(char *out, size_t size);

/* The console's `sd tail`, on the calling task: the last `cap` bytes or fewer of today's day file into
 * buf, under the card lock. *len the bytes read, *from_start whether they begin at the file's start, name
 * the file's name (13 bytes). false with a reason in `why` (a fixed text) when there is nothing to read. */
bool core_sd_read_tail(char *buf, size_t cap, size_t *len, bool *from_start, char name[13], const char **why);

/* ---- W13 LIVE: the website's `sd ls` and `sd cat` (console_live.c), on the calling task ---- */

/* The day files in the card root (sd_day_name_ok()), names upper-cased, in directory order, at most `max`, in
 * one pass under the card lock. LIVE_OK with *count stored, or no-card, suspended or open-failed. */
live_err_t core_sd_list(live_entry_t *out, size_t max, size_t *count);

/* Up to len bytes of the day file `name` (checked and upper-cased, live_cat_parse()) from `offset` into buf:
 * opened, read and closed under the card lock, so core_net's writer gets in between two calls. *got the bytes
 * read (fewer than len only at the file's end, 0 at or past it), *size the whole file's size at this open.
 * LIVE_OK, or no-card, suspended, not-found, open-failed or read-failed (bad-name for a name that is not a
 * day file's). */
live_err_t core_sd_read(const char *name, uint32_t offset, void *buf, size_t len, size_t *got, uint32_t *size);

/* `name` is today's day file (false while the clock is not set). */
bool core_sd_is_today(const char *name);

#ifdef __cplusplus
}
#endif
