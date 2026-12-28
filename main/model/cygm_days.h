/*
 * Past days (W15): one local calendar day of readings at a time, for the history page.
 *
 * Rules, all of them load-bearing:
 *  - Pure C data. No LVGL, no FreeRTOS handles. The UI asks for a day, polls cygm_day_status() on its
 *    timer and copies the readings when the day is READY; it never opens a file itself.
 *  - A day is the local calendar day of the unit's time zone as it is now, 00:00:00 up to but not
 *    including the next 00:00:00, named by an integer YYYYMMDD (20261109).
 *  - Where a day comes from: the history ring in memory when the ring reaches back past the start of
 *    that day; otherwise the day file on the memory card ("GYYMMDD.CSV", cygm_sd.h), read by the core
 *    on its own task; otherwise whatever part of the day the ring still holds. The card keeps up to
 *    365 day files, so a year can be browsed with a card fitted and about two weeks without one.
 *  - One day is loaded at a time. Asking for another replaces it.
 *  - This file is a contract, changed only on purpose; two tracks build against it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_model.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CYGM_DAY_IDLE = 0,     /* nothing asked for yet */
    CYGM_DAY_LOADING,      /* the core is fetching the day (a card read takes up to a few seconds) */
    CYGM_DAY_READY,        /* loaded: count readings, copy them with cygm_day_copy() */
    CYGM_DAY_EMPTY,        /* that day holds no readings anywhere */
    CYGM_DAY_FAILED,       /* the card could not be read (removed, damaged file) */
} cygm_day_state_t;

typedef enum { CYGM_DAY_SRC_NONE = 0, CYGM_DAY_SRC_MEMORY, CYGM_DAY_SRC_CARD } cygm_day_source_t;

typedef struct {
    uint32_t seq;          /* increases on every visible change */
    uint8_t  state;        /* cygm_day_state_t */
    uint8_t  source;       /* cygm_day_source_t, valid in READY */
    int32_t  day;          /* the day asked for, YYYYMMDD; 0 in IDLE */
    uint16_t count;        /* readings loaded, valid in READY */
    time_t   start;        /* UTC epoch of that local day's 00:00:00, valid from LOADING on */
    time_t   end;          /* UTC epoch of the next local 00:00:00 (23 or 25 hours later on a clock change) */
} cygm_day_status_t;

/* Ask for a day. Returns at once: true if accepted (state LOADING, or READY straight away when the
 * ring holds it), false for a day that is not a real date or lies in the future. */
bool     cygm_day_request(int32_t yyyymmdd);
bool     cygm_day_status(cygm_day_status_t *out);   /* a copy of the cache; <= 2 ms; false on lock miss */
uint32_t cygm_day_seq(void);                        /* lock-free */

/* The loaded day's readings, oldest first, no gap points; at most max. 0 unless READY. */
size_t   cygm_day_copy(cygm_point_t *out, size_t max);

/* The days that hold readings, newest first, as YYYYMMDD: the days the ring covers and the day files
 * on the card, merged, today included when it has a reading. At most max (ask for 366). The list is
 * rebuilt by the core when the card is mounted, after a format, and when the date changes; the UI
 * may call this as often as it likes. */
size_t   cygm_day_list(int32_t *out, size_t max);

#ifdef __cplusplus
}
#endif
