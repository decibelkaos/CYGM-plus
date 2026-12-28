/*
 * The operations service's decisions as pure functions (no IDF, no FreeRTOS, no NVS), so the host
 * tests run them exactly as the firmware does: the reason a Wi-Fi join or a sign-in failed, the
 * Wi-Fi reconnect ladder, the saved-network list, scan collapsing, the order of a join's steps,
 * the automatic sign-in hold after a rejection, account masking and which keys a reset erases.
 * core_ops.c and core_net.c are the callers.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ESP-IDF error values the rules compare against. core_ops.c asserts each one against the IDF
 * definition, so the host tests and the firmware cannot drift apart. */
#define OPS_E_OK                0
#define OPS_E_FAIL              (-1)
#define OPS_E_NO_MEM            0x101
#define OPS_E_INVALID_ARG       0x102
#define OPS_E_INVALID_STATE     0x103
#define OPS_E_INVALID_SIZE      0x104
#define OPS_E_NOT_FOUND         0x105
#define OPS_E_NOT_SUPPORTED     0x106
#define OPS_E_TIMEOUT           0x107
#define OPS_E_INVALID_RESPONSE  0x108
#define OPS_E_INVALID_VERSION   0x10A
#define OPS_E_NOT_FINISHED      0x10C
#define OPS_E_NOT_ALLOWED       0x10D
#define OPS_E_HTTP_BASE         0x7000
#define OPS_E_HTTP_EAGAIN       0x7007
#define OPS_E_HTTP_READ_TIMEOUT 0x700B
#define OPS_E_TLS_BASE          0x8000
#define OPS_E_TLS_CONN_TIMEOUT  0x8006   /* ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT */
#define OPS_E_TLS_HS_TIMEOUT    0x8009   /* ESP_ERR_ESP_TLS_SERVER_HANDSHAKE_TIMEOUT */
#define OPS_E_TLS_HANDSHAKE     0x801A   /* ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED */

/* wifi_err_reason_t values (asserted in core_ops.c). */
#define OPS_WR_4WAY_HANDSHAKE_TIMEOUT 15
#define OPS_WR_NO_AP_FOUND            201
#define OPS_WR_AUTH_FAIL              202
#define OPS_WR_HANDSHAKE_TIMEOUT      204
#define OPS_WR_NO_AP_COMPATIBLE       210
#define OPS_WR_NO_AP_AUTHMODE         211

/* ---------------- reasons ---------------- */

/* How a request that never completed failed, from the transport's own record (net_diag.c). */
typedef enum { OPS_NET_NONE = 0, OPS_NET_CONNECT, OPS_NET_TLS, OPS_NET_TIMEOUT } ops_net_class_t;

/* err: the esp_http_client_perform() result; tls_last and tls_flags: what
 * esp_http_client_get_and_clear_last_tls_error() returned for that client. */
ops_net_class_t ops_net_class(int err, int tls_last, int tls_flags);

/* An HTTP-client or TLS-layer error (the request never got an answer). */
bool ops_err_is_transport(int err);

/* A sign-in result that means the stored credentials or address were refused, as opposed to an
 * outage (the same set providers.c has always treated as an authentication failure). */
bool ops_err_is_rejection(int err);

/* The reason code for a provider result. `cls` is the transport record of the same attempt. An
 * error the service answered with that is not a refusal (a 5xx, a lockout, a reply that will not
 * parse) is CYGM_R_SRC_SERVICE_ERROR. */
uint16_t ops_src_reason(int err, ops_net_class_t cls);

typedef struct {
    bool    associated;   /* the access point accepted the station (WIFI_EVENT_STA_CONNECTED) */
    bool    got_ip;
    uint8_t disc_reason;  /* last wifi_err_reason_t, 0 = none seen */
} ops_attempt_t;

/* The reason code for a Wi-Fi attempt; `internet` is consulted only when an IP was obtained. */
uint16_t ops_wifi_reason(const ops_attempt_t *a, bool internet);

/* ---------------- automatic sign-in hold (SRC-2) ---------------- */

#define OPS_AUTH_HOLD_MS (30LL * 60 * 1000)

typedef struct {
    bool    held;
    int64_t until_ms;
} ops_hold_t;

/* The result of an automatic sign-in (or a fetch that re-signed in): a rejection holds further
 * automatic sign-ins for 30 minutes, a success lifts the hold. Other failures leave it alone. */
void ops_hold_note(ops_hold_t *h, int err, int64_t now_ms);
bool ops_hold_allows_auto(const ops_hold_t *h, int64_t now_ms);
/* A user's own sign-in is always allowed and lifts the hold. */
void ops_hold_clear(ops_hold_t *h);

/* ---------------- Wi-Fi reconnect ladder (NET-2) ---------------- */

#define OPS_BACKOFF_FIRST_MS   5000u
#define OPS_BACKOFF_MAX_MS     300000u
#define OPS_PREFERRED_TRIES    3u

/* Delay before the next attempt after `failures` failed attempts since the link dropped: at once,
 * then 5, 10, 20, 40 s, doubling to 5 min; every delay but the first is moved by -20..+20 % from
 * `rnd` (any random 32-bit value). */
uint32_t ops_backoff_ms(uint32_t failures, uint32_t rnd);

/* Which entry of the boot order to try after `failures` failed attempts: the preferred network
 * (index 0) for the first three, then each of the others in turn, then round again. */
int ops_backoff_pick(uint32_t failures, int n);

/* ---------------- saved networks ---------------- */

/* Mirror of nvs_config.h's cygm_wifi_list_t (which the host cannot include); core_ops.c asserts
 * the two layouts are identical. An empty ssid is a free slot; priority 0 is tried first. */
#define OPS_WIFI_MAX        8
#define OPS_SSID_LEN        33
#define OPS_PASS_LEN        65
#define OPS_WIFI_F_AUTO_JOIN 0x01
#define OPS_WIFI_F_WPA2_ONLY 0x02

typedef struct __attribute__((packed)) {
    char    ssid[OPS_SSID_LEN];
    char    pass[OPS_PASS_LEN];
    uint8_t flags;
    uint8_t priority;
} ops_wnet_t;

typedef struct __attribute__((packed)) {
    ops_wnet_t net[OPS_WIFI_MAX];
} ops_wlist_t;

int  ops_wl_find(const ops_wlist_t *l, const char *ssid);   /* slot, or -1 */
int  ops_wl_count(const ops_wlist_t *l);
/* Renumber the used slots' priorities 0..n-1 in their current order (ties by slot). */
void ops_wl_normalize(ops_wlist_t *l);
/* Add a network, or update the passphrase of a saved one (its place in the order is kept). A new
 * one goes last; when all 8 slots are used the last in the order is dropped to make room.
 * Returns the slot, or -1 for an ssid that is empty or too long. */
int  ops_wl_upsert(ops_wlist_t *l, const char *ssid, const char *pass);
/* Remove a network and wipe its passphrase. false if it was not saved. */
bool ops_wl_forget(ops_wlist_t *l, const char *ssid);
/* Move a network to position `priority` (0 = first, clamped to the last place). */
bool ops_wl_set_priority(ops_wlist_t *l, const char *ssid, uint8_t priority);
/* Boot order: the last network that worked first, then the rest by priority. Returns the count. */
int  ops_wl_order(const ops_wlist_t *l, const char *last_good, uint8_t order[OPS_WIFI_MAX]);

/* ---------------- scan ---------------- */

#define OPS_SCAN_IN_MAX 40   /* raw records considered */
#define OPS_SCAN_MAX    20   /* results kept */

typedef struct {
    char    ssid[OPS_SSID_LEN];
    int8_t  rssi;
    uint8_t auth;          /* wifi_auth_mode_t */
} ops_scan_in_t;

/* Hidden networks dropped, duplicates collapsed to the strongest, saved networks flagged,
 * strongest first, at most `max` (<= OPS_SCAN_MAX). Returns the count. */
size_t ops_scan_collapse(const ops_scan_in_t *in, size_t n, const ops_wlist_t *saved, cygm_ap_t *out, size_t max);

/* ---------------- join ---------------- */

typedef struct {
    void *ctx;
    /* One connection attempt with these credentials; fills `out`. */
    void (*attempt)(void *ctx, const char *ssid, const char *pass, bool hidden, ops_attempt_t *out);
    /* After an IP: true when the network reaches the internet (DNS and the clock). */
    bool (*internet)(void *ctx);
    /* Save the network and make it the last-good one. false: the write failed. */
    bool (*save)(void *ctx, const char *ssid, const char *pass);
    /* After a failure: go back to the network the device was on before. */
    void (*rejoin_previous)(void *ctx);
} ops_join_ops_t;

typedef struct {
    bool     connected;
    bool     saved;
    uint16_t reason;
} ops_join_result_t;

/* Test before save: the network is saved only once an IP was obtained; on failure nothing is
 * saved and the previous network is rejoined. Connected but the save failed: CYGM_R_STORAGE. */
ops_join_result_t ops_join_run(const ops_join_ops_t *ops, const char *ssid, const char *pass, bool hidden);

/* ---------------- account, reset ---------------- */

/* What the account page may show: the first character and the shape of the domain, never the
 * whole address. "carl@example.com" -> "c***@e***.com"; "https://my.site.net/x" ->
 * "https://m***.net"; "carl" -> "c***". */
void ops_mask_account(const char *in, char *out, size_t n);

/* Whether a reset at `level` erases this NVS key. Settings only: everything except the saved
 * networks, the glucose source, the device id, the schema and the first-run progress (the
 * disclaimer, the setup step, the What's New version). Sign out and forget networks: exactly the
 * networks and the source. Everything: every key (the caller erases the whole partition). */
bool ops_reset_erases(cygm_reset_level_t level, const char *key);

/* Overwrite a secret so the compiler cannot drop the store as dead. */
void ops_wipe(void *p, size_t n);

/* ---------------- settings the network task applies ---------------- */

/* What a NET_EVT_SETTINGS must re-apply. `applied_*` is what the network task itself last
 * applied; it must never be read from g_core, because the settings service writes g_core.tz
 * before it notifies, so a comparison with g_core never sees a change. `cached_zone`: the cache's
 * zone, NULL or "" when it did not answer. `cached_wx_min`: the weather interval in MINUTES (the
 * row holds an index, mapped through ss_wx_minutes()), < 0 when the cache did not answer. */
typedef struct {
    bool zone;
    bool weather;
} ops_settings_delta_t;

ops_settings_delta_t ops_settings_delta(const char *applied_zone, int applied_wx_min, const char *cached_zone,
                                        int cached_wx_min);

/* ---------------- notices the core raises (spec D.13, R6) ---------------- */

#define OPS_MEM_SKIP_FAULT 3   /* glucose cycles in a row the memory gate skipped */

typedef struct {
    uint8_t mem_skips;          /* consecutive skipped glucose cycles */
    bool    clock_set;          /* SNTP has set the clock */
    bool    ops_storage_failed; /* the last write an operation made failed */
    bool    settings_failed;    /* settings_last_error() is not ESP_OK */
} ops_fault_in_t;

/* The skip count after a glucose cycle: one more after a skip, 0 after a cycle that ran. */
uint8_t ops_skip_count(uint8_t count, bool skipped);

/* `faults` with MEM_SKIP, CLOCK_UNSET and STORAGE set or cleared from the inputs; every other bit
 * is kept as it is. STORAGE clears as soon as both writers' last write succeeded. */
uint32_t ops_faults_apply(uint32_t faults, const ops_fault_in_t *in);

/* ---------------- console arguments ---------------- */

/* Split `s` in place at the first run of spaces: returns the first word (NULL when there is none)
 * and sets *rest to what follows, leading spaces skipped ("" when nothing does). A passphrase or a
 * password is taken as the rest, so one with spaces arrives whole. */
char *ops_split_word(char *s, char **rest);

#ifdef __cplusplus
}
#endif
