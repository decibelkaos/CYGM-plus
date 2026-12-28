/*
 * The operations service's core side (cygm_ops.h is the UI side): the pending slots and status
 * table in core_ops.c, consumed by the network task in core_net.c, which runs every operation.
 *
 * A request copies its arguments into its kind's slot under a mutex and wakes core_net with
 * NET_EVT_OPS. core_net takes the arguments (the slot's copy is wiped as it is taken; core_net
 * wipes its own copy with ops_wipe() once it has used it, success or failure), runs the
 * operation and reports the outcome with core_ops_finish(). One operation of each kind at a time.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "cygm_ops.h"
#include "nvs_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CORE_OPS_MAX_PLACES 5   /* cygm_place_results(): <= 5 (MAX_GEOCODE_RESULTS) */

typedef enum {
    OPK_SCAN, OPK_JOIN, OPK_FORGET, OPK_PRIORITY, OPK_SIGNIN, OPK_SIGNOUT,
    OPK_PLACE_SEARCH, OPK_PLACE_CHOOSE, OPK_ALARM_TEST, OPK_RESET, OPK_COUNT
} ops_kind_t;

typedef struct {
    char ssid[CYGM_MAX_SSID_LEN];
    char pass[CYGM_WIFI_PASS_LEN];
    bool hidden;
    uint8_t priority;
    int source;                 /* cygm_source_t */
    char a[128], b[64];         /* sign-in: user, email or URL; password or token */
    char query[101];
    int index;
    cygm_reset_level_t level;
} core_ops_args_t;

/* core_net, once, before its loop: the mutex and the PSRAM result tables. Until then every
 * request answers 0. */
void core_ops_init(void);

/* The pending operation of `kind`, if any: its arguments are copied out and the slot's copy is
 * wiped; the operation stays RUNNING until core_ops_finish(). */
bool core_ops_take(ops_kind_t kind, core_ops_args_t *args);
void core_ops_finish(ops_kind_t kind, bool ok, uint16_t reason);
/* True while an operation of `kind` is RUNNING (posted and not yet finished). Any task. */
bool core_ops_running(ops_kind_t kind);
const char *core_ops_kind_name(ops_kind_t kind);

/* cygm_wifi_retry_now() was called since the last check (consumed). */
bool core_ops_retry_requested(void);

/* Results and views, published by core_net and copied out by the cygm_* readers. */
void core_ops_set_scan(const cygm_ap_t *aps, size_t n);
void core_ops_set_places(const cygm_place_t *places, size_t n);
bool core_ops_place(int index, cygm_place_t *out);
void core_ops_set_saved(const cygm_wifi_list_t *list);       /* no passphrase leaves this call */
void core_ops_note_connected(const char *ssid, time_t when);  /* last_ok of a saved network */
void core_ops_set_source(const cygm_source_status_t *s);
void core_ops_source_result(uint16_t reason, time_t ok_at);   /* ok_at 0: no successful fetch */

/* core_net, every pass: follows a running alarm test through the engine's status. */
void core_ops_tick(int64_t now_ms);

/* One line per operation kind and the source view, for the console. */
void core_ops_print(void);

#ifdef __cplusplus
}
#endif
