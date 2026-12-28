/*
 * The operations service: long-running or test-before-save actions (spec D.2).
 *
 * Rules, all of them load-bearing:
 *  - Pure C data. No LVGL, no FreeRTOS handles.
 *  - Each call copies its arguments into a pending slot, wakes the core and returns a ticket at
 *    once; secrets are wiped after use. One operation of each kind at a time: a second returns 0
 *    (busy). Ticket 0 is never issued. The UI polls cygm_op_status() on its 250 ms timer.
 *  - Strings are never logged; a reason code says what went wrong.
 *  - This file is a contract, changed only on purpose; every track builds against it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* cygm_op_status_t.reason and cygm_snapshot_t.last_reason. Stable: append only. */
enum {
    CYGM_R_NONE                = 0,
    CYGM_R_WIFI_WRONG_PASSWORD = 1,
    CYGM_R_WIFI_NOT_FOUND      = 2,
    CYGM_R_WIFI_NO_IP          = 3,
    CYGM_R_WIFI_NO_INTERNET    = 4,
    CYGM_R_WIFI_TIMEOUT        = 5,
    CYGM_R_SRC_REJECTED        = 6,
    CYGM_R_SRC_UNREACHABLE     = 7,
    CYGM_R_SRC_TLS             = 8,
    CYGM_R_SRC_TIMEOUT         = 9,
    CYGM_R_SRC_ACCOUNT_STEP    = 10,
    CYGM_R_SRC_VERSION         = 11,
    CYGM_R_SRC_NO_FOLLOWER     = 12,
    CYGM_R_SRC_LOW_MEMORY      = 13,
    CYGM_R_CLOCK_UNSET         = 14,
    CYGM_R_PLACE_NONE          = 15,
    CYGM_R_PLACE_FAILED        = 16,
    CYGM_R_BUSY                = 17,
    CYGM_R_BAD_INPUT           = 18,
    CYGM_R_SRC_SERVICE_ERROR   = 19,   /* the service answered with an error that is not a refusal */
    CYGM_R_STORAGE             = 20,   /* a write to the device's storage failed */
    CYGM_R_SRC_HTTP_NOT_LOCAL  = 21,   /* http:// to a host outside the user's own network (url_rules.h) */
};

/* The one sentence a screen or banner shows for a reason code (main/model/cygm_reason.c, built into both
 * configurations); an unknown code gets the generic sentence. Never NULL. */
const char *cygm_reason_text(uint16_t reason);

typedef enum { CYGM_OP_IDLE, CYGM_OP_RUNNING, CYGM_OP_OK, CYGM_OP_FAILED } cygm_op_state_t;
typedef struct { uint32_t ticket; cygm_op_state_t state; uint16_t reason; } cygm_op_status_t;
bool cygm_op_status(uint32_t ticket, cygm_op_status_t *out);

typedef struct { char ssid[33]; int8_t rssi; uint8_t auth; bool saved; } cygm_ap_t;
typedef struct { char ssid[33]; uint8_t priority; bool auto_join, wpa2_only; time_t last_ok; } cygm_saved_net_t;
uint32_t cygm_wifi_scan(void);
size_t   cygm_wifi_scan_results(cygm_ap_t *out, size_t max);           /* <= 20, strongest first */
uint32_t cygm_wifi_join(const char *ssid, const char *pass, bool hidden); /* saved only on success; OK with
                                                                              CYGM_R_WIFI_NO_INTERNET = joined and saved, no internet */
size_t   cygm_wifi_saved(cygm_saved_net_t *out, size_t max);           /* never returns passphrases */
uint32_t cygm_wifi_forget(const char *ssid);
uint32_t cygm_wifi_set_priority(const char *ssid, uint8_t priority);
void     cygm_wifi_retry_now(void);

typedef enum { CYGM_SRC_DEXCOM, CYGM_SRC_LIBRE, CYGM_SRC_NIGHTSCOUT } cygm_source_t;
/* region: 0 unknown or not applicable, 1 US, 2 outside the US, 3 Japan. */
typedef struct { bool configured; cygm_source_t source; char account_masked[40];
                 uint8_t region; time_t last_ok; uint16_t last_reason; } cygm_source_status_t;
uint32_t cygm_source_signin(cygm_source_t s, const char *a, const char *b);  /* user/email/URL, pass/token */
uint32_t cygm_source_signout(void);
bool     cygm_source_status(cygm_source_status_t *out);

/* lat_u, lon_u: microdegrees. */
typedef struct { char name[48]; char admin1[32]; char country[3]; char tz[64]; int32_t lat_u, lon_u; } cygm_place_t;
uint32_t cygm_place_search(const char *query);                        /* 2-100 characters */
size_t   cygm_place_results(cygm_place_t *out, size_t max);           /* <= 5 */
uint32_t cygm_place_choose(int index);   /* saves place, zone, Wi-Fi country; wakes the weather fetch */
size_t   cygm_tz_list(const char **out, size_t max, size_t offset);   /* the table zones, for the picker */

uint32_t cygm_alarm_test(int kind);      /* cygm_alarm_kind_t; real output path, 30 s, TEST banner */
typedef enum { CYGM_RESET_SETTINGS, CYGM_RESET_SIGNOUT_NETWORKS, CYGM_RESET_EVERYTHING } cygm_reset_level_t;
uint32_t cygm_reset(cygm_reset_level_t level);   /* then restart */
/* Restart the device as it is, nothing erased: the core restarts within a second (the shutdown
 * handlers run, so the reading history is saved). Returns at once; no ticket, nothing to poll.
 * The button marked RESET on the back is the charger's power key (it turns a switched-off board on
 * and does nothing to a running one), and the chip's RST and BOOT keys are not reachable, so this
 * is the only restart a user has. */
void cygm_restart(void);
/* Power off: backlight and panel off, sound off, then deep sleep with the touch line as the only
 * wake source. The charger keeps the sleeping chip supplied and no pin sees the back key, so a touch
 * is the one way back the user always has (two taps in practice). The core saves the reading history
 * first. Returns at once; the screen goes dark within a second. */
void cygm_power_off(void);

#ifdef __cplusplus
}
#endif
