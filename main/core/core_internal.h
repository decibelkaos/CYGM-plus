/* Shared between core_model.c (snapshot, commands, alarm tick) and core_net.c (network task). */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "alarm_engine.h"
#include "cgm_types.h"
#include "cygm_model.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_config.h"
#include "providers.h"
#include "weather.h"

typedef struct {
    /* Data, written by the network task. */
    cgm_provider_t provider;
    bool    configured;
    bool    auth_failed;
    bool    fetch_failed;
    bool    ever_received;
    bool    data_valid;          /* the number may be shown (cleared on auth loss, after 30 min) */
    int     mgdl;
    cygm_trend_t trend;
    time_t  reading_time;
    int32_t age_at_receipt_s;
    int64_t stamp_ms;            /* monotonic ms when the reading was stored */
    int     delta_mgdl;
    int     failures;
    int64_t last_fetch_ms;       /* end of the last fetch attempt, 0 = none */

    bool    wifi;
    int8_t  rssi;

    bool    wx_valid;
    weather_now_t wx;

    /* Preferences. */
    bool    mmol;
    bool    hour24;
    bool    dmy;
    bool    celsius;
    bool    dst;
    char    tz[MAX_TIMEZONE_LEN];

    cygm_thresholds_t thresholds;
    ae_status_t alarm;           /* copied from the engine by the tick task */

    /* Notices (spec D.13), copied into the snapshot. */
    uint32_t faults;             /* CYGM_FAULT_* */
    uint16_t last_reason;        /* CYGM_R_* (cygm_ops.h) */
} core_state_t;

extern core_state_t g_core;
extern SemaphoreHandle_t g_core_lock;     /* g_core; held briefly, never across I/O */
extern SemaphoreHandle_t g_engine_lock;   /* g_engine; taken before g_core_lock, never after */
extern alarm_engine_t g_engine;
extern volatile uint32_t g_core_seq;
extern TaskHandle_t g_net_task;

#define CORE_LOCK()   xSemaphoreTake(g_core_lock, portMAX_DELAY)
#define CORE_UNLOCK() do { g_core_seq++; xSemaphoreGive(g_core_lock); } while (0)

/* Network task notification bits. */
#define NET_EVT_FETCH     (1u << 0)
#define NET_EVT_SIGNIN    (1u << 1)
#define NET_EVT_SETTINGS  (1u << 2)   /* a setting core_net uses was applied (settings_internal.h) */
#define NET_EVT_OPS       (1u << 3)   /* an operation is pending (cygm_ops.h) */
#define NET_EVT_SD        (1u << 4)   /* a card flush or probe was asked for (core_sd.h) */
#define NET_EVT_DAYS      (1u << 5)   /* a past day is to be read from the card, or read on (core_days.h) */

void core_net_task(void *arg);

/* Wake core_tick now instead of at its next 1 s pass (staged settings). */
void core_tick_wake(void);
/* Bench only: the minimum gap between fetches in ms; 0 restores the default (90 s). */
void core_net_set_fetch_gap(uint32_t ms);

/* Queue CMD_TEST for core_tick, which starts a test alert imitating `kind` (ae_test_start()).
 * false when the core is not running or the command queue is full. */
bool core_request_alarm_test(cygm_alarm_kind_t kind);

/* Monotonic milliseconds. */
int64_t core_now_ms(void);

/* The data's age now, -1 when nothing was ever received. Caller holds g_core_lock. */
int32_t core_age_s_locked(int64_t now_ms);

/* Thresholds for the snapshot from the engine's settings. */
cygm_thresholds_t core_thresholds_from(const alarm_engine_t *e);

/* Pending sign-in request (core_request_signin), consumed by the network task. */
bool core_take_signin(cgm_provider_t *p, prov_creds_t *creds);
