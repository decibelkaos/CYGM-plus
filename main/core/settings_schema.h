/*
 * The settings service's pure core (spec D.1): the row table, validation, the alarm-blob mapping,
 * the staging queue, the apply sequence and the export serializer. No FreeRTOS, no NVS, no
 * ESP-IDF header, so the real service (settings.c), the fake (settings_fake.c) and the host tests
 * build the same code.
 *
 * Every row lives in ss_values_t.i[] (strings in .s[]), indexed by its position in ss_rows[]. Alarm
 * rows also live in the two blobs the engine takes; ss_put_i() keeps both in step and ss_decode()
 * refills i[] from blobs loaded from NVS, so a row always reads what the engine runs on.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "alarm_types.h"
#include "cygm_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- the row table ---------------- */

/* How the real core stores a row (settings_store.c). The fake keeps everything in RAM. */
enum {
    SS_U8,          /* u8 key: bools 0/1, enums the index, ints the value */
    SS_STR,         /* string key */
    SS_TIME,        /* u8 or string key of the set timezone, dst_enabled, format_24hr (written together) */
    SS_WX_MIN,      /* weather_int holds minutes; the row holds the index into 15/30/60 */
    SS_TIER,        /* a field of one cgm_alarms_t tier: a = SS_T_*, b = SS_F_* */
    SS_EXT,         /* a byte of cygm_alarm_ext_t: a = offset */
    SS_EXT_NOT,     /* a 0/1 byte of cygm_alarm_ext_t stored inverted: a = offset */
    SS_MASK,        /* a bit of cygm_alarm_ext_t.persistent_mask: a = the bit */
    SS_QUIET,       /* minutes of day over an hour byte and the minute byte after it: a = offset of the hour */
    SS_URGENT_LOW,  /* the one urgent-low control (G4): ss_urgent_low_put() */
};
enum { SS_T_URGENT_HIGH, SS_T_HIGH, SS_T_LOW, SS_T_URGENT_LOW };   /* high_alarm, high_warning, low_warning, low_alarm */
enum { SS_F_ON, SS_F_MGDL, SS_F_SOUND, SS_F_TONE, SS_F_VOLUME, SS_F_FLASH };

typedef struct {
    cygm_setting_id_t   id;
    cygm_setting_desc_t d;          /* what cygm_setting_desc() returns */
    uint8_t             store;      /* SS_* above */
    uint8_t             a, b;
    int32_t             nz_min;     /* > 0: the row is 0 or nz_min..max (alarm.gap.night_audible_min) */
    const char         *key;        /* NVS key of SS_U8, SS_STR, SS_TIME and SS_WX_MIN rows */
} ss_row_t;

/* Columns of a row file line:
 *   SS_ROW(id, export name, type, flags, min, max, default, step, max_len, storage)
 * storage is one of the macros below; each expands to the store, a, b, nz_min and key fields. */
#define SS_KEY(k)                SS_U8, 0, 0, 0, k
#define SS_KEYSTR(k)             SS_STR, 0, 0, 0, k
#define SS_TIMEKEY(k)            SS_TIME, 0, 0, 0, k
#define SS_WXMIN(k)              SS_WX_MIN, 0, 0, 0, k
#define SS_TIERF(tier, field)    SS_TIER, tier, field, 0, NULL
#define SS_EXTB(f)               SS_EXT, offsetof(cygm_alarm_ext_t, f), 0, 0, NULL
#define SS_EXTB_OR0(f, nz)       SS_EXT, offsetof(cygm_alarm_ext_t, f), 0, nz, NULL
#define SS_EXTNOT(f)             SS_EXT_NOT, offsetof(cygm_alarm_ext_t, f), 0, 0, NULL
#define SS_MASKB(bit)            SS_MASK, bit, 0, 0, NULL
#define SS_QUIETM(hour_field)    SS_QUIET, offsetof(cygm_alarm_ext_t, hour_field), 0, 0, NULL
#define SS_URGENTLOW             SS_URGENT_LOW, 0, 0, 0, NULL

#define SF_EXP  CYGM_SF_EXPORT
#define SF_LOCK CYGM_SF_LOCKABLE
#define SF_RO   CYGM_SF_READONLY
#define SF_GLU  CYGM_SF_GLUCOSE
#define SF_MIN  CYGM_SF_MINUTES
#define SF_SAFE CYGM_SF_SAFETY

enum {
    SS_ROWS = 0
#define SS_ROW(...) + 1
#include "settings_rows.h"
#undef SS_ROW
};

enum {
    SS_STR_ROWS = 0
#define SS_ROW(id, name, type, ...) + ((type) == CYGM_ST_STR)
#include "settings_rows.h"
#undef SS_ROW
};

#define SS_STR_CAP 64   /* the longest string row (63) plus the NUL */

extern const ss_row_t ss_rows[SS_ROWS];

int ss_index(cygm_setting_id_t id);          /* the row's position in ss_rows[], -1 if unknown */
int ss_index_by_name(const char *name);      /* by export name, -1 if unknown */

/* Synchronous validation (D.1 "Validation"): id, type, range, step, read-only and lock state.
 * A wrong type answers CYGM_SET_BAD_ID. Strings: length up to max_len, no control characters. */
cygm_set_err_t ss_check_i(int idx, int32_t v, bool locked);
cygm_set_err_t ss_check_s(int idx, const char *v, bool locked);

/* ---------------- values ---------------- */

typedef struct {
    int32_t          i[SS_ROWS];                  /* every non-string row, by row index */
    char             s[SS_STR_ROWS][SS_STR_CAP];  /* string rows, in table order */
    cgm_alarms_t     alarms;                      /* the blobs the alarm rows live in, complete */
    cygm_alarm_ext_t ext;
} ss_values_t;

/* Every row at its descriptor default, the alarm rows encoded into zeroed blobs. The real core
 * loads from NVS instead; the fake and the tests start here. */
void ss_defaults(ss_values_t *v);

const char *ss_get_s(const ss_values_t *v, int idx);
/* Store a validated value. An alarm row is written into its blob as well. */
void ss_put_i(ss_values_t *v, int idx, int32_t x);
void ss_put_s(ss_values_t *v, int idx, const char *s);
/* Refill every alarm row of i[] from v->alarms and v->ext, after the blobs were loaded. */
void ss_decode(ss_values_t *v);

/* G4: the one urgent-low value writes the floor and the Low Alarm threshold together and keeps
 * that tier on; reading it gives the threshold the engine applies (ae_urgent_low_threshold()). The
 * floor holds at most 90 (its validated range); a higher value lives in the threshold. Two separate
 * controls would change only these two functions. */
void ss_urgent_low_put(cgm_alarms_t *a, cygm_alarm_ext_t *x, int32_t mgdl);
int32_t ss_urgent_low_get(const cgm_alarms_t *a, const cygm_alarm_ext_t *x);

/* place.weather_min: index 0-2 <-> 15/30/60 minutes; any stored minutes map to the nearest. */
int ss_wx_minutes(int32_t index);
int32_t ss_wx_index(int minutes);

/* ---------------- staging and apply ---------------- */

#define SS_STAGE_MAX 16

typedef struct {
    cygm_setting_id_t id;
    uint8_t           origin;    /* cygm_setting_change_t.origin */
    int32_t           v;
    char              s[SS_STR_CAP];
} ss_stage_t;

typedef struct {
    ss_stage_t e[SS_STAGE_MAX];
    uint8_t    n;
} ss_queue_t;

/* Stage n entries, all or none: false (nothing staged) when fewer than n slots are free. */
bool ss_queue_push(ss_queue_t *q, const ss_stage_t *e, size_t n);
/* Move every staged entry, oldest first, into out[SS_STAGE_MAX]; returns how many. */
size_t ss_queue_take(ss_queue_t *q, ss_stage_t *out);

typedef struct {
    uint8_t row[SS_ROWS];        /* 1: the batch changed this row's value */
    bool    any;                 /* some row changed */
    bool    alarms, ext;         /* that blob changed */
    bool    time;                /* clock_24h or the zone changed: the time set must be written */
    bool    net;                 /* a row core_net uses changed (zone, weather interval) */
    int32_t old_v[SS_STAGE_MAX]; /* per entry, the value before it (strings: the length) */
    int32_t new_v[SS_STAGE_MAX];
} ss_batch_t;

typedef struct {
    /* 0: saved. May complete work before writing (the zone of the time set), marking b->row. */
    int  (*write)(void *ctx, ss_values_t *work, ss_batch_t *b);
    /* After a successful write, when an alarm row changed. */
    void (*engine)(void *ctx, const ss_values_t *work);
    /* After a successful write: copy the changed rows into the cache. */
    void (*publish)(void *ctx, const ss_values_t *work, const ss_batch_t *b);
    void *ctx;
} ss_apply_ops_t;

/* work holds a copy of the cache. Applies e[0..n) onto it in order (entries were validated when
 * staged), then: nothing changed -> returns 0 and calls nothing; otherwise write, and only when the
 * write succeeded engine (if an alarm row changed) and publish. Returns the write's result. On a
 * failure the cache, the engine and NVS all keep the old values. */
int ss_apply(ss_values_t *work, const ss_stage_t *e, size_t n, ss_batch_t *b, const ss_apply_ops_t *ops);

/* Copy the rows the batch changed, and a changed blob whole, from work into cache. Rows outside
 * the batch keep whatever the cache holds (a core-written row may have moved meanwhile). */
void ss_publish(ss_values_t *cache, const ss_values_t *work, const ss_batch_t *b);

/* Copy every CYGM_SF_READONLY row from fresh (just read from NVS) into cache and nothing else;
 * true when one of them changed. settings_reload_ro() runs it. */
bool ss_take_readonly(ss_values_t *cache, const ss_values_t *fresh);

/* ---------------- export (settings_export.c) ---------------- */

/* {"schema":2,"settings":{"<export name>":<value>,...}} over the CYGM_SF_EXPORT rows, in table
 * order; ints as numbers, strings escaped. snprintf semantics: returns the full length, and the
 * output is complete only when that is below n. */
size_t ss_export(const ss_values_t *v, char *buf, size_t n);

/* ---------------- service extras (settings.c or settings_fake.c) ---------------- */

enum { SS_ORIGIN_SCREEN = 0, SS_ORIGIN_CONSOLE = 1 };

bool settings_ready(void);   /* the cache is loaded; before that every get answers false */
cygm_set_err_t settings_set_i_from(cygm_setting_id_t id, int32_t v, uint8_t origin);
cygm_set_err_t settings_set_s_from(cygm_setting_id_t id, const char *v, uint8_t origin);
/* Bench hook (console "settings failnvs"): while on, every settings write fails. false when the
 * build has no NVS (the fake). */
bool settings_fail_writes(bool on);
/* The longest apply so far in microseconds, NVS write included (H.1 asks for it). */
uint32_t settings_apply_max_us(void);

#ifdef __cplusplus
}
#endif
