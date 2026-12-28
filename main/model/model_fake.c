/*
 * Synthetic implementation of cygm_model.h, for UI work without a network. Built when
 * CONFIG_CYGM_MODEL_FAKE is set (the default). The data track replaces it with the real core and
 * turns the option off.
 */
#include "sdkconfig.h"

#if CONFIG_CYGM_MODEL_FAKE

#include <math.h>
#include <string.h>

#include "audio.h"
#include "cygm_model.h"
#include "cygm_settings.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define FAKE_EPOCH_BASE 1793750000   /* a plausible 2026 clock so date formatting has something to show */
#define HISTORY_POINTS  288          /* 24 h at 5 min */

static SemaphoreHandle_t s_lock;
static cygm_snapshot_t   s_snap;
static volatile uint32_t s_seq;
static int64_t           s_reading_us;   /* monotonic time of the newest reading */
static int               s_scenario;
static cygm_point_t      s_hist[HISTORY_POINTS];

static time_t fake_now(void)
{
    return (time_t)(FAKE_EPOCH_BASE + esp_timer_get_time() / 1000000);
}

static void build_history(int end_mgdl, int trend_slope_per_5min)
{
    const time_t now = fake_now();
    for (int i = 0; i < HISTORY_POINTS; i++) {
        const int back = HISTORY_POINTS - 1 - i;           /* 0 = newest */
        float v = (float)end_mgdl - (float)trend_slope_per_5min * (back > 12 ? 12 : back);
        v += 38.0f * sinf((float)back / 19.0f) + 22.0f * sinf((float)back / 6.3f + 1.0f);
        if (v < 40) v = 40;
        if (v > 400) v = 400;
        s_hist[i].t = now - (time_t)back * 300;
        s_hist[i].mgdl = (int16_t)(back == 0 ? end_mgdl : v);
    }
    /* A short data gap about 6 hours back, so the chart's gap handling gets exercised. */
    for (int i = 0; i < 5; i++) s_hist[HISTORY_POINTS - 74 + i].mgdl = 0;
}

static void apply_scenario(int id)
{
    cygm_snapshot_t s = s_snap;
    s.have_reading = true;
    s.state = CYGM_DATA_OK;
    s.alarm_kind = CYGM_ALARM_NONE;
    s.alarm_active = false;
    s.alarm_snoozed = false;
    s.snooze_left_s = 0;
    s.wifi_connected = true;
    s.wifi_rssi = -58;
    int slope = 0;
    int age_s = 95;
    switch (id) {
    default:
    case 0: s.mgdl = 112; s.trend = CYGM_TREND_FLAT; s.delta_mgdl = 1; break;
    case 1: s.mgdl = 218; s.trend = CYGM_TREND_SINGLE_UP; s.delta_mgdl = 9; slope = 9; s.alarm_kind = CYGM_ALARM_HIGH; break;
    case 2: s.mgdl = 68; s.trend = CYGM_TREND_SINGLE_DOWN; s.delta_mgdl = -7; slope = -7; s.alarm_kind = CYGM_ALARM_LOW; break;
    case 3: s.mgdl = 48; s.trend = CYGM_TREND_DOUBLE_DOWN; s.delta_mgdl = -12; slope = -12;
            s.alarm_kind = CYGM_ALARM_URGENT_LOW; s.alarm_active = true; break;
    case 4: s.mgdl = 140; s.trend = CYGM_TREND_FLAT; s.delta_mgdl = 0; age_s = 20 * 60; s.state = CYGM_DATA_STALE; break;
    case 5: s.have_reading = false; s.mgdl = 0; s.trend = CYGM_TREND_NONE; s.delta_mgdl = INT16_MIN;
            s.state = CYGM_DATA_NONE; age_s = 0; break;
    case 6: s.mgdl = 131; s.trend = CYGM_TREND_FORTY_FIVE_DOWN; s.delta_mgdl = -3; age_s = 11 * 60;
            s.state = CYGM_DATA_ERROR; s.wifi_connected = false; s.wifi_rssi = 0; break;
    case 7: s.mgdl = 326; s.trend = CYGM_TREND_DOUBLE_UP; s.delta_mgdl = 14; slope = 14;
            s.alarm_kind = CYGM_ALARM_URGENT_HIGH; s.alarm_active = true; break;
    case 8: s.mgdl = 76; s.trend = CYGM_TREND_FORTY_FIVE_DOWN; s.delta_mgdl = -4; slope = -4;
            s.alarm_kind = CYGM_ALARM_PREDICTED_LOW; break;
    case 9: s.mgdl = 62; s.trend = CYGM_TREND_SINGLE_DOWN; s.delta_mgdl = -6; slope = -6;
            s.alarm_kind = CYGM_ALARM_LOW; s.alarm_snoozed = true; s.snooze_left_s = 900; break;
    }
    s_reading_us = esp_timer_get_time() - (int64_t)age_s * 1000000;
    s.age_s = age_s;
    s.reading_time = fake_now() - age_s;
    if (s.have_reading) build_history(s.mgdl, slope); else memset(s_hist, 0, sizeof s_hist);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_snap = s;
    s_scenario = id;
    s_seq++;
    xSemaphoreGive(s_lock);
}

/* Keeps the clock and the reading age moving, bumping seq once a second. */
static void tick_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_snap.now = fake_now();
        if (s_snap.have_reading) s_snap.age_s = (int)((esp_timer_get_time() - s_reading_us) / 1000000);
        s_seq++;
        s_snap.seq = s_seq;
        xSemaphoreGive(s_lock);
    }
}

static void fake_init_once(void)
{
    if (s_lock) return;
    s_lock = xSemaphoreCreateMutex();
    s_snap.time_valid = true;
    s_snap.now = fake_now();
    s_snap.utc_offset_s = -8 * 3600;
    s_snap.stale_after_s = 10 * 60;
    s_snap.battery_present = true;
    s_snap.battery_pct = 78;
    s_snap.charging = false;
    s_snap.hour24 = false;
    s_snap.weather_valid = true;
    s_snap.temp_f = 61; s_snap.high_f = 66; s_snap.low_f = 48; s_snap.wmo_code = 2;
    s_snap.tmrw_valid = true; s_snap.tmrw_high_f = 69; s_snap.tmrw_low_f = 50;
    s_snap.faults = 0;
    s_snap.last_reason = 0;
    s_snap.alarm_test_of = CYGM_ALARM_NONE;
    apply_scenario(0);
    xTaskCreate(tick_task, "fake_tick", 3072, NULL, 2, NULL);
}

/* Not part of the contract: scenario selector for UI testing (0..9, see apply_scenario). */
void cygm_fake_scenario(int id)
{
    fake_init_once();
    apply_scenario(id);
}

/* A tier's threshold as the real core reports it (core_thresholds_from()): 0 while the tier is
 * switched off; the urgent low is never off. A cache miss keeps the factory value. */
static int setting_threshold(cygm_setting_id_t on_id, cygm_setting_id_t mgdl_id, int32_t factory)
{
    int32_t on = 1, mgdl = factory;
    if (on_id && cygm_setting_get_i(on_id, &on) && !on) return 0;
    cygm_setting_get_i(mgdl_id, &mgdl);
    return (int)mgdl;
}

/* The settings service keeps its own counter; the sum moves when either side changes. */
uint32_t cygm_snapshot_seq(void) { fake_init_once(); return s_seq + cygm_settings_seq(); }

bool cygm_get_snapshot(cygm_snapshot_t *out)
{
    fake_init_once();
    const uint32_t settings_seq = cygm_settings_seq();
    int32_t mmol = 0, h24 = 0, dmy = 0, tc = 0;
    cygm_setting_get_i(CYGM_SETTING_DISPLAY_UNITS_MMOL, &mmol);
    cygm_setting_get_i(CYGM_SETTING_DISPLAY_CLOCK_24H, &h24);
    cygm_setting_get_i(CYGM_SETTING_DISPLAY_DATE_DMY, &dmy);
    cygm_setting_get_i(CYGM_SETTING_DISPLAY_TEMP_C, &tc);
    const cygm_thresholds_t thr = {
        .urgent_low = setting_threshold(0, CYGM_SETTING_ALARM_URGENT_LOW_MGDL, 55),
        .low = setting_threshold(CYGM_SETTING_ALARM_LOW_ON, CYGM_SETTING_ALARM_LOW_MGDL, 80),
        .high = setting_threshold(CYGM_SETTING_ALARM_HIGH_ON, CYGM_SETTING_ALARM_HIGH_MGDL, 180),
        .urgent_high = setting_threshold(CYGM_SETTING_ALARM_URGENT_HIGH_ON, CYGM_SETTING_ALARM_URGENT_HIGH_MGDL, 250),
    };
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(2)) != pdTRUE) return false;
    *out = s_snap;
    out->seq = s_seq + settings_seq;
    xSemaphoreGive(s_lock);
    out->mmol = mmol != 0;
    out->hour24 = h24 != 0;
    out->date_dmy = dmy != 0;
    out->temp_celsius = tc != 0;
    out->thresholds = thr;
    out->speaker_ok = audio_ok();
    out->settings_seq = settings_seq;
    return true;
}

size_t cygm_history_copy(cygm_point_t *out, size_t max, uint32_t window_s)
{
    fake_init_once();
    const time_t cutoff = fake_now() - (time_t)window_s;
    size_t n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < HISTORY_POINTS && n < max; i++) {
        if (s_hist[i].t >= cutoff) out[n++] = s_hist[i];
    }
    xSemaphoreGive(s_lock);
    return n;
}

/* The fake has no data core to start; the real core_start() lives in core/core_model.c. */
void core_start(void) {}

void cygm_fetch_now(void) {}
void cygm_note_user_activity(void) {}
void cygm_alarm_ack(void)
{
    fake_init_once();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_snap.alarm_active = false;
    s_seq++;
    xSemaphoreGive(s_lock);
}
void cygm_alarm_snooze(uint32_t seconds)
{
    fake_init_once();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_snap.alarm_active = false;
    s_snap.alarm_snoozed = seconds > 0;
    s_snap.snooze_left_s = (int)seconds;
    s_seq++;
    xSemaphoreGive(s_lock);
}
void cygm_set_mmol(bool mmol) { cygm_setting_set_i(CYGM_SETTING_DISPLAY_UNITS_MMOL, mmol); }
void cygm_set_hour24(bool hour24) { cygm_setting_set_i(CYGM_SETTING_DISPLAY_CLOCK_24H, hour24); }

#endif /* CONFIG_CYGM_MODEL_FAKE */
