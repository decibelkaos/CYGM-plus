/*
 * The one contract between the data core (network, providers, alarm engine, history) and the UI.
 *
 * Rules, all of them load-bearing:
 *  - Pure C data. This header includes no LVGL and no FreeRTOS handles.
 *  - The core never touches LVGL. The UI never touches a provider, a socket or NVS. Neither side
 *    registers callbacks into the other. The UI pulls: a UI timer (4 Hz is plenty) compares
 *    cygm_snapshot_seq() with the last value it drew and, when it changed, copies a snapshot.
 *  - All glucose values are mg/dL everywhere in the core and in this contract. The UI converts to
 *    mmol/L with the unit preference and rounds only for display.
 *  - cygm_get_snapshot() copies under a short mutex (never blocks longer than 2 ms) and may be
 *    called from any task. History reads copy out of PSRAM and may take longer, so call them from
 *    a UI timer, not from inside a draw callback.
 *  - Commands (cygm_fetch_now, alarm calls, prefs) only post a request and return. They never wait
 *    for the network.
 *  - This file is a contract, changed only on purpose; both tracks build against it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Same order as the Dexcom trend codes the existing firmware used (0..7), plus two error values. */
typedef enum {
    CYGM_TREND_NONE = 0,
    CYGM_TREND_DOUBLE_UP,
    CYGM_TREND_SINGLE_UP,
    CYGM_TREND_FORTY_FIVE_UP,
    CYGM_TREND_FLAT,
    CYGM_TREND_FORTY_FIVE_DOWN,
    CYGM_TREND_SINGLE_DOWN,
    CYGM_TREND_DOUBLE_DOWN,
    CYGM_TREND_NOT_COMPUTABLE,
    CYGM_TREND_RATE_OUT_OF_RANGE,
} cygm_trend_t;

typedef enum {
    CYGM_DATA_NONE = 0,   /* nothing received since boot */
    CYGM_DATA_OK,         /* newest reading is recent */
    CYGM_DATA_STALE,      /* newest reading is older than the stale limit (cygm_snapshot_t.stale_after_s) */
    CYGM_DATA_ERROR,      /* last fetch failed, the old reading is still shown as stale data */
    CYGM_DATA_AUTH,       /* provider rejected the stored credentials */
    CYGM_DATA_NOT_CONFIGURED, /* no provider or no credentials stored */
} cygm_data_state_t;

typedef enum {
    CYGM_ALARM_NONE = 0,
    CYGM_ALARM_URGENT_LOW,
    CYGM_ALARM_LOW,
    CYGM_ALARM_HIGH,
    CYGM_ALARM_URGENT_HIGH,
    CYGM_ALARM_PREDICTED_LOW,
    CYGM_ALARM_DATA_GAP,
    /* Appended in W0 (spec D.14); never reorder. */
    CYGM_ALARM_DATA_LOST_LOW,   /* an urgent low whose data then stopped: still sounding */
    CYGM_ALARM_TEST,            /* a test alert; alarm_test_of says which kind it imitates */
    CYGM_ALARM_RATE_RISE,
    CYGM_ALARM_RATE_FALL,
} cygm_alarm_kind_t;

/* cygm_snapshot_t.faults bits (spec D.13). Append only. */
enum {
    CYGM_FAULT_WIFI_DOWN           = 1u << 0,    /* not associated */
    CYGM_FAULT_NO_INTERNET         = 1u << 1,    /* associated; time sync or the probe fails */
    CYGM_FAULT_SERVICE_UNREACHABLE = 1u << 2,    /* provider connect or TLS fails */
    CYGM_FAULT_AUTH                = 1u << 3,    /* credentials rejected or an account step needed */
    CYGM_FAULT_NO_NEW_DATA         = 1u << 4,    /* reachable, newest reading unchanged past the gap */
    CYGM_FAULT_CLOCK_UNSET         = 1u << 5,
    CYGM_FAULT_SPEAKER             = 1u << 6,    /* audio_ok() false */
    CYGM_FAULT_MEM_SKIP            = 1u << 7,    /* three skipped fetch cycles in a row */
    CYGM_FAULT_STORAGE             = 1u << 8,    /* an NVS or littlefs write failed */
    CYGM_FAULT_SD                  = 1u << 9,    /* W3 */
    CYGM_FAULT_UPDATE              = 1u << 10,   /* W3 */
    CYGM_FAULT_POWER               = 1u << 11,   /* W3 */
};

typedef struct {
    time_t   t;      /* UTC epoch seconds of the reading */
    int16_t  mgdl;   /* 0 means a gap */
} cygm_point_t;

typedef struct {
    int urgent_low;   /* mg/dL */
    int low;
    int high;
    int urgent_high;
} cygm_thresholds_t;

typedef struct {
    uint32_t seq;                 /* increases on every visible change */

    /* Newest glucose reading. */
    bool              have_reading;
    int               mgdl;
    cygm_trend_t      trend;
    time_t            reading_time;   /* UTC epoch, 0 if unknown */
    int               age_s;          /* seconds since the reading, computed from a monotonic clock */
    int               delta_mgdl;     /* change versus the previous reading, INT16_MIN if unknown */
    cygm_data_state_t state;
    int               stale_after_s;  /* the core's stale limit, for a countdown ring */

    /* Alarm engine. */
    cygm_alarm_kind_t alarm_kind;     /* what is sounding or latched, NONE if quiet */
    bool              alarm_active;   /* takeover up or tone sounding (after the 3-min tone cap the takeover stays) */
    bool              alarm_snoozed;
    int               snooze_left_s;
    cygm_thresholds_t thresholds;

    /* Device. */
    bool     wifi_connected;
    int8_t   wifi_rssi;               /* dBm, 0 if not connected */
    bool     time_valid;              /* SNTP has set the clock */
    time_t   now;                     /* UTC epoch now, valid when time_valid */
    int      utc_offset_s;            /* local time = now + utc_offset_s */
    bool     battery_present;
    int      battery_pct;             /* 0..100, -1 unknown */
    bool     charging;

    /* Display preferences (set from the settings screens, owned by the core's NVS layer). */
    bool     mmol;
    bool     hour24;
    bool     date_dmy;
    bool     temp_celsius;

    /* Weather, optional. */
    bool         weather_valid;
    int          temp_f;
    int          high_f;
    int          low_f;
    int          wmo_code;            /* Open-Meteo WMO weather code */
    bool         tmrw_valid;          /* tomorrow's high and low below are known (implies weather_valid) */
    int          tmrw_high_f;
    int          tmrw_low_f;

    /* Notices and services (spec D.13, D.14). */
    uint32_t          faults;         /* CYGM_FAULT_* bits */
    uint16_t          last_reason;    /* CYGM_R_* (cygm_ops.h) of the last failure, 0 none */
    bool              speaker_ok;     /* audio_ok(); false when the speaker cannot sound */
    uint32_t          settings_seq;   /* cygm_settings_seq() when the snapshot was taken */
    cygm_alarm_kind_t alarm_test_of;  /* the kind a running test imitates, NONE otherwise */
} cygm_snapshot_t;

/* Lock-free read of the change counter. */
uint32_t cygm_snapshot_seq(void);

/* Copy the current state. Never blocks longer than 2 ms; on lock failure returns false and leaves
 * *out untouched so the caller keeps drawing the previous snapshot. */
bool cygm_get_snapshot(cygm_snapshot_t *out);

/* Copy up to max points covering the last window_s seconds into out, oldest first. Returns the
 * count. Gaps are points with mgdl == 0. May take a few milliseconds for a long window. */
size_t cygm_history_copy(cygm_point_t *out, size_t max, uint32_t window_s);

/* Commands. All return immediately. */
void cygm_fetch_now(void);                    /* ask for a glucose fetch outside the schedule */
void cygm_note_user_activity(void);           /* someone touched the screen (for the unattended alarm stand-down) */
void cygm_alarm_ack(void);                    /* stop sounding, keep the condition latched */
void cygm_alarm_snooze(uint32_t seconds);     /* 0 cancels a snooze */
void cygm_set_mmol(bool mmol);               /* display.units_mmol through cygm_setting_set_i() */
void cygm_set_hour24(bool hour24);           /* display.clock_24h through cygm_setting_set_i() */

/* Boot hooks. main.c calls both once the display is up. core_start() comes from
 * core/core_model.c, or is empty in model/model_fake.c when CONFIG_CYGM_MODEL_FAKE is set. */
void core_start(void);   /* starts network and data tasks (track D) */
void ui_start(void);     /* builds the screens and the snapshot-polling timer (track U) */

#ifdef __cplusplus
}
#endif
