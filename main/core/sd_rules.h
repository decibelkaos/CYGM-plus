/*
 * The memory card service's rules, pure (no IDF) and host-tested in tests/host/test_sd_rules.c: the day
 * file's name, the header and the row (the 2.8-inch unit's format, frozen: the cygm.me card viewer reads
 * it), the words in a row, the write buffer's policy, the probe back-off and the card's state machine.
 * The service that mounts the card and writes the files is core_sd.c.
 *
 * The file format. One file per local day in the card root, "GYYMMDD.CSV" (8.3), LF line ends, never a
 * CR. The header is written only when the file is new or empty. A row:
 *   time,mgdl,trend,epoch,provider,status,age_min,batt_pct,batt_v,charging,rssi,heap_free,uptime_s,alarm
 *   2026-11-08 14:03:27,104,Steady,1762610580,nightscout,ok,1,85,4.02,0,-61,51234,3605,
 * time is the device's local wall time when the row was made (no zone); epoch is the reading's UTC time;
 * the row goes into the file of its own local date. Nothing identifying is ever written: no network
 * name, address, device id, coordinates, place or account.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SD_MOUNT_POINT       "/sdcard"
#define SD_HEADER            "time,mgdl,trend,epoch,provider,status,age_min,batt_pct,batt_v," \
                             "charging,rssi,heap_free,uptime_s,alarm\n"
#define SD_ROW_MAX           224                     /* above the longest row the format can make */
#define SD_PATH_MAX          20                      /* "/sdcard/G261108.CSV" and its NUL */
#define SD_BUF_SIZE          2048                    /* the write buffer (PSRAM) */
#define SD_FLUSH_AFTER_MS    (60LL * 1000)           /* a buffered row waits at most this long */
#define SD_SUSPEND_AFTER     5                       /* failed flushes in a row */
#define SD_PROBE_FAST_MS     (30LL * 1000)           /* no card: this often ... */
#define SD_PROBE_FAST_FOR_MS (5LL * 60 * 1000)       /* ... for this long after the state began */
#define SD_PROBE_SLOW_MS     (5LL * 60 * 1000)       /* ... then this often */
#define SD_PROBE_SUSP_MS     (30LL * 1000)           /* suspended: the first probe, doubling ... */
#define SD_PROBE_SUSP_MAX_MS (10LL * 60 * 1000)      /* ... to this */
#define SD_FREE_EVERY_MS     (60LL * 1000)           /* free space is read at most this often */
#define SD_KEEP_DAYS         365                     /* day files kept on the card: the oldest go first */
#define SD_PRUNE_MAX         16                      /* day files deleted in one pass at most */
#define SD_PRUNE_EVERY_MS    (60LL * 60 * 1000)      /* a pass at most this often */

/* The words. Numbered as the core numbers them; core_sd.c asserts that the numbering matches. */
enum { SD_PROV_DEXCOM = 0, SD_PROV_LIBRE, SD_PROV_NIGHTSCOUT };   /* cgm_provider_t */
enum {                                                             /* dexcom_trend_t */
    SD_TREND_NONE = 0, SD_TREND_DOUBLE_UP, SD_TREND_SINGLE_UP, SD_TREND_FORTY_FIVE_UP, SD_TREND_FLAT,
    SD_TREND_FORTY_FIVE_DOWN, SD_TREND_SINGLE_DOWN, SD_TREND_DOUBLE_DOWN, SD_TREND_NOT_COMPUTABLE,
    SD_TREND_RATE_OUT_OF_RANGE,
};
enum {                                                             /* ae_tier_t */
    SD_TIER_NONE = 0, SD_TIER_HIGH_ALARM, SD_TIER_HIGH_WARNING, SD_TIER_LOW_WARNING, SD_TIER_LOW_ALARM,
};

/* "Rising quickly" ... "Out of range"; "None" for none and for a value past the table. */
const char *sd_trend_word(int trend);
/* "dexcom", "libre", "nightscout"; "dexcom" past the table, as the 2.8-inch unit writes. */
const char *sd_provider_word(int provider);
/* "high-alarm" (urgent high), "high-warning" (high), "low-warning" (low), "low-alarm" (urgent low); ""
 * for no tier: a predicted low, a data gap or a rate alert is not a tier. */
const char *sd_alarm_word(int tier);

/* One row's values. Only stored readings are logged, so the status column is always "ok". */
typedef struct {
    int year, mon, mday, hour, min, sec;   /* local wall time when the row is made: 2026, 1-12, 1-31 */
    int mgdl;
    int trend;               /* SD_TREND_* */
    long long epoch;         /* the reading's UTC time */
    int provider;            /* SD_PROV_* */
    int age_min;             /* minutes old; -1 unknown */
    int batt_pct;            /* -1 unknown: written as 0 (the viewer reads -1 as a value) */
    int batt_mv;             /* the cell, in mV, written as volts with two decimals */
    bool charging;
    int rssi;                /* dBm; 0 with no link */
    uint32_t heap_free;      /* internal free bytes */
    uint32_t uptime_s;
    int tier;                /* SD_TIER_* */
} sd_row_t;

/* The row, LF-terminated, into out. Returns its length, or 0 when out is too small (nothing usable is
 * written then). Values past a column's range are clamped, so no input makes a longer row. */
size_t sd_row_format(const sd_row_t *r, char *out, size_t n);

/* A local date as one number, YYYYMMDD; 0 for a date before 2000 or past 2099 (no file is named then). */
uint32_t sd_day(int year, int mon, int mday);

/* "/sdcard/GYYMMDD.CSV" for a day from sd_day(). false for day 0 or a buffer under SD_PATH_MAX. */
bool sd_day_path(uint32_t day, char *out, size_t n);

/* A name in the card root that is a day file: G, six digits, ".CSV", any case. */
bool sd_day_name_ok(const char *name);

/* ---------------- the write buffer ---------------- */

/* Its bookkeeping; the bytes live in core_sd.c. All rows in the buffer are of one day. */
typedef struct {
    size_t   len;            /* bytes buffered */
    uint16_t rows;
    uint32_t day;            /* sd_day() of the buffered rows; 0 when empty */
    int64_t  first_ms;       /* when the oldest buffered row came */
} sd_buf_t;

typedef enum {
    SD_ADD_APPEND = 0,       /* append the row now */
    SD_ADD_FLUSH_FIRST,      /* a row of another day: hold it, flush the buffer, then append it */
    SD_ADD_SKIP,             /* logging is off or no card is mounted: not saved and not counted */
    SD_ADD_LOST_CLOCK,       /* the clock is not set: no date to file it under; counted lost */
    SD_ADD_LOST_ROOM,        /* no room (a row is already held, or the buffer is full); counted lost */
} sd_add_t;

/* What to do with a new row of `row_len` bytes for `day`. `card_ok`: the state is MOUNTED. `held`: a row
 * already waits for a flush. A row_len of 0 (it did not format) counts as no room. */
sd_add_t sd_add_decide(bool logging, bool card_ok, bool clock_set, const sd_buf_t *b, bool held, uint32_t day,
                       size_t row_len);

/* Account for a row appended at now_ms. */
void sd_buf_appended(sd_buf_t *b, uint32_t day, size_t row_len, int64_t now_ms);

/* Empty the bookkeeping (after a flush that wrote everything, or a drop). */
void sd_buf_clear(sd_buf_t *b);

/* A flush is due when rows are buffered and SD_FLUSH_AFTER_MS has passed since the first of them, or the
 * buffer is over half full, or a row is held for a new day, or a flush is forced. */
bool sd_flush_due(const sd_buf_t *b, int64_t now_ms, bool held, bool forced);

/* ---------------- the card's state and the probe ---------------- */

typedef enum {
    SD_MOUNT_OK = 0,         /* mounted */
    SD_MOUNT_NO_FS,          /* a card answers; no FAT file system this unit reads (ESP_FAIL) */
    SD_MOUNT_BAD_CARD,       /* a card answers but will not start up (any other error) */
    SD_MOUNT_NO_CARD,        /* nothing answers (ESP_ERR_TIMEOUT) */
    SD_MOUNT_NO_MEM,         /* no memory for the attempt: says nothing about the card */
} sd_mount_t;

typedef struct {
    uint8_t  state;          /* cygm_sd_state_t */
    uint8_t  fails;          /* failed flushes in a row */
    uint8_t  susp_probes;    /* probes made while suspended since the last good flush */
    int64_t  since_ms;       /* when the state began */
    int64_t  next_probe_ms;  /* when the next probe is due; unused while MOUNTED */
} sd_machine_t;

/* NONE at now_ms with a probe due at once. */
void sd_machine_init(sd_machine_t *m, int64_t now_ms);

/* The legal state changes. From NONE, NEEDS_FORMAT, UNUSABLE: to each other and to MOUNTED (a probe);
 * NEEDS_FORMAT also to FORMATTING. From MOUNTED: to SUSPENDED (five failed flushes) and FORMATTING. From
 * SUSPENDED: to MOUNTED (the resume), and to NEEDS_FORMAT or UNUSABLE (another card answers); a probe that
 * finds nothing leaves it SUSPENDED. From FORMATTING: to MOUNTED, NONE, NEEDS_FORMAT or UNUSABLE (the
 * mount after the format). A state may always "change" to itself. */
bool sd_move_ok(uint8_t from, uint8_t to);

/* How long after a probe the next one is due: NONE, NEEDS_FORMAT, UNUSABLE every SD_PROBE_FAST_MS for
 * the first SD_PROBE_FAST_FOR_MS of the state (`in_state_ms`), then every SD_PROBE_SLOW_MS; SUSPENDED
 * SD_PROBE_SUSP_MS doubled `susp_probes` times, at most SD_PROBE_SUSP_MAX_MS; MOUNTED 0 (no probe). */
int64_t sd_probe_delay_ms(uint8_t state, int64_t in_state_ms, uint32_t susp_probes);

/* A probe is due: not MOUNTED or FORMATTING, and next_probe_ms reached. */
bool sd_probe_due(const sd_machine_t *m, int64_t now_ms);

/* A probe ended with `r` at now_ms: the new state, with the next probe scheduled. NO_MEM changes no state.
 * A probe while SUSPENDED that finds no card counts one more suspended probe. */
uint8_t sd_after_probe(sd_machine_t *m, sd_mount_t r, int64_t now_ms);

/* A probe skipped (the memory gate): the next one a normal interval later; nothing else changes. */
void sd_probe_skipped(sd_machine_t *m, int64_t now_ms);

/* A flush ended at now_ms. ok: the run of failures ends and the suspended back-off starts again from
 * SD_PROBE_SUSP_MS. Not ok: one more failure; the SD_SUSPEND_AFTER-th in a row makes the state SUSPENDED
 * (the caller unmounts and drops the buffer) with its first probe SD_PROBE_SUSP_MS doubled susp_probes
 * times later. Returns the state. */
uint8_t sd_after_flush(sd_machine_t *m, bool ok, int64_t now_ms);

/* ---------------- the format (cygm_sd_format()) ---------------- */

/* A format may be asked for: the published state is MOUNTED or NEEDS_FORMAT, and no format is already
 * asked for or running (`pending`). */
bool sd_format_ok(uint8_t state, bool pending);

/* core_net takes an asked-for format: FORMATTING from MOUNTED or NEEDS_FORMAT, true. From any other state
 * (the card changed since it was asked for) nothing changes, false: the format ends FAILED untried. */
bool sd_format_begin(sd_machine_t *m, int64_t now_ms);

/* The format is over and the card was mounted once more with the normal settings, with result r: OK is
 * MOUNTED, NO_FS NEEDS_FORMAT, BAD_CARD UNUSABLE, NO_CARD and NO_MEM NONE (a later probe looks again);
 * the failure count and the suspended back-off start afresh and the next probe is scheduled as for the
 * new state. Only while FORMATTING; returns the state. */
uint8_t sd_after_format(sd_machine_t *m, sd_mount_t r, int64_t now_ms);

/* ---------------- keeping SD_KEEP_DAYS day files ---------------- */

/* The day a day file's name stands for, as sd_day() numbers it: "G261108.CSV" is 20261108 (YY is 2000+YY,
 * so names sort by date). 0 for a name that is not a day file. The six digits are not checked as a date. */
uint32_t sd_name_day(const char *name);

/* One pass's pick, fed the card root's names one by one in directory order (any order): the day files are
 * counted, and the SD_PRUNE_MAX oldest of them that may go are kept in ascending order. A name that is not
 * a day file is never counted or chosen (it is the user's), nor is a day in keep[] (today, and the day of
 * the rows waiting in the buffer: a wrong clock can date them older than every file on the card). */
typedef struct {
    uint32_t total;                   /* day files seen */
    uint32_t keep[2];                 /* days never chosen; 0 is none */
    uint8_t  n;                       /* entries in oldest[] */
    uint32_t oldest[SD_PRUNE_MAX];    /* sd_name_day() numbers, ascending */
} sd_prune_t;

void sd_prune_begin(sd_prune_t *p, uint32_t keep_a, uint32_t keep_b);
void sd_prune_offer(sd_prune_t *p, const char *name);

/* How many of oldest[] to delete, oldest first, so that at most keep_days day files remain: what is over
 * keep_days, at most n (so at most SD_PRUNE_MAX; the rest wait for the next pass). */
size_t sd_prune_count(const sd_prune_t *p, uint32_t keep_days);

/* When a pass runs: one is asked for after every mount and after the first flush of a new day file, and
 * one runs at most once in SD_PRUNE_EVERY_MS (the first one at once). A pass that leaves more than
 * SD_KEEP_DAYS asks for the next. */
typedef struct {
    bool    asked;
    bool    ran;                      /* a pass has run since boot */
    int64_t last_ms;                  /* when the last pass ran */
} sd_prune_sched_t;

void sd_prune_ask(sd_prune_sched_t *s);
bool sd_prune_due(const sd_prune_sched_t *s, int64_t now_ms);
/* A pass ran at now_ms; `more`: it left more than SD_KEEP_DAYS day files. */
void sd_prune_ran(sd_prune_sched_t *s, int64_t now_ms, bool more);

/* ---------------- the console ---------------- */

/* A console line that is the `sd` command: "sd" alone or "sd " and more. Never `sdfake ...` (the fake
 * build's, console_ops.c) or any other word that only starts with "sd". */
bool sd_console_line(const char *line);

/* "none", "mounted", "needs_format", "unusable", "suspended", "formatting"; "?" past the table. */
const char *sd_state_name(uint8_t state);

/* "none", "ok", "failed" (cygm_sd_format_result_t); "?" past the table. */
const char *sd_format_result_name(uint8_t result);

/* Where the last `lines` whole lines of buf start. A final LF ends the last line. `from_start`: buf
 * begins at the start of the file; otherwise its first line is partial and is never returned. Returns
 * len when there is no whole line. */
size_t sd_tail_start(const char *buf, size_t len, int lines, bool from_start);

#ifdef __cplusplus
}
#endif
