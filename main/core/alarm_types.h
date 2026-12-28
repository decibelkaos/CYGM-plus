/*
 * Alarm settings as stored in NVS, shared by the NVS layer and the alarm engine.
 *
 * Pure C: no ESP-IDF headers, so the alarm engine and its host tests use the same
 * definitions as the firmware. The two structs below are NVS blobs written by the shipped
 * firmware (keys "cgm_alarms" and "alarm_ext"); their layouts must not change.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ALARM_TONE_BEEP_1 = 0,
    ALARM_TONE_BEEP_2,
    ALARM_TONE_BEEP_3,
    ALARM_TONE_CHIME,
    ALARM_TONE_TWINKLE,
    ALARM_TONE_FUR_ELISE,
    ALARM_TONE_DIXIE_HORN,
    ALARM_TONE_SAINTS,
    ALARM_TONE_SIREN,
    ALARM_TONE_ASCENDING,
    ALARM_TONE_DOORBELL,
    ALARM_TONE_BIG_BEN,
    // Indices below are persisted in NVS (alarm_config_t.tone and the
    // extension blob's gap_tone), so tones may only ever be APPENDED here.
    // Reordering or removing one silently repoints every saved alarm.
    ALARM_TONE_HEARTBEAT,
    ALARM_TONE_MARIMBA,
    ALARM_TONE_HARP,
    ALARM_TONE_SONAR,
    ALARM_TONE_CUCKOO,
    ALARM_TONE_TRILL,
    ALARM_TONE_SOS,
    ALARM_TONE_TRAIN,
    ALARM_TONE_PAGER,
    ALARM_TONE_SWEEP,
    ALARM_TONE_KLAXON,
    ALARM_TONE_RAPID_PULSE,
    ALARM_TONE_RANDOM,        // Generated fresh on every play — never the same twice
    ALARM_TONE_CHURCH_BELL,
    ALARM_TONE_XYLOPHONE,
    ALARM_TONE_ALERT_TRIPLE,
    ALARM_TONE_COUNT
} alarm_tone_t;

typedef struct {
    bool enabled;              // Alarm enabled/disabled
    int threshold;             // Glucose threshold (mg/dL)
    uint32_t text_color;       // RGB hex color for glucose text (0xRRGGBB)
    bool audio_enabled;        // Audio alert enabled
    bool visual_enabled;       // Visual alert enabled
    bool led_enabled;          // LED flash during alarm (default: true)
    alarm_tone_t tone;         // Alarm tone selection
    uint8_t volume;            // Volume (0-100)
    bool audio_repeat;         // Repeat audio until dismissed (true) or play once (false)
} alarm_config_t;

typedef struct {
    alarm_config_t high_alarm;     // High alarm (urgent)
    alarm_config_t high_warning;   // High warning (precautionary)
    alarm_config_t low_warning;    // Low warning (precautionary)
    alarm_config_t low_alarm;      // Low alarm (urgent)
} cgm_alarms_t;

// ==================== Versioned Alarm Extension Blob ====================
//
// Quiet hours, escalating volume, the data-gap watchdog and the predictive/rate
// alerts. Kept in their OWN NVS blob rather than inside cgm_alarms_t, because
// that loader rejects any size mismatch and falls back to factory defaults.
//
// LAYOUT IS FROZEN. Fields may only be APPENDED (consume `reserved` from the
// front); never reorder, resize or remove one. Packed and byte-sized behind a
// leading uint16 pair so the on-flash layout cannot drift between builds.
#define CYGM_ALARM_EXT_VERSION   1
#define CYGM_ALARM_EXT_NVS_KEY   "alarm_ext"   // <= 15 chars (NVS key limit)

// Per-tier "keep sounding" bits for persistent_mask. A set bit means that tier
// ignores both stand-downs: the three-minute tone cap and the thirty-minute
// unattended auto-snooze. The urgent low is always persistent (decision G3,
// 2026-11-05), so CYGM_PERSIST_LOW_ALARM and urgent_low_not_persist are never
// read; both stay because the layout is frozen.
#define CYGM_PERSIST_HIGH_ALARM    0x01
#define CYGM_PERSIST_HIGH_WARNING  0x02
#define CYGM_PERSIST_LOW_WARNING   0x04
#define CYGM_PERSIST_LOW_ALARM     0x08

typedef struct __attribute__((packed)) {
    uint16_t version;              // +0   CYGM_ALARM_EXT_VERSION at write time
    uint16_t size;                 // +2   sizeof(cygm_alarm_ext_t) at write time
    /* ---- v1 fields — FROZEN ---- */
    uint8_t  quiet_enabled;        // +4   0/1            default 0 (opt-in)
    uint8_t  quiet_start_hour;     // +5   0-23           default 22
    uint8_t  quiet_start_min;      // +6   0-59           default 0
    uint8_t  quiet_end_hour;       // +7   0-23           default 7
    uint8_t  quiet_end_min;        // +8   0-59           default 0
    uint8_t  escalate_enabled;     // +9   0/1            default 1
    uint8_t  escalate_step_min;    // +10  1-30 minutes   default 3
    uint8_t  escalate_max_volume;  // +11  10-100 percent default 100
    uint8_t  gap_enabled;          // +12  0/1            default 1
    uint8_t  gap_minutes;          // +13  10-60 minutes  default 20
    uint8_t  gap_tone;             // +14  alarm_tone_t   default 9 (ascending)
    uint8_t  gap_volume;           // +15  0-100 percent  default 70
    uint8_t  predict_enabled;      // +16  0/1            default 1
    uint8_t  predict_horizon_min;  // +17  5-45 minutes   default 20
    uint8_t  rate_enabled;         // +18  0/1            default 0 (opt-in)
    uint8_t  rate_threshold_x10;   // +19  10-60 = mg/dL per minute x10, default 30
    uint8_t  suppress_min;         // +20  5-120 minutes  default 30
    uint8_t  snooze_default_min;   // +21  5-120 minutes  default 30
    uint8_t  urgent_low_floor;     // +22  40-90 mg/dL    default 55 (an urgent low above 90 is low_alarm's threshold)
    /* ---- appended (zero default keeps older blobs on shipped behavior) ---- */
    uint8_t  auto_snooze_disabled; // +23  0/1            default 0 (unattended auto-snooze ON)
    uint8_t  persistent_mask;      // +24  CYGM_PERSIST_* bits, default 0 (every tier caps)
    uint8_t  urgent_low_not_persist; // +25 IGNORED by decision G3 (2026-11-05): the engine never
                                     //     reads it; the urgent low always keeps sounding
    uint8_t  gap_night_audible_min;  // +26 0 or 20-120 minutes of missing data after which the gap
                                     //     alert sounds inside quiet hours; 0 keeps it visual there;
                                     //     default 30 (a zero-filled older blob reads 0)
    // Predicted low's own sound (2.0.36). Until then it played Low's; a blob written before
    // holds 0 in all three, and cygm_alarm_ext_adopt_predict() copies Low's sound in once.
    uint8_t  predict_muted;        // +27  0/1            default 0 (stored inverted: zero sounds)
    uint8_t  predict_tone;         // +28  alarm_tone_t   default 3 (chime, as Low)
    uint8_t  predict_volume;       // +29  10-100 percent default 60; 0 = not yet adopted
    uint8_t  reserved[2];          // +30..+31 zero-filled — consume from the front
} cygm_alarm_ext_t;                // 32 bytes

_Static_assert(sizeof(cygm_alarm_ext_t) == 32,
               "cygm_alarm_ext_t layout is frozen at 32 bytes — append into reserved[]");

// Factory defaults. Defined in alarm_engine.c (the engine owns the policy) so the NVS
// layer, the engine and its tests share one source of truth.
void cygm_alarm_ext_defaults(cygm_alarm_ext_t *ext);
void cygm_alarm_settings_defaults(cgm_alarms_t *alarms);

// A blob written before Predicted low had its own sound (predict_volume 0) takes Low's sound,
// tone and volume, so an update changes nothing it plays. True when it changed ext; the caller
// saves the blob so this happens once.
bool cygm_alarm_ext_adopt_predict(cygm_alarm_ext_t *ext, const cgm_alarms_t *alarms);

// What a stored blob is overlaid on when loading: the defaults with Predicted low's sound left at 0,
// so a unit with no blob, or one too short to hold it, adopts Low's sound instead of the factory one.
void cygm_alarm_ext_load_base(cygm_alarm_ext_t *ext);

#ifdef __cplusplus
}
#endif
