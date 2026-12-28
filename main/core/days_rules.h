/*
 * Past days (W15): the rules behind cygm_days.h, pure (no IDF, no LVGL) and host-tested in
 * tests/host/test_days_rules.c. The service that applies them is core_days.c (real build) or
 * model/days_fake.c (synthetic build); the history page uses the date words.
 *
 *  - A day is an integer YYYYMMDD from 2000-01-01 to 2099-12-31 (the card's file names carry two digits
 *    of the year).
 *  - Its start is the UTC instant whose local time is 00:00:00 of that date and its end the start of the
 *    next date, so a day is 23 or 25 hours long on a clock change. Where midnight itself is skipped, the
 *    day starts at the change. The offset comes from a function (tz_utc_offset_s() on the unit), so the
 *    tests drive a clock change with a fixed one.
 *  - The source: the ring when it reaches back to the day's start, or the day is today, or no card is
 *    mounted; otherwise the card (which falls back to the ring when the file is missing).
 *  - A day file's row: "YYYY-MM-DD HH:MM:SS,<mgdl>,<trend words>,<epoch>,..." (sd_rules.h). The epoch,
 *    when there is one, is the reading's time; a row of the 2.8-inch unit's three-column form has none,
 *    and its first column is read as local time. Only rows inside the day with 20..600 mg/dL count.
 *  - At most DAYS_MAX_POINTS readings are kept. A file with more keeps every second one (every fourth
 *    past twice that, and so on), so the day stays spread over its hours instead of losing its morning.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "cygm_model.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DAYS_MAX_POINTS 1600   /* 25 h at one reading a minute (1,500) and a margin; 25.6 KB of points */
#define DAYS_LIST_MAX   366
#define DAYS_LINE_MAX   256    /* above the longest row a day file holds (SD_ROW_MAX, 224) */
#define DAYS_NAME_SIZE  12     /* "G261108.CSV" and its NUL */
#define DAYS_MIN_MGDL   20
#define DAYS_MAX_MGDL   600
#define DAYS_WORDS_MAX  20     /* "Wed 30 Sep 2025", "Yesterday" and their NUL */

/* Local time minus UTC at t, in seconds. */
typedef int (*days_offset_fn)(time_t t);

/* ---------------- dates ---------------- */

bool    days_valid(int32_t ymd);
int32_t days_make(int y, int m, int d);                 /* YYYYMMDD, 0 when that is not a valid date */
void    days_split(int32_t ymd, int *y, int *m, int *d);
long    days_number(int32_t ymd);                       /* days since 1970-01-01 (proleptic Gregorian) */
int32_t days_from_number(long n);                       /* 0 outside 2000-2099 */
int32_t days_add(int32_t ymd, int n);                   /* n days later (earlier when negative); 0 outside */
int     days_weekday(int32_t ymd);                      /* 0 Sunday .. 6 Saturday */

/* "G261108.CSV" for 20261108 into out (DAYS_NAME_SIZE bytes); false for a date that is not valid. */
bool    days_file_name(int32_t ymd, char *out);
/* The date a day file's name stands for: G, six digits, ".CSV" (any case), 20YY; 0 for any other name or a
 * date that is not real. */
int32_t days_from_file_name(const char *name);

/* "Today", "Yesterday", "Sun 8 Nov", or "Sun 8 Nov 2025" when the year is not today's year. */
void    days_words(int32_t ymd, int32_t today, char *out, size_t n);

/* ---------------- local days ---------------- */

/* The local date's midnight counted as if it were UTC: days_number(ymd) x 86400. */
int64_t days_local_midnight(int32_t ymd);
/* The first UTC instant whose local time is `local` or later (local counted as if it were UTC). Exact
 * outside a change; inside a skipped hour it is the change itself; in a repeated hour the earlier one. */
time_t  days_local_to_utc(int64_t local, days_offset_fn off);
/* The day's start and end (the next date's start). */
void    days_bounds(int32_t ymd, days_offset_fn off, time_t *start, time_t *end);
/* The local date at t. */
int32_t days_of(time_t t, days_offset_fn off);

/* ---------------- the source ---------------- */

typedef enum { DAYS_FROM_MEMORY = 0, DAYS_FROM_CARD } days_from_t;

/* Memory when the day is today, when the ring's oldest reading (0: the ring is empty) is at or before the
 * day's start, or when no card is mounted; the card otherwise. */
days_from_t days_source(time_t start, bool today, time_t ring_oldest, bool card_mounted);

/* ---------------- the list ---------------- */

/* The dates in `ring` (nr) and `card` (nc), in any order, merged newest first without repeats, keeping only
 * real dates no later than `today`, at most max of them (the newest). Both inputs are sorted in place.
 * Returns the count written to out. */
size_t  days_list_merge(int32_t *ring, size_t nr, int32_t *card, size_t nc, int32_t today, int32_t *out,
                        size_t max);

/* ---------------- a day file ---------------- */

typedef enum {
    DAYS_ROW_OK = 0,
    DAYS_ROW_HEADER,      /* "time,mgdl,..." */
    DAYS_ROW_SHORT,       /* fewer than three columns */
    DAYS_ROW_BAD,         /* a column that does not read as what it should be */
    DAYS_ROW_RANGE,       /* mg/dL outside 20..600 */
    DAYS_ROW_OUTSIDE,     /* a reading outside the day */
} days_row_t;

/* One line without its LF (a CR before it is ignored): the reading's time and mg/dL when DAYS_ROW_OK. */
days_row_t days_parse_row(const char *line, size_t len, time_t start, time_t end, days_offset_fn off,
                          time_t *t, int *mgdl);

/* Readings collected into a caller's buffer of cap points, thinned as the header says. */
typedef struct {
    cygm_point_t *pts;
    size_t   cap;
    size_t   n;
    uint32_t stride;      /* every stride-th candidate is kept: 1, 2, 4 ... */
    uint32_t seen;        /* candidates offered (a repeat of the last one's time is not a candidate) */
    time_t   last;        /* the last candidate's time */
} days_acc_t;

void   days_acc_init(days_acc_t *a, cygm_point_t *buf, size_t cap);
void   days_acc_add(days_acc_t *a, time_t t, int mgdl);
/* Sorted by time, one reading per epoch (the first kept). Returns the count. */
size_t days_acc_finish(days_acc_t *a);

/* A day file read in pieces: bytes in, whole lines parsed, a partial line kept for the next piece. */
typedef struct {
    days_acc_t     acc;
    time_t         start, end;
    days_offset_fn off;
    char           line[DAYS_LINE_MAX];
    size_t         len;
    bool           too_long;   /* the current line outgrew line[]: dropped up to its LF */
    uint32_t       rows;       /* lines that were rows (the header and empty lines are not) */
    uint32_t       rejected;   /* rows not kept: short, bad, out of range, outside the day */
} days_parser_t;

void   days_parser_init(days_parser_t *p, cygm_point_t *buf, size_t cap, time_t start, time_t end,
                        days_offset_fn off);
void   days_parser_feed(days_parser_t *p, const char *buf, size_t n);
/* The last line when the file does not end in an LF, then days_acc_finish(). Returns the count. */
size_t days_parser_end(days_parser_t *p);

#ifdef __cplusplus
}
#endif
