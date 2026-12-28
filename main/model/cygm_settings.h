/*
 * The settings service: core-owned NVS behind a typed interface (spec D.1).
 *
 * Rules, all of them load-bearing:
 *  - Pure C data. No LVGL, no FreeRTOS handles.
 *  - The UI reads a RAM cache and stages changes; only the core writes NVS. A set_* call validates
 *    at once and returns; the core applies staged changes within a second and bumps
 *    cygm_settings_seq() (and the snapshot seq) after every applied change.
 *  - Glucose values are mg/dL (CYGM_SF_GLUCOSE); the UI converts for display.
 *  - Wi-Fi networks, provider credentials and the chosen place are not settings: they go through
 *    cygm_ops.h, which tests before it saves.
 *  - This file is a contract, changed only on purpose; every track builds against it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Stable ids, append-only, grouped in reserved ranges so tracks can add rows without colliding.
 * 100 display, 200 place, 300-499 alarm, 500 system, 700 profiles (W2), 800 privacy (W2/W3),
 * 900 integrations (W3+). The numbers are persisted only through export names, never in NVS. */
typedef uint16_t cygm_setting_id_t;

/* The Wave 1 rows (D.1 schema table), by export name. */
enum {
    CYGM_SETTING_DISPLAY_UNITS_MMOL      = 100,   /* display.units_mmol */
    CYGM_SETTING_DISPLAY_CLOCK_24H       = 101,   /* display.clock_24h */
    CYGM_SETTING_DISPLAY_DATE_DMY        = 102,   /* display.date_dmy */
    CYGM_SETTING_DISPLAY_TEMP_C          = 103,   /* display.temp_c */
    CYGM_SETTING_DISPLAY_HOME_LAYOUT     = 104,   /* display.home_layout */
    CYGM_SETTING_DISPLAY_CHART_RANGE     = 105,   /* display.chart_range */
    CYGM_SETTING_DISPLAY_BRIGHTNESS      = 106,   /* display.brightness */
    CYGM_SETTING_DISPLAY_FLIP            = 107,   /* display.flip: 1 Standard (rotation 270, factory), 0 Turned over */
    CYGM_SETTING_DISPLAY_NIGHT           = 108,   /* display.night: 1 while night mode is on (home shows the reading alone,
                                                     dimmed, at the night brightness); kept across a restart */
    CYGM_SETTING_DISPLAY_NIGHT_BRIGHTNESS = 109,  /* display.night_brightness: the panel level in night mode, 5..100 %, 15 */
    CYGM_SETTING_DISPLAY_NIGHT_COLOR     = 110,   /* display.night_color: the reading's colour in night mode (ui_night_rules.h):
                                                     0 Zone (the zone colour, dimmed), 1 Red, 2 Amber, 3 Green, 4 Blue, 5 White */

    CYGM_SETTING_PLACE_TIMEZONE          = 200,   /* place.timezone */
    CYGM_SETTING_PLACE_WEATHER_MIN       = 201,   /* place.weather_min */
    CYGM_SETTING_PLACE_NAME              = 202,   /* place.name */

    CYGM_SETTING_ALARM_URGENT_LOW_MGDL   = 300,   /* alarm.urgent_low.mgdl */
    CYGM_SETTING_ALARM_URGENT_LOW_TONE   = 301,   /* alarm.urgent_low.tone */
    CYGM_SETTING_ALARM_LOW_ON            = 310,   /* alarm.low.on */
    CYGM_SETTING_ALARM_LOW_MGDL          = 311,   /* alarm.low.mgdl */
    CYGM_SETTING_ALARM_LOW_SOUND         = 312,   /* alarm.low.sound */
    CYGM_SETTING_ALARM_LOW_TONE          = 313,   /* alarm.low.tone */
    CYGM_SETTING_ALARM_LOW_VOLUME        = 314,   /* alarm.low.volume */
    CYGM_SETTING_ALARM_LOW_KEEP          = 315,   /* alarm.low.keep */
    CYGM_SETTING_ALARM_LOW_FLASH         = 316,   /* alarm.low.flash */
    CYGM_SETTING_ALARM_HIGH_ON           = 320,   /* alarm.high.on */
    CYGM_SETTING_ALARM_HIGH_MGDL         = 321,   /* alarm.high.mgdl */
    CYGM_SETTING_ALARM_HIGH_SOUND        = 322,   /* alarm.high.sound */
    CYGM_SETTING_ALARM_HIGH_TONE         = 323,   /* alarm.high.tone */
    CYGM_SETTING_ALARM_HIGH_VOLUME       = 324,   /* alarm.high.volume */
    CYGM_SETTING_ALARM_HIGH_KEEP         = 325,   /* alarm.high.keep */
    CYGM_SETTING_ALARM_HIGH_FLASH        = 326,   /* alarm.high.flash */
    CYGM_SETTING_ALARM_URGENT_HIGH_ON    = 330,   /* alarm.urgent_high.on */
    CYGM_SETTING_ALARM_URGENT_HIGH_MGDL  = 331,   /* alarm.urgent_high.mgdl */
    CYGM_SETTING_ALARM_URGENT_HIGH_SOUND = 332,   /* alarm.urgent_high.sound */
    CYGM_SETTING_ALARM_URGENT_HIGH_TONE  = 333,   /* alarm.urgent_high.tone */
    CYGM_SETTING_ALARM_URGENT_HIGH_VOLUME = 334,  /* alarm.urgent_high.volume */
    CYGM_SETTING_ALARM_URGENT_HIGH_KEEP  = 335,   /* alarm.urgent_high.keep */
    CYGM_SETTING_ALARM_URGENT_HIGH_FLASH = 336,   /* alarm.urgent_high.flash */
    CYGM_SETTING_ALARM_QUIET_ON          = 340,   /* alarm.quiet.on */
    CYGM_SETTING_ALARM_QUIET_START       = 341,   /* alarm.quiet.start */
    CYGM_SETTING_ALARM_QUIET_END         = 342,   /* alarm.quiet.end */
    CYGM_SETTING_ALARM_SNOOZE_MIN        = 350,   /* alarm.snooze_min */
    CYGM_SETTING_ALARM_ESCALATE_ON       = 360,   /* alarm.escalate.on */
    CYGM_SETTING_ALARM_ESCALATE_STEP_MIN = 361,   /* alarm.escalate.step_min */
    CYGM_SETTING_ALARM_ESCALATE_MAX      = 362,   /* alarm.escalate.max */
    CYGM_SETTING_ALARM_REPEAT_AFTER_MIN  = 370,   /* alarm.repeat_after_min */
    CYGM_SETTING_ALARM_GAP_ON            = 380,   /* alarm.gap.on */
    CYGM_SETTING_ALARM_GAP_MIN           = 381,   /* alarm.gap.min */
    CYGM_SETTING_ALARM_GAP_TONE          = 382,   /* alarm.gap.tone */
    CYGM_SETTING_ALARM_GAP_VOLUME        = 383,   /* alarm.gap.volume */
    CYGM_SETTING_ALARM_GAP_NIGHT_AUDIBLE_MIN = 384, /* alarm.gap.night_audible_min */
    CYGM_SETTING_ALARM_PREDICT_ON        = 390,   /* alarm.predict.on */
    CYGM_SETTING_ALARM_PREDICT_HORIZON   = 391,   /* alarm.predict.horizon */
    CYGM_SETTING_ALARM_PREDICT_SOUND     = 392,   /* alarm.predict.sound: its own, no longer Low's */
    CYGM_SETTING_ALARM_PREDICT_TONE      = 393,   /* alarm.predict.tone */
    CYGM_SETTING_ALARM_PREDICT_VOLUME    = 394,   /* alarm.predict.volume */
    CYGM_SETTING_ALARM_RATE_ON           = 400,   /* alarm.rate.on */
    CYGM_SETTING_ALARM_RATE_X10          = 401,   /* alarm.rate.x10 */
    CYGM_SETTING_ALARM_UNATTENDED_ON     = 410,   /* alarm.unattended.on */

    CYGM_SETTING_SYSTEM_SETUP_STEP       = 500,   /* system.setup_step */
    CYGM_SETTING_SYSTEM_DISCLAIMER_OK    = 501,   /* system.disclaimer_ok */
    CYGM_SETTING_SYSTEM_SEEN_VERSION     = 502,   /* system.seen_version */
    CYGM_SETTING_SYSTEM_VOICE_VOLUME     = 503,   /* system.voice_volume: the spoken weather's level, 10 to 100 percent */
    CYGM_SETTING_SYSTEM_BETA_UPDATES     = 504,   /* system.beta_updates: a manual update check may also read the beta channel */
    CYGM_SETTING_SYSTEM_SD_LOGGING       = 505,   /* system.sd_logging: save every reading to the memory card when one is fitted */
};

typedef enum { CYGM_ST_BOOL, CYGM_ST_INT, CYGM_ST_ENUM, CYGM_ST_STR } cygm_setting_type_t;

enum {                         /* descriptor flags */
    CYGM_SF_SAFETY   = 1 << 0, /* validated by an engine invariant as well as the range */
    CYGM_SF_LOCKABLE = 1 << 1, /* refused while the settings lock (W2) is on */
    CYGM_SF_READONLY = 1 << 2, /* shown, set only by the core (location name, sync time) */
    CYGM_SF_EXPORT   = 1 << 3, /* included in the export file */
    CYGM_SF_GLUCOSE  = 1 << 4, /* value is mg/dL; the UI shows it in the user's unit */
    CYGM_SF_MINUTES  = 1 << 5, /* value is minutes of day; the UI shows a time */
};

typedef struct {
    const char *name;        /* stable export name, e.g. "alarm.low.mgdl" */
    uint8_t     type;        /* cygm_setting_type_t */
    uint8_t     flags;
    int32_t     min, max, def, step;   /* ints, enums (index range), bools (0..1) */
    uint16_t    max_len;     /* strings, excluding the NUL */
} cygm_setting_desc_t;

typedef enum {
    CYGM_SET_OK = 0, CYGM_SET_BAD_ID, CYGM_SET_RANGE, CYGM_SET_READONLY,
    CYGM_SET_LOCKED, CYGM_SET_BUSY,   /* staging full; retry next tick */
} cygm_set_err_t;

typedef struct {               /* the last applied change, for the toast and Undo */
    cygm_setting_id_t id;
    int32_t old_i, new_i;      /* ints; strings report only that they changed */
    uint8_t origin;            /* 0 screen, 1 console, 2 web (W3), 3 import (W3), 4 profile (W2) */
    uint32_t seq;
    bool    saved;             /* false: NVS write failed, the cache kept the old value */
} cygm_setting_change_t;

const cygm_setting_desc_t *cygm_setting_desc(cygm_setting_id_t id);   /* NULL if unknown */
uint32_t cygm_settings_seq(void);                    /* lock-free; bumps after every applied change */
bool cygm_setting_get_i(cygm_setting_id_t id, int32_t *out);         /* cache; <= 2 ms; false on lock miss */
bool cygm_setting_get_s(cygm_setting_id_t id, char *out, size_t n);
cygm_set_err_t cygm_setting_set_i(cygm_setting_id_t id, int32_t v);  /* validates now, stages, returns */
cygm_set_err_t cygm_setting_set_s(cygm_setting_id_t id, const char *v);
cygm_set_err_t cygm_settings_set_group(const cygm_setting_id_t *ids, const int32_t *vals, size_t n);
                                                     /* all or none, one seq bump (start + end of a window) */
void cygm_settings_restore_defaults(uint32_t group_mask);          /* W2 */
bool cygm_setting_last_change(cygm_setting_change_t *out);
size_t cygm_settings_export(char *buf, size_t n);    /* JSON {"schema":2,...}; no secrets exist in settings */

#ifdef __cplusplus
}
#endif
