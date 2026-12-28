/*
 * The battery-only log: readings saved to NVS while the unit runs from its cell, so a battery run, up
 * to a full discharge, can be read back after USB returns. On this board pulling USB and plugging it
 * back both power the chip off and on (owner, 2.0.13: boot_reason=poweron both times), which wipes the
 * RTC history, so the console never sees a battery run any other way.
 *
 * Pure logic; core_battery.c loads and stores the blob (NVS namespace "cygm", key "bat_log", erased by
 * a settings reset or a full reset like the other keys there) and the host tests run this file as is.
 *
 * When a reading is saved (bat_log_due): only with no PC on USB and after the boot's settle; the first
 * at BAT_LOG_FIRST_S or later; then whichever comes first of BAT_LOG_EVERY_S since the last save and a
 * move of BAT_LOG_STEP_MV in the saved V_bat; once a saved or offered V_bat is at or under
 * BAT_LOG_LOW_MV, the end of the discharge, BAT_LOG_LOW_EVERY_S or BAT_LOG_LOW_STEP_MV instead; at
 * most BAT_LOG_PER_BOOT saves a boot, enough to reach the end of a 6 h run.
 *
 * The blob holds BAT_LOG_N records, oldest first. When it is full, a save drops older boots' records
 * first, oldest first; once only the current boot's are left, it keeps that boot's first record
 * (pinned: t=60 s and the start voltage) and its newest, and drops the record whose two neighbours are
 * closest in time (a tie drops the older). A run that wraps is thinned evenly: its records stay spread
 * from the start to the end.
 *
 * Wear: each save rewrites the one blob, so a battery session costs at most BAT_LOG_PER_BOOT writes
 * (120), and nothing is written while USB is in. NVS spreads its writes over the partition's pages;
 * a bench run's hundred-odd writes are negligible.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BAT_LOG_N            48     /* records kept (2026-11-07: a full discharge run) */
#define BAT_LOG_PER_BOOT     120    /* saves a boot at most (a bench run's wear is fine) */
#define BAT_LOG_FIRST_S      60     /* the first save of a boot, seconds since boot or later */
#define BAT_LOG_EVERY_S      600    /* a save at least this often while on battery ... */
#define BAT_LOG_STEP_MV      20     /* ... and sooner when the saved V_bat moved this much */
#define BAT_LOG_LOW_MV       3500   /* at or under this V_bat, the end of the discharge: ... */
#define BAT_LOG_LOW_EVERY_S  120    /* ... a save at least this often ... */
#define BAT_LOG_LOW_STEP_MV  10     /* ... and sooner on this move */
#define BAT_LOG_VERSION      3      /* the blob's layout; another value or size: the blob starts again */

/* 12 B; the blob's layout, so change BAT_LOG_VERSION with it. */
typedef struct {
    uint32_t t_s;        /* seconds since that boot */
    uint16_t boot;       /* the log's boot number: boots that saved at least one record */
    uint16_t vbat_mv;    /* smoothed V_bat (the reading's own when nothing is smoothed yet) */
    uint16_t pin_mv;
    int8_t   pct;        /* -1 with the USB symbol */
    uint8_t  kind;       /* bat_kind_t */
} bat_log_rec_t;

typedef struct {
    uint16_t version;    /* BAT_LOG_VERSION */
    uint16_t boot;       /* the newest boot number given out */
    uint16_t n;          /* records kept, rec[0] the oldest */
    uint16_t reserved;
    bat_log_rec_t rec[BAT_LOG_N];
} bat_log_t;

/* This boot's saves (RAM only). */
typedef struct {
    int      saved;      /* records saved this boot */
    uint16_t boot;       /* this boot's number, given at its first save */
    bool     low;        /* a save at or under BAT_LOG_LOW_MV has been made: the end-of-discharge pace */
    uint32_t last_t_s;
    int      last_vbat_mv;
} bat_log_session_t;

/* One boot's records in the log, for the run summary. */
typedef struct {
    uint16_t boot;
    int      points;
    uint32_t first_t_s, last_t_s;
    int      first_vbat_mv, last_vbat_mv;
    int      first_pct, last_pct;
} bat_log_run_t;

/* Whether a stored blob of `size` bytes is a log of this layout (otherwise the caller clears it). */
bool bat_log_valid(const bat_log_t *log, int size);
void bat_log_clear(bat_log_t *log);
void bat_log_session_init(bat_log_session_t *s);

/* Whether this reading is saved: off USB, past the settle, within the boot's cap, and by the timing
 * and steps above. */
bool bat_log_due(const bat_log_session_t *s, uint32_t t_s, bool usb, bool settling, int vbat_mv);

/* Save rec (its boot field is filled in) as the newest record and note it in the session. */
void bat_log_append(bat_log_t *log, bat_log_session_t *s, bat_log_rec_t rec);

/* How many records are kept, and the i-th of them, oldest first. */
int bat_log_size(const bat_log_t *log);
bat_log_rec_t bat_log_get(const bat_log_t *log, int i);

/* The run of records from the i-th (oldest first) that share its boot number; returns the index after
 * it, so calling it from 0 with each returned index visits every boot once. */
int bat_log_run(const bat_log_t *log, int i, bat_log_run_t *run);

#ifdef __cplusplus
}
#endif
