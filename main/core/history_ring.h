/*
 * Glucose history: an ordered ring of readings and its on-flash format.
 *
 * Pure C plus stdio, so the same code runs in the host tests. The core keeps one ring in PSRAM
 * (core_history.c) and saves it to the littlefs `storage` partition.
 *
 * The ring holds real readings only, oldest first, strictly increasing in time. A gap in the
 * data is the absence of readings; hr_copy_window() marks it for the UI with a point whose mgdl
 * is 0, which keeps a provider backfill free to fill the hole later without stale markers.
 *
 * File format (all fields little-endian, fixed widths):
 *     0   4  magic "CYGH"
 *     4   2  version (1)
 *     6   2  record size (6)
 *     8   4  record count N
 *    12  6N  records, oldest first: u32 UTC epoch seconds, i16 mg/dL
 *  12+6N  4  CRC-32 (IEEE, reflected, init and final xor 0xFFFFFFFF) of every byte before it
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

/* 14 days even at one reading a minute; 70 days at the usual 5-minute spacing. */
#define HISTORY_CAPACITY     20160u
/* Readings closer than this to an existing one are the same reading arriving twice. */
#define HISTORY_DEDUPE_S     120
/* Consecutive readings further apart than this are drawn as a gap. */
#define HISTORY_GAP_S        (15 * 60)
#define HISTORY_MIN_MGDL     20
#define HISTORY_MAX_MGDL     600

#define HISTORY_FILE_VERSION 1
#define HISTORY_HEADER_SIZE  12
#define HISTORY_RECORD_SIZE  6
#define HISTORY_FILE_SIZE(n) (HISTORY_HEADER_SIZE + HISTORY_RECORD_SIZE * (size_t)(n) + 4)

typedef struct {
    cygm_point_t *pts;     /* cap entries of storage owned by the caller */
    uint32_t      cap;
    uint32_t      head;    /* physical index of the oldest reading */
    uint32_t      count;
} history_ring_t;

typedef enum {
    HR_OK = 0,
    HR_ERR_SHORT = -1,     /* smaller than a header or the size the header promises */
    HR_ERR_MAGIC = -2,
    HR_ERR_VERSION = -3,
    HR_ERR_FORMAT = -4,    /* record size, count over capacity, or size mismatch */
    HR_ERR_CRC = -5,
    HR_ERR_RECORD = -6,    /* a record out of range or out of order */
    HR_ERR_IO = -7,
} hr_result_t;

void hr_init(history_ring_t *r, cygm_point_t *storage, uint32_t cap);
void hr_clear(history_ring_t *r);

/* A reading from the live fetch. Newer than the newest reading: appended (the oldest drops out
 * when full). Otherwise it goes through hr_insert(). False when it was not stored. */
bool hr_add(history_ring_t *r, time_t t, int mgdl);

/* A reading at its chronological place (provider backfill). Rejected when it is within
 * HISTORY_DEDUPE_S of a stored reading, out of range, or older than everything in a full ring. */
bool hr_insert(history_ring_t *r, time_t t, int mgdl);

uint32_t hr_count(const history_ring_t *r);
time_t hr_newest_time(const history_ring_t *r);     /* 0 when empty */
const cygm_point_t *hr_at(const history_ring_t *r, uint32_t i);   /* 0 = oldest */

/* Readings with t >= now - window_s, oldest first, with a gap point (mgdl 0, 5 min after the
 * reading before it) wherever consecutive readings are more than HISTORY_GAP_S apart. When there
 * are more than max, the newest max are returned. */
size_t hr_copy_window(const history_ring_t *r, time_t now, uint32_t window_s,
                      cygm_point_t *out, size_t max);

/* The newest n readings, oldest first (for the alarm engine's slope). Returns the count. */
int hr_recent(const history_ring_t *r, cygm_point_t *out, int n);

/* ---- W15 past days: binary searches on the ordered ring, never a scan ---- */

time_t hr_oldest_time(const history_ring_t *r);     /* 0 when empty */

/* Readings with from <= t < to, oldest first, no gap points. When more than max fall in the range, every
 * k-th is copied from the first on (k the smallest that fits), so the copy still spans the range. Returns
 * the count copied. */
size_t hr_copy_range(const history_ring_t *r, cygm_point_t *out, size_t max, time_t from, time_t to);

/* For each of n consecutive spans [bounds[i], bounds[i + 1]) (bounds ascending, n + 1 of them):
 * present[i] = 1 when the ring holds a reading in it, else 0. */
void hr_days_present(const history_ring_t *r, const time_t *bounds, size_t n, uint8_t *present);

uint32_t hr_crc32(const uint8_t *p, size_t n);

/* Serialize into buf (HISTORY_FILE_SIZE(count) bytes). Returns the size written, 0 if buf is
 * too small. */
size_t hr_serialize(const history_ring_t *r, uint8_t *buf, size_t buflen);

/* Replace the ring's contents with a serialized image. On any error the ring is left empty. */
hr_result_t hr_deserialize(history_ring_t *r, const uint8_t *buf, size_t len);

/* stdio wrappers. Save writes `path`.tmp and renames it over `path`, so a power cut leaves the
 * old file or the new one, never half of one. scratch must hold HISTORY_FILE_SIZE(cap) bytes. */
hr_result_t hr_save_file(const history_ring_t *r, const char *path, uint8_t *scratch, size_t scratch_len);
/* The file half of hr_save_file, for a caller that serialized under its own lock. */
hr_result_t hr_write_file(const char *path, const uint8_t *image, size_t n);
hr_result_t hr_load_file(history_ring_t *r, const char *path, uint8_t *scratch, size_t scratch_len);

#ifdef __cplusplus
}
#endif
