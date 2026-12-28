/*
 * The real implementation of cygm_model.h: the snapshot, the commands, the alarm tick task and
 * the boot hook. The network side is core_net.c.
 *
 * Tasks: "core_net" owns every network operation (and the network lock); "core_tick" runs the
 * alarm engine once a second and applies the UI's commands. Both are pinned to core 0, away
 * from the display transport on core 1.
 */
#include "sdkconfig.h"

#if CONFIG_CYGM_HEARTBEAT
#error "CONFIG_CYGM_HEARTBEAT: the heartbeat is not ported in Stage 2; Stage 4 decides its endpoint"
#endif

#if !CONFIG_CYGM_MODEL_FAKE

#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "core.h"
#include "core_battery.h"
#include "core_history.h"
#include "core_internal.h"
#include "core_update.h"
#include "cygm_model.h"
#include "cygm_settings.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/queue.h"
#include "net_lock.h"
#include "reading_rules.h"
#include "settings_internal.h"
#include "time_sntp.h"
#include "tz_rules.h"

static const char *TAG = "CORE";

#define TICK_TASK_STACK  6144
#define NET_TASK_STACK   16384   /* TLS handshake, cJSON, the Libre token and geocode results share it */
#define CORE_TASK_PRIO   4
#define CORE_TASK_CORE   0

core_state_t g_core;
SemaphoreHandle_t g_core_lock;
SemaphoreHandle_t g_engine_lock;
alarm_engine_t g_engine;
volatile uint32_t g_core_seq;
TaskHandle_t g_net_task;

static TaskHandle_t s_tick_task;
static QueueHandle_t s_cmd_queue;
static volatile uint32_t s_last_activity_ms;   /* uptime ms of the last touch, 0 = never */

static SemaphoreHandle_t s_signin_lock;
static bool s_signin_pending;
static cgm_provider_t s_signin_provider;
static prov_creds_t s_signin_creds;

typedef enum { CMD_ACK, CMD_SNOOZE, CMD_TEST } cmd_kind_t;
typedef struct { cmd_kind_t kind; uint32_t arg; } cmd_t;

int64_t core_now_ms(void) { return esp_timer_get_time() / 1000; }

int32_t core_age_s_locked(int64_t now_ms)
{
    if (!g_core.ever_received) return -1;
    return rr_age_s(g_core.age_at_receipt_s, g_core.stamp_ms, now_ms);
}

cygm_thresholds_t core_thresholds_from(const alarm_engine_t *e)
{
    // A tier that is switched off reports 0. The urgent low is never off, and reports the
    // threshold that actually applies (the larger of the Low Alarm and the safety floor).
    cygm_thresholds_t t;
    t.urgent_low = ae_urgent_low_threshold(e);
    t.low = e->alarms.low_warning.enabled ? e->alarms.low_warning.threshold : 0;
    t.high = e->alarms.high_warning.enabled ? e->alarms.high_warning.threshold : 0;
    t.urgent_high = e->alarms.high_alarm.enabled ? e->alarms.high_alarm.threshold : 0;
    return t;
}

/* ---------------- contract ---------------- */

uint32_t cygm_snapshot_seq(void) { return g_core_seq; }

bool cygm_get_snapshot(cygm_snapshot_t *out)
{
    if (g_core_lock == NULL || out == NULL) return false;
    if (xSemaphoreTake(g_core_lock, pdMS_TO_TICKS(2)) != pdTRUE) return false;

    const int64_t now_ms = core_now_ms();
    const time_t now = time(NULL);
    const bool synced = tz_time_plausible(now);
    cygm_snapshot_t s;
    memset(&s, 0, sizeof(s));

    s.have_reading = g_core.data_valid;
    s.mgdl = g_core.ever_received ? g_core.mgdl : 0;
    s.trend = (cygm_trend_t)g_core.trend;
    s.reading_time = g_core.ever_received ? g_core.reading_time : 0;
    int32_t age = core_age_s_locked(now_ms);
    s.age_s = age < 0 ? 0 : age;
    s.delta_mgdl = g_core.ever_received ? g_core.delta_mgdl : INT16_MIN;
    rr_state_in_t st = {
        .configured = g_core.configured, .auth_failed = g_core.auth_failed,
        .fetch_failed = g_core.fetch_failed, .ever_received = g_core.ever_received, .age_s = s.age_s,
    };
    s.state = rr_state(&st);
    s.stale_after_s = RR_STALE_AFTER_S;

    s.alarm_kind = g_core.alarm.kind;
    s.alarm_active = g_core.alarm.active;
    s.alarm_snoozed = g_core.alarm.snoozed;
    s.snooze_left_s = g_core.alarm.snooze_left_s;
    s.thresholds = g_core.thresholds;

    s.wifi_connected = g_core.wifi;
    s.wifi_rssi = g_core.wifi ? g_core.rssi : 0;
    s.time_valid = synced;
    s.now = synced ? now : 0;
    s.utc_offset_s = synced ? tz_utc_offset_s(now) : 0;
    bat_view_t bat;
    core_battery_view(&bat);
    s.battery_present = bat.present;
    s.battery_pct = bat.present ? bat.pct : -1;
    s.charging = bat.charging;

    s.mmol = g_core.mmol;
    s.hour24 = g_core.hour24;
    s.date_dmy = g_core.dmy;
    s.temp_celsius = g_core.celsius;

    s.weather_valid = g_core.wx_valid;
    s.temp_f = g_core.wx.temp_f;
    s.high_f = g_core.wx.high_f;
    s.low_f = g_core.wx.low_f;
    s.wmo_code = g_core.wx.wmo_code;
    s.tmrw_valid = g_core.wx_valid && g_core.wx.tmrw_valid;
    s.tmrw_high_f = g_core.wx.tmrw_high_f;
    s.tmrw_low_f = g_core.wx.tmrw_low_f;

    s.faults = g_core.faults;
    s.last_reason = g_core.last_reason;
    s.speaker_ok = audio_ok();
    s.settings_seq = cygm_settings_seq();
    s.alarm_test_of = g_core.alarm.test_of;

    s.seq = g_core_seq;
    xSemaphoreGive(g_core_lock);
    *out = s;
    return true;
}

size_t cygm_history_copy(cygm_point_t *out, size_t max, uint32_t window_s)
{
    time_t now = time(NULL);
    // Without a set clock the window is anchored on the newest reading instead.
    if (!tz_time_plausible(now)) now = core_history_newest_time();
    return core_history_copy(out, max, window_s, now);
}

static bool post(cmd_kind_t kind, uint32_t arg)
{
    cmd_t c = {kind, arg};
    if (s_cmd_queue == NULL || xQueueSend(s_cmd_queue, &c, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Command %d dropped (core not running or queue full)", kind);
        return false;
    }
    if (s_tick_task) xTaskNotifyGive(s_tick_task);
    return true;
}

void cygm_fetch_now(void)
{
    if (g_net_task) xTaskNotify(g_net_task, NET_EVT_FETCH, eSetBits);
}

void cygm_note_user_activity(void) { core_note_user_activity(); }
void cygm_alarm_ack(void) { post(CMD_ACK, 0); }
void cygm_alarm_snooze(uint32_t seconds) { post(CMD_SNOOZE, seconds); }
void cygm_set_mmol(bool mmol) { cygm_setting_set_i(CYGM_SETTING_DISPLAY_UNITS_MMOL, mmol); }
void cygm_set_hour24(bool hour24) { cygm_setting_set_i(CYGM_SETTING_DISPLAY_CLOCK_24H, hour24); }

/* ---------------- core-internal (core_internal.h) ---------------- */

void core_tick_wake(void)
{
    if (s_tick_task) xTaskNotifyGive(s_tick_task);
}

bool core_request_alarm_test(cygm_alarm_kind_t kind) { return post(CMD_TEST, (uint32_t)kind); }

/* ---------------- outside the contract ---------------- */

void core_note_user_activity(void)
{
    uint32_t t = (uint32_t)core_now_ms();
    s_last_activity_ms = t ? t : 1;
}

esp_err_t core_request_signin(cgm_provider_t p, const char *a, const char *b)
{
    if (s_signin_lock == NULL || g_net_task == NULL) return ESP_ERR_INVALID_STATE;
    if (p < 0 || p >= CGM_PROVIDER_COUNT || a == NULL || b == NULL ||
        strlen(a) >= sizeof(s_signin_creds.a) || strlen(b) >= sizeof(s_signin_creds.b)) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_signin_lock, portMAX_DELAY);
    if (s_signin_pending) {
        xSemaphoreGive(s_signin_lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_signin_provider = p;
    snprintf(s_signin_creds.a, sizeof(s_signin_creds.a), "%s", a);
    snprintf(s_signin_creds.b, sizeof(s_signin_creds.b), "%s", b);
    s_signin_pending = true;
    xSemaphoreGive(s_signin_lock);
    xTaskNotify(g_net_task, NET_EVT_SIGNIN, eSetBits);
    return ESP_OK;
}

bool core_take_signin(cgm_provider_t *p, prov_creds_t *creds)
{
    xSemaphoreTake(s_signin_lock, portMAX_DELAY);
    bool had = s_signin_pending;
    if (had) {
        *p = s_signin_provider;
        *creds = s_signin_creds;
        for (volatile uint8_t *w = (volatile uint8_t *)&s_signin_creds, *end = w + sizeof(s_signin_creds); w < end; w++) *w = 0;
        s_signin_pending = false;
    }
    xSemaphoreGive(s_signin_lock);
    return had;
}

static const char *state_name(cygm_data_state_t s)
{
    static const char *const n[] = {"NONE", "OK", "STALE", "ERROR", "AUTH", "NOT_CONFIGURED"};
    return (s >= 0 && s <= CYGM_DATA_NOT_CONFIGURED) ? n[s] : "?";
}

static const char *kind_name(cygm_alarm_kind_t k)
{
    static const char *const n[] = {"none", "urgent_low", "low", "high", "urgent_high", "predicted_low", "data_gap",
                                    "data_lost_low", "test", "rate_rise", "rate_fall"};
    return (k >= 0 && k <= CYGM_ALARM_RATE_FALL) ? n[k] : "?";
}

const char *core_status_line(void)
{
    static char line[352];
    cygm_snapshot_t s;
    if (!cygm_get_snapshot(&s)) {
        // The 2 ms snapshot budget lost a race; wait for the lock here, the console can.
        if (g_core_lock == NULL) return "CORE not started";
        vTaskDelay(pdMS_TO_TICKS(5));
        if (!cygm_get_snapshot(&s)) return "CORE busy";
    }
    int64_t now_ms = core_now_ms();
    CORE_LOCK();
    cgm_provider_t prov = g_core.provider;
    int64_t last_fetch = g_core.last_fetch_ms;
    int failures = g_core.failures;
    xSemaphoreGive(g_core_lock);   // a read: no change to announce
    // Stack margins: the soak's evidence that the task sizes are right, not assumed.
    unsigned net_free = g_net_task ? (unsigned)(uxTaskGetStackHighWaterMark(g_net_task) * sizeof(StackType_t)) : 0;
    unsigned tick_free = s_tick_task ? (unsigned)(uxTaskGetStackHighWaterMark(s_tick_task) * sizeof(StackType_t)) : 0;
    char bat[CORE_BATTERY_STATUS_LEN];
    core_battery_status(bat, sizeof(bat));
    snprintf(line, sizeof(line),
             "CORE wifi=%s rssi=%d time=%s prov=%s state=%s mgdl=%d age=%ds fetch_age=%lds fails=%d "
             "alarm=%s%s%s heap_int=%u heap_int_min=%u blk_int=%u psram=%u hist=%u stack_net=%u stack_tick=%u %s",
             s.wifi_connected ? "up" : "down", s.wifi_rssi, s.time_valid ? "set" : "unset", prov_name(prov),
             state_name(s.state), s.have_reading ? s.mgdl : 0, s.age_s,
             last_fetch ? (long)((now_ms - last_fetch) / 1000) : -1L, failures, kind_name(s.alarm_kind),
             s.alarm_active ? ",active" : "", s.alarm_snoozed ? ",snoozed" : "",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)core_history_count(),
             net_free, tick_free, bat);
    return line;
}

/* ---------------- alarm tick task ---------------- */

static ae_clock_t make_clock(int64_t now_ms)
{
    ae_clock_t c;
    c.mono_ms = now_ms;
    time_t now = time(NULL);
    c.local_min = tz_time_plausible(now) ? tz_local_minute(now) : -1;
    CORE_LOCK();
    int32_t age = core_age_s_locked(now_ms);
    xSemaphoreGive(g_core_lock);
    c.age_min = age < 0 ? -1 : age / 60;
    uint32_t last = s_last_activity_ms;
    c.idle_ms = (uint32_t)now_ms - last;   // never touched: idle since boot
    return c;
}

/* Engine lock held. */
static void publish_alarm(int64_t now_ms)
{
    ae_status_t st;
    ae_status(&g_engine, now_ms, &st);
    CORE_LOCK();
    g_core.alarm = st;
    CORE_UNLOCK();
}

static void apply_command(const cmd_t *c, const ae_clock_t *clk)
{
    switch (c->kind) {
    case CMD_ACK:
        ae_dismiss(&g_engine, clk);
        break;
    case CMD_SNOOZE:
        ae_snooze(&g_engine, clk, c->arg);
        break;
    case CMD_TEST:
        ae_test_start(&g_engine, (cygm_alarm_kind_t)c->arg, clk);
        break;
    }
}

static void tick_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();
    for (;;) {
        // Wake once a second, or at once when a command arrives.
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        int64_t now_ms = core_now_ms();

        // A battery reading every 5 s; the UI redraws only when what the status row shows changed.
        if (core_battery_step(now_ms)) {
            CORE_LOCK();     // CORE_UNLOCK() bumps the snapshot seq
            CORE_UNLOCK();
        }

        // Takes the engine lock and then the core lock itself, and may write NVS.
        settings_apply_staged();

        xSemaphoreTake(g_engine_lock, portMAX_DELAY);
        // The number is withdrawn from display once the data is 30 min old, whether or not
        // fetches are still happening (with Wi-Fi down they are not). Decided under the engine
        // lock, after the settings apply that may wait on NVS: a reading stored meanwhile reaches
        // the engine only after this lock is released, so a stale decision never withdraws it.
        CORE_LOCK();
        int32_t age = core_age_s_locked(now_ms);
        bool invalidate = g_core.data_valid && age > RR_INVALIDATE_S;
        if (invalidate) g_core.data_valid = false;
        CORE_UNLOCK();
        if (invalidate) {
            ESP_LOGW(TAG, "SAFETY: data is %d min old, withdrawn from display", (int)(age / 60));
            ae_set_data_state(&g_engine, false, false);
        }
        ae_clock_t clk = make_clock(now_ms);
        cmd_t c;
        while (xQueueReceive(s_cmd_queue, &c, 0) == pdTRUE) apply_command(&c, &clk);
        if (xTaskGetTickCount() - last_wake >= pdMS_TO_TICKS(1000)) {
            last_wake = xTaskGetTickCount();
            ae_tick(&g_engine, &clk);
        }
        publish_alarm(now_ms);
        xSemaphoreGive(g_engine_lock);
    }
}

/* ---------------- boot ---------------- */

void core_start(void)
{
    if (g_core_lock != NULL) return;
    g_core_lock = xSemaphoreCreateMutex();
    g_engine_lock = xSemaphoreCreateMutex();
    s_signin_lock = xSemaphoreCreateMutex();
    s_cmd_queue = xQueueCreate(8, sizeof(cmd_t));
    net_lock_init();
    if (!g_core_lock || !g_engine_lock || !s_signin_lock || !s_cmd_queue) {
        ESP_LOGE(TAG, "Core start failed: out of memory");
        return;
    }
    ae_init(&g_engine, NULL, NULL);
    g_core.thresholds = core_thresholds_from(&g_engine);
    core_update_start();   // before core_net, which drives it
    g_core.delta_mgdl = INT16_MIN;

    // Settings and the network come up in the network task, so app_main is not held up by
    // NVS, the littlefs mount (a first boot formats it) or the Wi-Fi driver.
    if (xTaskCreatePinnedToCore(core_net_task, "core_net", NET_TASK_STACK, NULL, CORE_TASK_PRIO - 1,
                                &g_net_task, CORE_TASK_CORE) != pdPASS ||
        xTaskCreatePinnedToCore(tick_task, "core_tick", TICK_TASK_STACK, NULL, CORE_TASK_PRIO,
                                &s_tick_task, CORE_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "Core start failed: task creation");
        return;
    }
    ESP_LOGI(TAG, "Core started");
}

#endif /* !CONFIG_CYGM_MODEL_FAKE */
