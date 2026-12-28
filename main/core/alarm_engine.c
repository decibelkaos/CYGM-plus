/*
 * Alarm engine, ported from the shipped firmware (main.c: check_glucose_alarms, trigger_alarm,
 * the audio repeat timer, the visual pulse timer, alarm_snooze_and_close, the disarm handler,
 * check_data_gap_alert and check_predictive_alerts). Every timer became a branch of ae_tick() and
 * every clock became an argument.
 *
 * Deliberate differences from the shipped rules: the snooze deadline is monotonic, not
 * wall-clock, so an SNTP step cannot lengthen or cut short a snooze; and decisions G1-G5
 * (2026-11-05): the urgent low survives stale data as "data lost while low", dismiss and snooze
 * on it are timed pauses, it never reads the Keep Sounding flag, and the data-gap alert repeats
 * every 10 min with its own night rule. docs/development/ENGINE_BACKPORT_2.8.md maps each one.
 */
#include "alarm_engine.h"

#include <string.h>

#include "alarm_output.h"
#include "esp_log.h"

static const char *TAG = "ALARM";

#define ESCALATE_STEP_PCT 15

/* ---------- Settings ---------- */

void cygm_alarm_ext_defaults(cygm_alarm_ext_t *ext)
{
    if (ext == NULL) return;
    memset(ext, 0, sizeof(*ext));
    ext->version             = CYGM_ALARM_EXT_VERSION;
    ext->size                = (uint16_t)sizeof(cygm_alarm_ext_t);
    ext->quiet_enabled       = 0;    // opt-in: silence is never the default
    ext->quiet_start_hour    = 22;
    ext->quiet_start_min     = 0;
    ext->quiet_end_hour      = 7;
    ext->quiet_end_min       = 0;
    ext->escalate_enabled    = 1;
    ext->escalate_step_min   = 3;
    ext->escalate_max_volume = 100;
    ext->gap_enabled         = 1;
    ext->gap_minutes         = 20;   // warns well before the 30-min stale cutoff
    ext->gap_tone            = (uint8_t)ALARM_TONE_ASCENDING;  // distinct from every threshold default
    ext->gap_volume          = 70;
    ext->predict_enabled     = 1;
    ext->predict_horizon_min = 20;
    ext->rate_enabled        = 0;    // opt-in: noisy on real sensor data
    ext->rate_threshold_x10  = 30;   // 3.0 mg/dL per minute
    ext->suppress_min        = 30;
    ext->snooze_default_min  = 30;
    ext->urgent_low_floor    = 55;
    ext->auto_snooze_disabled = 0;  // stored inverted so zero-filled old blobs stay ON
    ext->persistent_mask      = 0;  // opt-in per tier: an endless alarm is a choice
    ext->urgent_low_not_persist = 0;  // never read (G3); zero keeps the byte as older builds wrote it
    ext->gap_night_audible_min  = AE_GAP_NIGHT_DEFAULT_MIN;  // a night outage sounds after 30 min (G5)
    ext->predict_muted          = 0;
    ext->predict_tone           = (uint8_t)ALARM_TONE_CHIME;
    ext->predict_volume         = AE_PREDICT_DEFAULT_VOLUME;
}

void cygm_alarm_ext_load_base(cygm_alarm_ext_t *ext)
{
    if (ext == NULL) return;
    cygm_alarm_ext_defaults(ext);
    ext->predict_muted = ext->predict_tone = ext->predict_volume = 0;
}

bool cygm_alarm_ext_adopt_predict(cygm_alarm_ext_t *ext, const cgm_alarms_t *alarms)
{
    if (ext == NULL || alarms == NULL || ext->predict_volume != 0) return false;
    const alarm_config_t *low = &alarms->low_warning;
    ext->predict_muted  = low->audio_enabled ? 0 : 1;
    ext->predict_tone   = (unsigned)low->tone < (unsigned)ALARM_TONE_COUNT ? (uint8_t)low->tone
                                                                         : (uint8_t)ALARM_TONE_CHIME;
    ext->predict_volume = (low->volume >= 10 && low->volume <= 100) ? low->volume : AE_PREDICT_DEFAULT_VOLUME;
    return true;
}

static void tier_defaults(alarm_config_t *c, int threshold, uint32_t color, alarm_tone_t tone,
                          uint8_t volume)
{
    c->enabled = true;
    c->threshold = threshold;
    c->text_color = color;
    c->audio_enabled = true;
    c->visual_enabled = true;
    c->led_enabled = true;
    c->tone = tone;
    c->volume = volume;
    c->audio_repeat = true;   // Every tier repeats until answered
}

void cygm_alarm_settings_defaults(cgm_alarms_t *a)
{
    if (a == NULL) return;
    memset(a, 0, sizeof(*a));
    tier_defaults(&a->high_alarm,   250, 0xFF3333, ALARM_TONE_BEEP_3, 80);
    tier_defaults(&a->high_warning, 180, 0xFFAA00, ALARM_TONE_CHIME,  60);
    tier_defaults(&a->low_warning,   80, 0xFFAA00, ALARM_TONE_CHIME,  60);
    tier_defaults(&a->low_alarm,     55, 0xFF3333, ALARM_TONE_BEEP_3, 80);
}

void ae_init(alarm_engine_t *e, const cgm_alarms_t *alarms, const cygm_alarm_ext_t *ext)
{
    memset(e, 0, sizeof(*e));
    ae_set_settings(e, alarms, ext);
}

static void settings_reach_standing_alarm(alarm_engine_t *e);

void ae_set_settings(alarm_engine_t *e, const cgm_alarms_t *alarms, const cygm_alarm_ext_t *ext)
{
    if (alarms) e->alarms = *alarms; else cygm_alarm_settings_defaults(&e->alarms);
    if (ext) e->ext = *ext; else cygm_alarm_ext_defaults(&e->ext);
    settings_reach_standing_alarm(e);
}

/* ---------- Policy helpers ---------- */

// The configured safety floor, validated. The threshold slider reaches below it,
// so it is a floor on the user's own low-alarm threshold as well as the value
// that applies when the tier is switched off.
static int urgent_low_floor_mgdl(const alarm_engine_t *e)
{
    int floor_mgdl = e->ext.urgent_low_floor;
    if (floor_mgdl < 40 || floor_mgdl > 90) floor_mgdl = 55;
    return floor_mgdl;
}

int ae_urgent_low_threshold(const alarm_engine_t *e)
{
    int floor_mgdl = urgent_low_floor_mgdl(e);
    if (!e->alarms.low_alarm.enabled) return floor_mgdl;
    int thr = e->alarms.low_alarm.threshold;
    return (thr > floor_mgdl) ? thr : floor_mgdl;
}

static int clamp_or(int v, int lo, int hi, int fallback)
{
    return (v < lo || v > hi) ? fallback : v;
}

static int snooze_default_ms(const alarm_engine_t *e)
{
    return clamp_or(e->ext.snooze_default_min, 5, 120, 30) * 60000;
}

static int suppress_ms(const alarm_engine_t *e)
{
    return clamp_or(e->ext.suppress_min, 5, 120, 30) * 60000;
}

// Whether the alarm sounding right now is set to keep sounding: no three-minute
// tone cap and no thirty-minute unattended stand-down. The urgent low always is
// (G3): it keys on the tier as well as the reading, so the core withdrawing the
// data at 30 min cannot hand it the cap, and urgent_low_not_persist is ignored by
// decision. CYGM_PERSIST_LOW_ALARM is therefore never consulted.
static bool is_persistent(const alarm_engine_t *e)
{
    if (e->state == AE_TIER_LOW_ALARM ||
        (e->data_valid && e->mgdl > 0 && e->mgdl <= ae_urgent_low_threshold(e))) {
        return true;
    }
    uint8_t bit = 0;
    switch (e->state) {
    case AE_TIER_HIGH_ALARM:   bit = CYGM_PERSIST_HIGH_ALARM;   break;
    case AE_TIER_HIGH_WARNING: bit = CYGM_PERSIST_HIGH_WARNING; break;
    case AE_TIER_LOW_WARNING:  bit = CYGM_PERSIST_LOW_WARNING;  break;
    case AE_TIER_LOW_ALARM:    bit = CYGM_PERSIST_LOW_ALARM;    break;
    default: return false;
    }
    return (e->ext.persistent_mask & bit) != 0;
}

// Quiet hours. The window may wrap midnight. False while the clock is unsynced:
// a device that booted to 1970 must never mute itself.
static bool quiet_hours_active(const alarm_engine_t *e, const ae_clock_t *c)
{
    if (!e->ext.quiet_enabled) return false;
    if (c->local_min < 0) return false;
    int cur   = c->local_min;
    int start = e->ext.quiet_start_hour * 60 + e->ext.quiet_start_min;
    int end   = e->ext.quiet_end_hour   * 60 + e->ext.quiet_end_min;
    if (start == end) return false;                    // zero-length window = off
    if (start < end)  return (cur >= start && cur < end);
    return (cur >= start || cur < end);                // wraps midnight
}

// Urgent low is pinned at full volume; otherwise the configured level steps up
// while the alert stays unacknowledged.
static uint8_t current_volume(const alarm_engine_t *e, int64_t now_ms)
{
    if (e->audio_urgent) return 100;
    int vol = e->audio_base_volume;
    if (e->ext.escalate_enabled && e->audio_on) {
        int step_min = clamp_or(e->ext.escalate_step_min, 1, 30, 3);
        int64_t elapsed_min = (now_ms - e->audio_start_ms) / 60000;
        int steps = (int)(elapsed_min / step_min);
        if (steps > 0) {
            int cap = clamp_or(e->ext.escalate_max_volume, 10, 100, 100);
            vol += steps * ESCALATE_STEP_PCT;
            if (vol > cap) vol = cap;
        }
    }
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    return (uint8_t)vol;
}

static const alarm_config_t *tier_config(const alarm_engine_t *e, ae_tier_t t)
{
    switch (t) {
    case AE_TIER_HIGH_ALARM:   return &e->alarms.high_alarm;
    case AE_TIER_HIGH_WARNING: return &e->alarms.high_warning;
    case AE_TIER_LOW_WARNING:  return &e->alarms.low_warning;
    case AE_TIER_LOW_ALARM:    return &e->alarms.low_alarm;
    default: return NULL;
    }
}

static const char *tier_name(ae_tier_t t)
{
    switch (t) {
    case AE_TIER_HIGH_ALARM:   return "High Alarm";
    case AE_TIER_HIGH_WARNING: return "High Warning";
    case AE_TIER_LOW_WARNING:  return "Low Warning";
    case AE_TIER_LOW_ALARM:    return "Low Alarm";
    default: return "None";
    }
}

// Severity order of the four tiers. A snooze silences its own tier and anything
// below it; crossing into a higher one is a new event and must be heard.
static int tier_rank(ae_tier_t t)
{
    switch (t) {
    case AE_TIER_LOW_ALARM:    return 3;   // urgent, non-disableable
    case AE_TIER_HIGH_ALARM:   return 2;
    case AE_TIER_HIGH_WARNING:
    case AE_TIER_LOW_WARNING:  return 1;
    default:                   return 0;
    }
}

static void clear_snooze(alarm_engine_t *e)
{
    e->snooze_until_ms = 0;
    e->snooze_state = AE_TIER_NONE;
}

static bool snooze_live(const alarm_engine_t *e, int64_t now_ms)
{
    return e->snooze_until_ms > 0 && now_ms < e->snooze_until_ms;
}

/* ---------- Sound and takeover ---------- */

static void audio_stop(alarm_engine_t *e)
{
    if (e->audio_on) alarm_output_silence();
    e->audio_on = false;
    e->audio_urgent = false;
}

static void audio_play_now(alarm_engine_t *e, int64_t now_ms)
{
    uint8_t vol = current_volume(e, now_ms);
    alarm_output_play(e->audio_tone, vol);
    e->audio_last_play_ms = now_ms;
    if (!e->audio_repeat) {
        e->audio_on = false;   // one shot: played, done
    }
}

static void alarm_audio_begin(alarm_engine_t *e, const alarm_config_t *cfg, bool urgent, int64_t now_ms)
{
    if (cfg == NULL) return;
    if (!cfg->audio_enabled && !urgent) return;   // urgent low ignores the per-alarm mute

    audio_stop(e);
    e->audio_on = true;
    e->audio_urgent = urgent;
    e->audio_tone = (uint8_t)cfg->tone;
    e->audio_base_volume = cfg->volume;
    e->audio_repeat = urgent || cfg->audio_repeat;   // a one-shot urgent low would be an auto-cancel
    e->audio_start_ms = now_ms;

    // A tone starting is always a fresh three-minute window, whether this is a
    // new alarm or the re-arm after a cap.
    e->capped = false;
    e->cap_readings = 0;

    ESP_LOGI(TAG, "Alarm tone %d at volume %d%%%s", cfg->tone, urgent ? 100 : cfg->volume,
             urgent ? " URGENT" : "");
    audio_play_now(e, now_ms);
}

static void visual_start(alarm_engine_t *e, bool led, int64_t now_ms)
{
    if (e->visual_on) return;   // already up: the unattended clock keeps running
    e->visual_on = true;
    e->shown_state = e->state;
    e->shown_ms = now_ms;
    alarm_output_visual(true, led);
}

// Every teardown path returns the engine to plain glucose alerting; a lingering
// advisory kind would mis-label or mis-gate the next alarm.
static void visual_stop(alarm_engine_t *e)
{
    if (e->visual_on) alarm_output_visual(false, false);
    e->visual_on = false;
    e->kind = AE_ALERT_GLUCOSE;
}

static const char *kind_name(cygm_alarm_kind_t k)
{
    static const char *const n[] = {"none", "urgent_low", "low", "high", "urgent_high", "predicted_low",
                                    "data_gap", "data_lost_low", "test", "rate_rise", "rate_fall"};
    return ((unsigned)k < sizeof(n) / sizeof(n[0])) ? n[k] : "?";
}

// The test alert drives the outputs itself and touches no other engine field.
static void test_stop(alarm_engine_t *e, const char *reason)
{
    if (!e->test_on) return;
    alarm_output_silence();
    alarm_output_visual(false, false);
    e->test_on = false;
    e->test_of = CYGM_ALARM_NONE;
    ESP_LOGW(TAG, "ALARM TEST stop %s", reason);
}

static void trigger_alarm(alarm_engine_t *e, ae_tier_t state, const ae_clock_t *c)
{
    const alarm_config_t *cfg = tier_config(e, state);
    if (cfg == NULL) return;
    test_stop(e, "real alarm");

    // A real threshold alarm outranks any advisory already on screen, and a tier
    // change must rebuild too.
    if (e->kind != AE_ALERT_GLUCOSE || (e->visual_on && e->shown_state != state)) {
        visual_stop(e);
        audio_stop(e);
    }

    // The urgent low tier is non-disableable: it ignores snooze, quiet hours,
    // the per-alarm audio and visual toggles and the configured volume.
    bool urgent = (state == AE_TIER_LOW_ALARM);
    int effective_threshold = urgent ? ae_urgent_low_threshold(e) : cfg->threshold;
    ESP_LOGW(TAG, "ALARM TRIGGERED: %s (threshold: %d mg/dL, glucose %d)", tier_name(state),
             effective_threshold, e->mgdl);

    if (!urgent && snooze_live(e, c->mono_ms)) {
        ESP_LOGI(TAG, "Alarm snoozed, %d s left", (int)((e->snooze_until_ms - c->mono_ms) / 1000));
        return;
    }

    bool quiet = !urgent && quiet_hours_active(e, c);
    if (quiet) ESP_LOGI(TAG, "Quiet hours: %s is visual only", tier_name(state));

    e->kind = AE_ALERT_GLUCOSE;

    if ((cfg->audio_enabled || urgent) && !e->acknowledged && !quiet) {
        alarm_audio_begin(e, cfg, urgent, c->mono_ms);
    }
    if ((cfg->visual_enabled || urgent) && !e->acknowledged) {
        visual_start(e, cfg->led_enabled, c->mono_ms);
    }
}

/* ---------- Threshold check ---------- */

static ae_tier_t tier_for(const alarm_engine_t *e, int g)
{
    const cgm_alarms_t *a = &e->alarms;
    ae_tier_t s = AE_TIER_NONE;
    if (a->high_alarm.enabled && g >= a->high_alarm.threshold) {
        s = AE_TIER_HIGH_ALARM;
    } else if (a->low_alarm.enabled && g <= a->low_alarm.threshold) {
        s = AE_TIER_LOW_ALARM;
    } else if (a->high_warning.enabled && g >= a->high_warning.threshold) {
        s = AE_TIER_HIGH_WARNING;
    } else if (a->low_warning.enabled && g <= a->low_warning.threshold) {
        s = AE_TIER_LOW_WARNING;
    }
    // The urgent low floor is evaluated last and independently of the Low Alarm
    // enable flag: switching that tier off must not delete the tier that cannot be
    // turned off.
    if (g <= ae_urgent_low_threshold(e)) s = AE_TIER_LOW_ALARM;
    return s;
}

// Under a live snooze only a tier that broke through it can have a takeover or tone
// up (the urgent low, which keeps the snooze it broke). When the glucose leaves that
// tier, for range or for a tier the snooze covers, its outputs end with it.
static void end_breakthrough(alarm_engine_t *e, ae_tier_t was, int g)
{
    if (e->kind != AE_ALERT_GLUCOSE || (!e->visual_on && !e->audio_on)) return;
    ESP_LOGI(TAG, "%s no longer stands (glucose=%d): its takeover and tone stop", tier_name(was), g);
    visual_stop(e);
    audio_stop(e);
    e->capped = false;
    e->cap_readings = 0;
}

static void check_glucose_alarms(alarm_engine_t *e, int g, const ae_clock_t *c)
{
    if (!e->data_valid) return;
    const int64_t now = c->mono_ms;

    // Count readings while the tone is capped. Only every second one re-arms it.
    bool rearm_audio = false;
    if (e->capped) {
        e->cap_readings++;
        if (e->cap_readings >= AE_ALARM_AUDIO_REARM_READINGS) {
            e->capped = false;
            e->cap_readings = 0;
            rearm_audio = true;
        } else {
            ESP_LOGI(TAG, "Alarm tone capped: %d of %d readings before it sounds again",
                     e->cap_readings, AE_ALARM_AUDIO_REARM_READINGS);
        }
    }

    ae_tier_t new_state = tier_for(e, g);

    // The urgent low breaks through an active snooze, and so does entry into any
    // tier more severe than the one the snooze was taken on.
    bool urgent_low = (new_state == AE_TIER_LOW_ALARM);
    bool escalated = tier_rank(new_state) > tier_rank(e->snooze_state);

    if (e->snooze_until_ms > 0) {
        // A snooze armed without a tier of its own takes the standing one.
        if (e->snooze_state == AE_TIER_NONE && e->state != AE_TIER_NONE) {
            e->snooze_state = e->state;
            escalated = tier_rank(new_state) > tier_rank(e->snooze_state);
        }

        if (now < e->snooze_until_ms && !urgent_low && !escalated) {
            // Still snoozed. Keep tracking the tier anyway, so recovery then
            // re-crash is a state change and not swallowed.
            ae_tier_t was = e->state;
            e->state = new_state;
            if (was != new_state) end_breakthrough(e, was, g);
            // A pause of the urgent low lasts only while it stands: left armed it would
            // silence every other tier (all rank below it) for the rest of the window.
            if (new_state == AE_TIER_NONE && e->snooze_state == AE_TIER_LOW_ALARM) {
                ESP_LOGI(TAG, "Glucose back in range (%d), urgent-low pause ended", g);
                clear_snooze(e);
                e->acknowledged = false;
            }
            return;
        } else if (now < e->snooze_until_ms) {
            // Urgent low or an escalation during a snooze: sound it on ENTRY into
            // the tier only, so the snooze still damps repeats of the same alarm.
            if (e->state != new_state) {
                ESP_LOGW(TAG, "%s overrides active snooze (glucose=%d, snoozed on tier %d)",
                         urgent_low ? "Urgent low" : "Alarm escalation", g, (int)e->snooze_state);
                // trigger_alarm() exempts only the urgent low from the snooze, so an
                // escalation has to retire the snooze it outranks.
                if (!urgent_low) clear_snooze(e);
                e->state = new_state;
                e->acknowledged = false;
                trigger_alarm(e, new_state, c);
            }
            return;
        } else if (new_state != AE_TIER_NONE) {
            ESP_LOGI(TAG, "Snooze expired, re-triggering (state %d)", new_state);
            clear_snooze(e);
            e->acknowledged = false;
            e->state = new_state;
            trigger_alarm(e, new_state, c);
            return;
        } else {
            ESP_LOGI(TAG, "Snooze expired, glucose back in range");
            end_breakthrough(e, e->state, g);
            clear_snooze(e);
            e->state = AE_TIER_NONE;
            return;
        }
    }

    // The cap has run its course and the tier has not changed, so the block below
    // would say nothing; sounding it again here is the whole point of capping.
    if (rearm_audio && new_state != AE_TIER_NONE) {
        ESP_LOGW(TAG, "Alarm still active after the quiet period, sounding again (state %d, glucose %d)",
                 new_state, g);
        e->state = new_state;
        e->acknowledged = false;
        trigger_alarm(e, new_state, c);
        return;
    }

    if (new_state != e->state) {
        ESP_LOGI(TAG, "Alarm state changed: %d -> %d", e->state, new_state);
        e->state = new_state;
        e->acknowledged = false;
        if (new_state != AE_TIER_NONE) {
            trigger_alarm(e, new_state, c);
        } else {
            ESP_LOGI(TAG, "Glucose returned to normal range (%d)", g);
            clear_snooze(e);
            e->capped = false;
            e->cap_readings = 0;
            visual_stop(e);
            audio_stop(e);
        }
    }
}

/* ---------- Advisories ---------- */

// Raise a data-gap / predictive / rate alert. Never urgent, and they never touch
// the tier state. `audible` is the caller's quiet-hours answer for this kind.
static bool raise_alert(alarm_engine_t *e, ae_alert_kind_t kind, const alarm_config_t *cfg,
                        bool audible, const ae_clock_t *c)
{
    if (e->visual_on || e->state != AE_TIER_NONE) {
        return false;  // never stack on top of a live alarm
    }
    test_stop(e, "real alarm");
    e->kind = kind;
    visual_start(e, cfg ? cfg->led_enabled : true, c->mono_ms);
    if (cfg != NULL && cfg->audio_enabled && audible) {
        alarm_audio_begin(e, cfg, false, c->mono_ms);
    }
    return true;
}

// The data-gap alert's sound: its own tone and volume, one play per raise.
static void gap_config(const alarm_engine_t *e, alarm_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    uint8_t tone = e->ext.gap_tone;
    if (tone >= (uint8_t)ALARM_TONE_COUNT) tone = (uint8_t)ALARM_TONE_ASCENDING;
    uint8_t vol = e->ext.gap_volume;
    if (vol > 100) vol = 70;
    cfg->enabled = true;
    cfg->audio_enabled = true;
    cfg->visual_enabled = true;
    cfg->led_enabled = true;
    cfg->tone = (alarm_tone_t)tone;
    cfg->volume = vol;
    cfg->audio_repeat = false;
}

// Predicted low's sound: its own switch, tone and volume, repeating until answered as Low's did.
static void predict_config(const alarm_engine_t *e, alarm_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    uint8_t tone = e->ext.predict_tone;
    if (tone >= (uint8_t)ALARM_TONE_COUNT) tone = (uint8_t)ALARM_TONE_CHIME;
    uint8_t vol = e->ext.predict_volume;
    if (vol < 10 || vol > 100) vol = AE_PREDICT_DEFAULT_VOLUME;
    cfg->enabled = true;
    cfg->audio_enabled = !e->ext.predict_muted;
    cfg->visual_enabled = true;
    cfg->led_enabled = true;
    cfg->tone = (alarm_tone_t)tone;
    cfg->volume = vol;
    cfg->audio_repeat = true;
}

// Inside quiet hours the data-gap alert is visual until the data has been missing
// this long (G5); 0 keeps it visual all night.
static bool gap_audible_at_night(const alarm_engine_t *e, int age_min)
{
    int night_min = e->ext.gap_night_audible_min;
    if (night_min == 0) return false;
    night_min = clamp_or(night_min, 20, 120, AE_GAP_NIGHT_DEFAULT_MIN);
    return age_min >= night_min;
}

// Data-gap watchdog (the data-lost ladder). Warns BEFORE the stale cutoffs and never
// changes data_valid. Each raise arms a 10-minute window, so an unanswered alert comes
// back every 10 min; dismissing it arms an hour; a reading clears it all.
static void check_data_gap(alarm_engine_t *e, const ae_clock_t *c)
{
    if (!e->ext.gap_enabled) return;
    if (c->age_min < 0) return;   // nothing received yet

    int gap_min = clamp_or(e->ext.gap_minutes, 10, 60, 20);
    int age_min = c->age_min;
    const int64_t now = c->mono_ms;

    if (age_min < gap_min) {
        if (e->gap_alert_active) {
            e->gap_alert_active = false;
            e->gap_suppress_until_ms = 0;
            if (e->kind == AE_ALERT_DATA_GAP) {
                ESP_LOGI(TAG, "Data gap closed, clearing the gap alert");
                visual_stop(e);
                audio_stop(e);
            }
        }
        return;
    }

    if (now < e->gap_suppress_until_ms) return;
    if (now < e->gap_boot_hold_until_ms) return;   // the first fetch after a boot may still bring data
    if (e->visual_on || e->state != AE_TIER_NONE) return;

    alarm_config_t cfg;
    gap_config(e, &cfg);
    bool audible = !quiet_hours_active(e, c) || gap_audible_at_night(e, age_min);
    ESP_LOGW(TAG, "DATA GAP: no readings for %d min%s", age_min, audible ? "" : " (quiet hours: visual only)");
    if (raise_alert(e, AE_ALERT_DATA_GAP, &cfg, audible, c)) {
        e->gap_suppress_until_ms = now + AE_GAP_REPEAT_MS;
        e->gap_alert_active = true;
    }
}

#define SLOPE_POINTS       4
#define SLOPE_MIN_POINTS   3
#define SLOPE_MAX_GAP_MIN  12   // reject a window containing a hole this wide
#define SLOPE_MIN_SPAN_MIN 8    // reject a window shorter than this

bool ae_slope_tenths(const cygm_point_t *pts, int count, int *slope_tenths_out, int *newest_mgdl_out)
{
    if (pts == NULL || count < SLOPE_MIN_POINTS) return false;
    int n = (count < SLOPE_POINTS) ? count : SLOPE_POINTS;
    int first = count - n;
    if (pts[first].mgdl <= 0) return false;
    int64_t base = (int64_t)pts[first].t;

    int64_t t[SLOPE_POINTS];   // whole minutes since the window start
    int64_t g[SLOPE_POINTS];   // mg/dL
    int64_t prev = base;
    for (int i = 0; i < n; i++) {
        const cygm_point_t *p = &pts[first + i];
        if (p->mgdl <= 0) return false;
        if (i > 0 && ((int64_t)p->t - prev) > (int64_t)SLOPE_MAX_GAP_MIN * 60) return false;
        prev = (int64_t)p->t;
        t[i] = ((int64_t)p->t - base) / 60;
        g[i] = p->mgdl;
    }
    if (t[n - 1] < SLOPE_MIN_SPAN_MIN) return false;

    int64_t sum_t = 0, sum_g = 0, sum_tg = 0, sum_tt = 0;
    for (int i = 0; i < n; i++) {
        sum_t += t[i];
        sum_g += g[i];
        sum_tg += t[i] * g[i];
        sum_tt += t[i] * t[i];
    }
    int64_t den = (int64_t)n * sum_tt - sum_t * sum_t;
    if (den == 0) return false;
    int64_t num = (int64_t)n * sum_tg - sum_t * sum_g;
    *slope_tenths_out = (int)((num * 10) / den);
    *newest_mgdl_out = (int)g[n - 1];
    return true;
}

static void check_predictive(alarm_engine_t *e, const ae_clock_t *c,
                             const cygm_point_t *recent, int n_recent)
{
    if (!e->ext.predict_enabled && !e->ext.rate_enabled) return;
    if (!e->data_valid || !e->data_fresh) return;
    if (e->visual_on || e->state != AE_TIER_NONE) return;

    // A live snooze damps predictive noise too. The urgent-low guard still breaks
    // through on the real threshold, so nothing dangerous is masked.
    const int64_t now = c->mono_ms;
    if (snooze_live(e, now)) return;

    int slope = 0, newest = 0;
    if (!ae_slope_tenths(recent, n_recent, &slope, &newest)) return;

    if (e->ext.predict_enabled && slope < 0 && now >= e->predict_suppress_until_ms) {
        int horizon = clamp_or(e->ext.predict_horizon_min, 5, 45, 20);
        int thr = ae_urgent_low_threshold(e);
        int projected = newest + (slope * horizon) / 10;
        if (newest > thr && projected <= thr) {
            ESP_LOGW(TAG, "PREDICT LOW: newest=%d slope_x10=%d projected=%d thr=%d",
                     newest, slope, projected, thr);
            alarm_config_t cfg;
            predict_config(e, &cfg);
            if (raise_alert(e, AE_ALERT_PREDICT_LOW, &cfg, !quiet_hours_active(e, c), c)) {
                e->predict_suppress_until_ms = now + suppress_ms(e);
            }
            return;
        }
    }

    if (e->ext.rate_enabled && now >= e->rate_suppress_until_ms) {
        int thr_x10 = clamp_or(e->ext.rate_threshold_x10, 10, 60, 30);
        int magnitude = (slope < 0) ? -slope : slope;
        if (magnitude >= thr_x10) {
            bool rising = (slope > 0);
            const alarm_config_t *cfg = rising ? &e->alarms.high_warning : &e->alarms.low_warning;
            ESP_LOGW(TAG, "RATE ALERT: %s, slope_x10=%d newest=%d",
                     rising ? "rising" : "falling", slope, newest);
            if (raise_alert(e, AE_ALERT_RATE, cfg, !quiet_hours_active(e, c), c)) {
                e->rate_suppress_until_ms = now + suppress_ms(e);
            }
        }
    }
}

/* ---------- Entry points ---------- */

void ae_on_reading(alarm_engine_t *e, const ae_clock_t *c, int mgdl,
                   const cygm_point_t *recent, int n_recent)
{
    e->mgdl = mgdl;
    e->data_valid = true;
    e->data_fresh = true;
    e->gap_boot_hold_until_ms = 0;
    if (c->age_min > AE_ALARM_MAX_AGE_MIN) {
        ESP_LOGW(TAG, "Skipping alarm check: data is %d min old", c->age_min);
        return;
    }
    // Only a reading fresh enough to be checked ends "data lost while low"; the check
    // below then decides, so in range clears it and a low continues as an urgent low.
    if (e->data_lost_low) {
        ESP_LOGI(TAG, "New reading after data lost while low: %d mg/dL, re-evaluating", mgdl);
        e->data_lost_low = false;
    }
    check_glucose_alarms(e, mgdl, c);
    if (e->state != AE_TIER_NONE) test_stop(e, "real alarm");   // a tier entered under a snooze
    check_predictive(e, c, recent, n_recent);
}

void ae_set_data_state(alarm_engine_t *e, bool data_valid, bool data_fresh)
{
    e->data_valid = data_valid;
    e->data_fresh = data_fresh;
}

void ae_boot_seed(alarm_engine_t *e, const ae_clock_t *c, int mgdl)
{
    e->mgdl = mgdl > 0 ? mgdl : 0;
    e->data_valid = false;   // a stored reading is never shown or checked as a live one
    e->data_fresh = false;
    e->gap_boot_hold_until_ms = c->mono_ms + AE_BOOT_GAP_HOLD_MS;
    if (mgdl <= 0 || c->age_min < 0 || c->age_min > AE_STALE_CLEAR_MIN) return;
    if (mgdl > ae_urgent_low_threshold(e)) return;
    ESP_LOGW(TAG, "Boot: the last stored reading is an urgent low (%d mg/dL, %d min old), data lost while low",
             mgdl, c->age_min);
    e->state = AE_TIER_LOW_ALARM;
    e->data_lost_low = true;
    trigger_alarm(e, AE_TIER_LOW_ALARM, c);
}

void ae_fetch_done(alarm_engine_t *e)
{
    e->gap_boot_hold_until_ms = 0;
}

void ae_source_changed(alarm_engine_t *e)
{
    if (e->state != AE_TIER_NONE || e->visual_on || e->audio_on || e->snooze_until_ms > 0) {
        ESP_LOGW(TAG, "Glucose source changed: the previous account's alarm ends (state %d%s%s)", e->state,
                 e->data_lost_low ? ", data lost while low" : "", e->snooze_until_ms > 0 ? ", snoozed" : "");
    }
    visual_stop(e);
    audio_stop(e);
    clear_snooze(e);
    e->state = AE_TIER_NONE;
    e->acknowledged = false;
    e->capped = false;
    e->cap_readings = 0;
    e->data_lost_low = false;
    e->gap_alert_active = false;
    e->gap_suppress_until_ms = 0;
    e->predict_suppress_until_ms = 0;
    e->rate_suppress_until_ms = 0;
    e->data_valid = false;
    e->data_fresh = false;
    e->mgdl = 0;
}

// Shared by the snooze command and the stand-downs: arm the snooze window (or the
// advisory's suppression) and take the alert down.
static void snooze_and_close(alarm_engine_t *e, int64_t now, int64_t snooze_ms)
{
    // A snooze is a longer, deliberate silence that supersedes the audible cap.
    e->capped = false;
    e->cap_readings = 0;

    if (e->kind == AE_ALERT_GLUCOSE) {
        // Never snooze an alarm that already cleared: it would suppress the next
        // real one for the whole window.
        if (e->state != AE_TIER_NONE) {
            e->snooze_until_ms = now + snooze_ms;
            e->snooze_state = e->state;
            e->acknowledged = true;
            ESP_LOGI(TAG, "Alarm snoozed %d s (state %d)", (int)(snooze_ms / 1000), e->state);
        } else {
            ESP_LOGW(TAG, "Snooze ignored: alarm already cleared");
        }
    } else {
        int64_t until = now + snooze_ms;
        if (e->kind == AE_ALERT_DATA_GAP)         e->gap_suppress_until_ms = until;
        else if (e->kind == AE_ALERT_PREDICT_LOW) e->predict_suppress_until_ms = until;
        else                                      e->rate_suppress_until_ms = until;
        ESP_LOGI(TAG, "Alert kind=%d suppressed %d s", e->kind, (int)(snooze_ms / 1000));
    }
    visual_stop(e);
    audio_stop(e);
}

// The test alert's own clock: a repeat every 3 s for the kinds that repeat, and the end at 30 s.
static void test_tick(alarm_engine_t *e, int64_t now)
{
    if (!e->test_on) return;
    if (now - e->test_start_ms >= AE_TEST_MS) {
        test_stop(e, "timeout");
        return;
    }
    if (e->test_repeat && now - e->test_last_play_ms >= AE_REPEAT_MS) {
        alarm_output_play(e->test_tone, e->test_volume);
        e->test_last_play_ms = now;
    }
}

// G1: an urgent low whose data goes over 15 min old, or that the core withdraws
// (data_valid false: the 30-min invalidation, an auth loss, a provider switch), is
// not withdrawn; it continues as "data lost while low" until a reading that can be
// checked arrives. Set whether it is sounding or paused.
static void note_data_lost_low(alarm_engine_t *e, const ae_clock_t *c)
{
    if (e->data_lost_low || e->state != AE_TIER_LOW_ALARM) return;
    if (e->data_valid && c->age_min >= 0 && c->age_min <= AE_STALE_CLEAR_MIN) return;
    e->data_lost_low = true;
    if (c->age_min < 0) {
        ESP_LOGW(TAG, "Urgent low continues: data lost while low (last reading %d mg/dL, age unknown)", e->mgdl);
    } else {
        ESP_LOGW(TAG, "Urgent low continues: data lost while low (last reading %d mg/dL, %d min old)",
                 e->mgdl, c->age_min);
    }
}

// G2: a pause on the urgent low ends on its timer, readings or not; with no data
// coming the reading-driven expiry in check_glucose_alarms would never run.
static void urgent_pause_expiry(alarm_engine_t *e, const ae_clock_t *c)
{
    if (e->state != AE_TIER_LOW_ALARM || e->snooze_until_ms == 0 || c->mono_ms < e->snooze_until_ms) return;
    clear_snooze(e);
    e->acknowledged = false;
    if (e->visual_on || e->audio_on) return;   // already sounding: the snooze was a lower tier's
    ESP_LOGW(TAG, "Urgent-low pause over and still standing%s: sounding again",
             e->data_lost_low ? " (data lost while low)" : "");
    trigger_alarm(e, AE_TIER_LOW_ALARM, c);
}

// A standing non-urgent tier is withdrawn once its data is over 15 min old or the
// core has withdrawn the data (data_valid false: the 30-min invalidation, an auth
// loss, a provider switch), whatever its outputs show: on screen, sounding, capped,
// or dismissed and latched with nothing showing (REL-18 and the data-lost ladder: a
// latched tier would stop check_data_gap() from ever raising). A snooze the user took
// is left to run. Never the urgent low (G1, see note_data_lost_low). The shipped rule
// also required valid data, but only to guard its age arithmetic; ae_clock_t already
// reports a missing reading as age -1.
static bool stale_withdraw(alarm_engine_t *e, const ae_clock_t *c)
{
    if (e->state == AE_TIER_NONE || e->state == AE_TIER_LOW_ALARM) return false;
    bool stale = c->age_min > AE_STALE_CLEAR_MIN;
    if (!stale && e->data_valid) return false;
    if (stale) {
        ESP_LOGI(TAG, "Alarm auto-clear: data stale (%d min old)", c->age_min);
    } else {
        ESP_LOGI(TAG, "Alarm auto-clear: data withdrawn by the core");
    }
    visual_stop(e);
    audio_stop(e);
    e->capped = false;
    e->cap_readings = 0;
    e->acknowledged = false;
    e->state = AE_TIER_NONE;
    return true;
}

void ae_tick(alarm_engine_t *e, const ae_clock_t *c)
{
    const int64_t now = c->mono_ms;

    test_tick(e, now);
    note_data_lost_low(e, c);
    urgent_pause_expiry(e, c);

    if (e->visual_on && e->kind != AE_ALERT_GLUCOSE && now - e->shown_ms >= AE_ALERT_ADVISORY_MS) {
        // Advisories close themselves after a minute, ahead of and subject to none of
        // the checks below. The data-gap raise already armed its 10-minute window (G5);
        // the others are snoozed, which arms the kind's suppression window so they
        // cannot reappear on the next cycle.
        ESP_LOGI(TAG, "Advisory alert (kind=%d) stood down after %d s", e->kind,
                 AE_ALERT_ADVISORY_MS / 1000);
        if (e->kind == AE_ALERT_DATA_GAP) {
            visual_stop(e);
            audio_stop(e);
        } else {
            snooze_and_close(e, now, snooze_default_ms(e));
        }
        return;
    }
    if (stale_withdraw(e, c)) return;

    if (e->visual_on) {
        // Up 30 minutes and nobody has touched the device for 30 minutes: stand down
        // as a snooze, which re-arms and re-fires if the reading is still out of range.
        if (!e->ext.auto_snooze_disabled && !is_persistent(e) &&
            now - e->shown_ms >= AE_ALARM_UNATTENDED_MS && c->idle_ms >= AE_ALARM_UNATTENDED_MS) {
            ESP_LOGW(TAG, "Alarm unattended for 30 min, auto-snoozing");
            snooze_and_close(e, now, snooze_default_ms(e));
            return;
        }
    }

    if (e->audio_on && now - e->audio_last_play_ms >= AE_REPEAT_MS) {
        // Tone-only alarm (the tier's screen flash is off): the same 30-min stand-down.
        if (!e->visual_on && !e->ext.auto_snooze_disabled && !is_persistent(e) &&
            now - e->audio_start_ms >= AE_ALARM_UNATTENDED_MS &&
            c->idle_ms >= AE_ALARM_UNATTENDED_MS) {
            ESP_LOGW(TAG, "Tone-only alarm unattended for 30 min, auto-snoozing");
            snooze_and_close(e, now, snooze_default_ms(e));
            return;
        }
        // Audible cap. The tone stops, the takeover stays up, and the check on the
        // second reading after this sounds it again if the glucose has not recovered.
        if (!e->capped && !is_persistent(e) && now - e->audio_start_ms >= AE_ALARM_AUDIO_MAX_MS) {
            ESP_LOGW(TAG, "Alarm audible for 3 min without acknowledgement: tone stopped, alert stays up");
            e->capped = true;
            e->cap_readings = 0;
            audio_stop(e);
        } else {
            audio_play_now(e, now);
        }
    }

    check_data_gap(e, c);
}

// The urgent tier, data lost while low included: the only alarm a hand pause is
// always a timer on.
static bool urgent_tier(const alarm_engine_t *e)
{
    return e->kind == AE_ALERT_GLUCOSE && e->state == AE_TIER_LOW_ALARM;
}

void ae_dismiss(alarm_engine_t *e, const ae_clock_t *c)
{
    if (e->test_on) {
        test_stop(e, "acknowledged");
        return;
    }
    if (urgent_tier(e)) {
        // G2: a timed pause, never an acknowledgement that lasts as long as the low.
        // A pause already running is not extended without the alarm being heard.
        if (!e->visual_on && !e->audio_on) {
            ESP_LOGI(TAG, "Dismiss ignored: the urgent low is already paused");
            return;
        }
        ESP_LOGW(TAG, "Urgent low paused %d min (glucose=%d%s)", AE_URGENT_PAUSE_MS / 60000, e->mgdl,
                 e->data_lost_low ? ", data lost" : "");
        snooze_and_close(e, c->mono_ms, AE_URGENT_PAUSE_MS);
        return;
    }
    ae_alert_kind_t kind = e->kind;
    ae_tier_t state_at_dismiss = e->state;
    visual_stop(e);
    audio_stop(e);
    // Dismissing ends the alert outright, so the audible cap has nothing to re-arm.
    e->capped = false;
    e->cap_readings = 0;
    // Only acknowledge a threshold alarm that is still standing: acknowledging one that
    // already cleared would suppress the next real alarm.
    if (kind == AE_ALERT_GLUCOSE && state_at_dismiss != AE_TIER_NONE) {
        e->acknowledged = true;
        ESP_LOGI(TAG, "Alarm dismissed (state=%d, glucose=%d)", state_at_dismiss, e->mgdl);
    } else if (kind == AE_ALERT_DATA_GAP) {
        // G5: acknowledging the data-lost ladder quiets it for an hour; a reading clears it.
        e->gap_suppress_until_ms = c->mono_ms + AE_GAP_ACK_MS;
        ESP_LOGI(TAG, "Data gap acknowledged, quiet for %d min", AE_GAP_ACK_MS / 60000);
    } else {
        ESP_LOGI(TAG, "Alert dismissed (kind=%d)", kind);
    }
}

void ae_snooze(alarm_engine_t *e, const ae_clock_t *c, uint32_t seconds)
{
    if (seconds == 0) {
        bool had = e->snooze_until_ms > 0;
        clear_snooze(e);
        e->acknowledged = false;
        if (had && e->state != AE_TIER_NONE) {
            ESP_LOGI(TAG, "Snooze cancelled, alarm standing (state %d)", e->state);
            trigger_alarm(e, e->state, c);
        }
        return;
    }
    if (e->test_on) {
        test_stop(e, "acknowledged");
        return;
    }
    if (seconds > AE_SNOOZE_MAX_S) seconds = AE_SNOOZE_MAX_S;
    int64_t snooze_ms = (int64_t)seconds * 1000;
    if (e->kind == AE_ALERT_DATA_GAP && snooze_ms > AE_GAP_ACK_MS) {
        // The data-lost ladder: a snooze quiets it no longer than the deliberate hold does.
        ESP_LOGI(TAG, "Data gap snooze %d s capped at %d s", (int)seconds, AE_GAP_ACK_MS / 1000);
        snooze_ms = AE_GAP_ACK_MS;
    }
    if (urgent_tier(e)) {
        if (!e->visual_on && !e->audio_on) {
            ESP_LOGI(TAG, "Snooze ignored: the urgent low is already paused");
            return;
        }
        if (snooze_ms > AE_URGENT_SNOOZE_MAX_MS) {
            ESP_LOGI(TAG, "Urgent low snooze %d s capped at %d s", (int)seconds, AE_URGENT_SNOOZE_MAX_MS / 1000);
            snooze_ms = AE_URGENT_SNOOZE_MAX_MS;
        }
    }
    snooze_and_close(e, c->mono_ms, snooze_ms);
}

// What the imitated kind would sound like. false for a kind with nothing to imitate.
static bool test_sound_for(const alarm_engine_t *e, cygm_alarm_kind_t kind, alarm_config_t *out)
{
    const alarm_config_t *cfg = NULL;
    switch (kind) {
    case CYGM_ALARM_URGENT_LOW:
    case CYGM_ALARM_DATA_LOST_LOW:
        *out = e->alarms.low_alarm;
        out->volume = 100;          // pinned, as current_volume() pins it for the real one
        out->audio_repeat = true;
        return true;
    case CYGM_ALARM_PREDICTED_LOW:
        predict_config(e, out);
        return true;
    case CYGM_ALARM_LOW:           cfg = &e->alarms.low_warning;  break;
    case CYGM_ALARM_HIGH:          cfg = &e->alarms.high_warning; break;
    case CYGM_ALARM_URGENT_HIGH:   cfg = &e->alarms.high_alarm;   break;
    case CYGM_ALARM_DATA_GAP:
        gap_config(e, out);
        return true;
    default:
        return false;
    }
    *out = *cfg;
    if (out->volume > 100) out->volume = 100;
    return true;
}

bool ae_test_start(alarm_engine_t *e, cygm_alarm_kind_t kind, const ae_clock_t *c)
{
    if (e->state != AE_TIER_NONE || e->visual_on || e->audio_on) {
        ESP_LOGW(TAG, "ALARM TEST refused: alarm standing");
        return false;
    }
    alarm_config_t cfg;
    if (!test_sound_for(e, kind, &cfg)) {
        ESP_LOGW(TAG, "ALARM TEST refused: kind %d has no sound to imitate", (int)kind);
        return false;
    }
    test_stop(e, "replaced");
    const int64_t now = c->mono_ms;
    e->test_on = true;
    e->test_of = kind;
    e->test_tone = (uint8_t)cfg.tone;
    e->test_volume = cfg.volume;
    e->test_repeat = cfg.audio_repeat;
    e->test_start_ms = now;
    e->test_last_play_ms = now;
    ESP_LOGW(TAG, "ALARM TEST start %s (tone %d at %d%%)", kind_name(kind), cfg.tone, cfg.volume);
    alarm_output_visual(true, cfg.led_enabled);
    alarm_output_play(e->test_tone, e->test_volume);
    return true;
}

// Item 7 of the ENGINE brief: a settings change reaches a standing threshold alarm.
// Thresholds wait for the next reading (tier_for runs then); tone and volume take
// effect at the next repeat; a standing non-urgent tier switched off ends now, as if
// the glucose had returned to range, and one whose sound was switched off goes
// quiet now. The urgent tier takes only its tone: it ignores its switches and
// volume by rule.
static void settings_reach_standing_alarm(alarm_engine_t *e)
{
    if (e->kind != AE_ALERT_GLUCOSE || e->state == AE_TIER_NONE) return;
    const alarm_config_t *cfg = tier_config(e, e->state);
    if (cfg == NULL) return;
    if (e->state == AE_TIER_LOW_ALARM) {
        if (e->audio_on) e->audio_tone = (uint8_t)cfg->tone;
        return;
    }
    if (!cfg->enabled) {
        ESP_LOGW(TAG, "%s switched off while standing: alarm cleared", tier_name(e->state));
        clear_snooze(e);
        e->capped = false;
        e->cap_readings = 0;
        e->acknowledged = false;
        visual_stop(e);
        audio_stop(e);
        e->state = AE_TIER_NONE;
        return;
    }
    if (!e->audio_on) return;
    if (!cfg->audio_enabled) {
        ESP_LOGI(TAG, "%s sound switched off while sounding: tone stopped", tier_name(e->state));
        audio_stop(e);
        return;
    }
    e->audio_tone = (uint8_t)cfg->tone;
    e->audio_base_volume = cfg->volume;
}

static cygm_alarm_kind_t tier_to_kind(ae_tier_t t)
{
    switch (t) {
    case AE_TIER_LOW_ALARM:    return CYGM_ALARM_URGENT_LOW;
    case AE_TIER_LOW_WARNING:  return CYGM_ALARM_LOW;
    case AE_TIER_HIGH_WARNING: return CYGM_ALARM_HIGH;
    case AE_TIER_HIGH_ALARM:   return CYGM_ALARM_URGENT_HIGH;
    default:                   return CYGM_ALARM_NONE;
    }
}

void ae_status(const alarm_engine_t *e, int64_t mono_ms, ae_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->tier = e->state;
    if (e->state == AE_TIER_LOW_ALARM && e->data_lost_low) {
        out->kind = CYGM_ALARM_DATA_LOST_LOW;
    } else if (e->state != AE_TIER_NONE) {
        out->kind = tier_to_kind(e->state);
    } else if (e->test_on) {
        out->kind = CYGM_ALARM_TEST;
        out->test_of = e->test_of;
    } else if (e->visual_on && e->kind == AE_ALERT_DATA_GAP) {
        out->kind = CYGM_ALARM_DATA_GAP;
    } else if (e->visual_on && e->kind == AE_ALERT_PREDICT_LOW) {
        out->kind = CYGM_ALARM_PREDICTED_LOW;
    }
    out->sounding = e->audio_on || (e->test_on && e->test_repeat);
    out->active = e->visual_on || e->audio_on || e->test_on;
    out->snoozed = snooze_live(e, mono_ms);
    out->snooze_left_s = out->snoozed ? (int)((e->snooze_until_ms - mono_ms + 999) / 1000) : 0;
}
