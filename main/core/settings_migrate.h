/*
 * NVS schema migrations (spec D.1), as pure functions over a key-value map: the store reads the
 * keys a migration needs into a map, the migration returns the writes and erases to make, and the
 * store performs them in order, committing after each one. No ESP-IDF header, so the host tests
 * run the same code.
 *
 * v1 -> v2 (W1a): wifi_count and wifi_0..2_ssid/_pass become one wifi_list blob; setup_step is
 * remapped to the new first-run steps; chart_range gets its default; a full-length alarm_ext blob
 * whose gap_night_audible_min still holds the zero of the old reserved byte gets the G5 default;
 * schema = 2. The output order makes a power cut at any point safe: the blob and the values come
 * first, the remapped setup_step is parked in SM_SETUP_CARRY, then schema (so a rerun never remaps
 * setup_step twice), then setup_step itself, and the legacy keys are erased last, only after the
 * blob and the schema are committed. A boot that finds schema 2 runs sm_finish_v2() first.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SM_KEY_LEN  16      /* NVS keys are at most 15 characters */
#define SM_MAX_KV   24
#define SM_ARENA    2048

enum { SM_U8 = 1, SM_U16, SM_STR, SM_BLOB, SM_ERASE };

typedef struct {
    char     key[SM_KEY_LEN];
    uint8_t  type;          /* SM_* */
    uint16_t len;           /* SM_STR (no NUL) and SM_BLOB: bytes in the arena */
    uint16_t off;           /* their offset in the arena */
    uint32_t u;             /* SM_U8, SM_U16 */
} sm_kv_t;

typedef struct {
    sm_kv_t kv[SM_MAX_KV];
    size_t  n;
    size_t  used;
    uint8_t arena[SM_ARENA];
} sm_map_t;

void sm_init(sm_map_t *m);
bool sm_put_u(sm_map_t *m, const char *key, uint8_t type, uint32_t v);
bool sm_put_bytes(sm_map_t *m, const char *key, uint8_t type, const void *p, size_t len);
bool sm_put_erase(sm_map_t *m, const char *key);
/* NULL when the key is absent or holds another type. */
const sm_kv_t *sm_find(const sm_map_t *m, const char *key, uint8_t type);
const uint8_t *sm_bytes(const sm_map_t *m, const sm_kv_t *kv);

/* The wifi_list blob, byte for byte (nvs_config.h's cygm_wifi_list_t; settings_store.c asserts
 * the two agree). Migrated networks keep their old order as priority 0, 1, 2 (lower first) and
 * are marked auto-join. */
#define SM_WIFI_SSID      33
#define SM_WIFI_PASS      65
#define SM_WIFI_ENTRY     (SM_WIFI_SSID + SM_WIFI_PASS + 2)   /* ssid, pass, flags, priority */
#define SM_WIFI_MAX       8
#define SM_WIFI_BLOB      (SM_WIFI_ENTRY * SM_WIFI_MAX)
#define SM_WIFI_AUTO_JOIN 0x01
#define SM_LEGACY_WIFI    3

#define SM_GAP_NIGHT_DEFAULT 30   /* G5: audible in quiet hours after 30 min of missing data */

typedef struct {
    int  copied;           /* networks copied into wifi_list */
    int  skipped;          /* legacy slots under wifi_count that could not be used */
    int  setup_from;       /* -1: no setup_step stored */
    int  setup_to;
    bool gap_night_set;    /* alarm_ext got the G5 default */
    bool kept_list;        /* a wifi_list blob was already stored and is kept as it is */
} sm_report_t;

#define SM_SETUP_CARRY "setup_step_v2"   /* the remapped setup_step while schema is being written */

/* The keys sm_migrate_v1_v2() reads, for the store. */
extern const char *const SM_V1_KEYS_U8[];      /* wifi_count, setup_step, chart_range; NULL-ended */
extern const char *const SM_V1_KEYS_STR[];     /* wifi_0_ssid .. wifi_2_pass; NULL-ended */
#define SM_ALARM_EXT_KEY "alarm_ext"
#define SM_WIFI_LIST_KEY "wifi_list"   /* for sm_finish_v2(), the store passes it as an empty SM_BLOB when it exists */

/* Remap of the old walkthrough position (1 Wi-Fi, 2 location, 3 CGM, 255 done) to the new steps. */
uint8_t sm_setup_step_v2(uint8_t old_step);

/* in: what the store read (absent keys are simply missing). out: the writes and erases, in order.
 * false when out ran out of room; then nothing is to be written and v1 stays as it is. The legacy
 * reader's rules decide which networks exist: slots below wifi_count (at most 3) whose SSID (1-32
 * bytes) and passphrase (up to 64) both read back; a repeated SSID keeps its first slot. */
bool sm_migrate_v1_v2(const sm_map_t *in, sm_map_t *out, sm_report_t *rep);

/* On a schema-2 boot: in holds SM_SETUP_CARRY if a cut stopped a migration between the schema and
 * setup_step writes (out then sets setup_step from it and erases it), and any legacy Wi-Fi key a
 * cut left behind (out erases it, but only when in also holds SM_WIFI_LIST_KEY: without the blob
 * those keys are the only copy of the networks). false when there is nothing to finish. */
bool sm_finish_v2(const sm_map_t *in, sm_map_t *out);

#ifdef __cplusplus
}
#endif
