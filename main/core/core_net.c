/*
 * The network task: Wi-Fi, SNTP, the glucose schedule, sign-in requests, the operations
 * service's work (core_ops.h) and weather, all in one task and in that order, so no two network
 * operations ever overlap. Ported from the shipped firmware's wifi_task
 * (tasks/background_tasks.c), glucose_update_task (main.c) and weather_update_task
 * (features/weather_system.c), minus the RAM choreography: no tasks are deleted, no client is
 * closed for another module, the boot sign-in is this task's first cycle.
 *
 * Every provider and HTTP call below happens between net_lock_take() and net_lock_give(). A Wi-Fi
 * join, a sign-in or a place search runs to its end inside this task (seconds to a minute); the
 * screens only poll the ticket.
 */
#include "sdkconfig.h"

#if !CONFIG_CYGM_MODEL_FAKE

#include <math.h>
#include <string.h>
#include <strings.h>

#include "core_days.h"
#include "core_history.h"
#include "core_internal.h"
#include "core_mem.h"
#include "core_ops.h"
#include "core_sd.h"
#include "core_update.h"
#include "cygm_settings.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_system.h"
#include "geocoding_api.h"
#include "heartbeat.h"
#include "libre_api.h"
#include "net_diag.h"
#include "net_lock.h"
#include "nvs.h"
#include "nvs_config.h"
#include "ops_rules.h"
#include "providers.h"
#include "reading_rules.h"
#include "settings_internal.h"
#include "settings_schema.h"   /* ss_wx_minutes(): the weather row's index -> minutes */
#include "url_rules.h"
#include "time_sntp.h"
#include "tz_rules.h"
#include "weather.h"
#include "wifi_manager.h"

static const char *TAG = "CORE_NET";

#define WIFI_NONE_SAVED_MS   60000   /* nothing saved: look again this often */
#define WX_RETRY_MS          60000
#define LOCK_TIMEOUT_MS      10000
#define FETCH_MIN_GAP_MS     (RR_POLL_S * 1000)   /* Dexcom refuses faster polling */
#define LADDER_RETRIES       0       /* the reconnect ladder is the retry */
#define JOIN_RETRIES         1       /* one driver reconnect inside a user's join */
#define SNTP_WAIT_MS         10000   /* a join's internet check waits this long for the clock */
#define SCAN_TIMEOUT_MS      15000
#define RESET_SHOW_MS        1500    /* the result stays on screen this long before the restart */
#define NVS_NS               "cygm"
#define RESET_KEYS_MAX       128
#define RESET_ERASE_SLICE    (64 * 1024)   /* one flash block per erase call, then a yield */

_Static_assert(CORE_OPS_MAX_PLACES == MAX_GEOCODE_RESULTS, "place list size");

/* Bench only (console_mem.c, MEM-M1): a shorter gap lets a test run many fetch cycles in a short time.
 * Never set outside a test; the Dexcom provider refuses polling faster than the default. */
static volatile uint32_t s_fetch_gap_ms = FETCH_MIN_GAP_MS;

static bool s_libre_restore_tried;
static bool s_seeded;                 /* the last reading is the boot seed, not a fetched one */
static bool s_time_logged;
static int64_t s_next_fetch_ms;
static bool s_fetch_requested;
static int64_t s_wx_next_ms;
static int64_t s_wx_last_ms;          /* last successful weather fetch, 0 = none */
static weather_settings_t s_wx_cfg;
static ops_hold_t s_hold;             /* SRC-2: automatic sign-in after a rejection */
static uint16_t s_src_reason;         /* the source's last reason, for cygm_source_status() */
static char s_place_query[101];       /* the search behind the stored place results */
/* The zone this task last applied (time_apply_tz, the Wi-Fi country). Never g_core.tz: the settings
 * service writes that before it notifies, so comparing with it would never see a change. */
static char s_zone_applied[MAX_TIMEZONE_LEN];
static uint8_t s_mem_skips;           /* glucose cycles in a row the memory gate skipped */
static bool s_ops_storage_failed;     /* the last write an operation made failed (STORAGE fault) */

/* The reconnect ladder (NET-2). */
static struct {
    bool     boot_done;               /* the boot pass tried every saved network once */
    int      boot_idx;
    uint32_t failures;                /* failed attempts since the link dropped */
    int64_t  next_ms;
    bool     was_up;
    bool     last_ok_noted;
    char     current[CYGM_MAX_SSID_LEN];   /* the network the device is on */
} s_wifi;

static bool s_scanning;
static int64_t s_scan_started_ms;
static ops_scan_in_t *s_scan_raw;     /* PSRAM, OPS_SCAN_IN_MAX records */

/* ---------------- notices ---------------- */

static void set_reason(uint16_t r)
{
    CORE_LOCK();
    bool changed = g_core.last_reason != r;
    g_core.last_reason = r;
    if (changed) CORE_UNLOCK(); else xSemaphoreGive(g_core_lock);
}

/* MEM_SKIP, CLOCK_UNSET and STORAGE from what this task knows (ops_faults_apply()); every pass. */
static void publish_faults(void)
{
    const ops_fault_in_t in = {
        .mem_skips = s_mem_skips,
        .clock_set = time_synced(),
        .ops_storage_failed = s_ops_storage_failed,
        .settings_failed = settings_last_error() != ESP_OK,
    };
    CORE_LOCK();
    uint32_t f = ops_faults_apply(g_core.faults, &in);
    bool changed = f != g_core.faults;
    g_core.faults = f;
    if (changed) CORE_UNLOCK(); else xSemaphoreGive(g_core_lock);
}

/* An operation's write: its outcome sets or clears that half of the STORAGE fault. */
static void note_ops_write(bool ok) { s_ops_storage_failed = !ok; }

static bool is_wifi_reason(uint16_t r) { return r >= CYGM_R_WIFI_WRONG_PASSWORD && r <= CYGM_R_WIFI_TIMEOUT; }

/* The source view for the account page: masked account, region, last reason. */
static void publish_source(void)
{
    CORE_LOCK();
    cgm_provider_t p = g_core.provider;
    bool configured = g_core.configured;
    xSemaphoreGive(g_core_lock);
    cygm_source_status_t st;
    memset(&st, 0, sizeof(st));
    st.configured = configured;
    st.source = (cygm_source_t)p;
    char account[128];
    prov_account(p, account, sizeof(account));
    ops_mask_account(account, st.account_masked, sizeof(st.account_masked));
    ops_wipe(account, sizeof(account));
    if (p == CGM_PROVIDER_DEXCOM) {
        int region = nvs_get_dexcom_region();   // -1 unknown; the view says 0 for that
        st.region = (region >= 0 && region <= 2) ? (uint8_t)(region + 1) : 0;
    }
    st.last_reason = s_src_reason;
    core_ops_set_source(&st);
}

/* A glucose cycle's outcome: the snapshot's last reason, the AUTH fault and the source view.
 * auth: 1 the credentials were refused, 0 the service accepted them, -1 unknown (an outage). */
static void note_source_result(uint16_t reason, int auth, bool good_reading)
{
    s_src_reason = reason;
    time_t now = time(NULL);
    core_ops_source_result(reason, good_reading && tz_time_plausible(now) ? now : 0);
    CORE_LOCK();
    uint32_t f = g_core.faults;
    if (auth == 1) f |= CYGM_FAULT_AUTH;
    if (auth == 0) f &= ~CYGM_FAULT_AUTH;
    bool changed = f != g_core.faults || g_core.last_reason != reason;
    g_core.faults = f;
    g_core.last_reason = reason;
    if (changed) CORE_UNLOCK(); else xSemaphoreGive(g_core_lock);
}

/* ---------------- settings ---------------- */

static void apply_zone(const char *tz, bool have_coords, float lon, bool save)
{
    CORE_LOCK();
    snprintf(g_core.tz, sizeof(g_core.tz), "%s", tz);
    bool dst = g_core.dst, h24 = g_core.hour24;
    CORE_UNLOCK();
    // Through the settings service when it carries the zone, so its cache stays right; the
    // NVS wrapper otherwise (and the service writes the same keys).
    if (save && cygm_setting_set_s(CYGM_SETTING_PLACE_TIMEZONE, tz) != CYGM_SET_OK) {
        nvs_save_time_settings(tz, dst, h24);
    }
    time_apply_tz(tz, have_coords, lon);
    wifi_manager_apply_country(tz);
    snprintf(s_zone_applied, sizeof(s_zone_applied), "%s", tz);
}

/* The weather interval the settings cache holds, in minutes (the row holds an index into
 * 15/30/60); -1 when the cache does not answer. */
static int cached_weather_minutes(void)
{
    int32_t index;
    return settings_cache_i(CYGM_SETTING_PLACE_WEATHER_MIN, &index) ? ss_wx_minutes(index) : -1;
}

static void load_settings(void)
{
    cgm_alarms_t alarms;
    cygm_alarm_ext_t ext;
    nvs_load_alarm_settings(&alarms);
    nvs_load_alarm_ext(&ext);
    if (cygm_alarm_ext_adopt_predict(&ext, &alarms)) nvs_save_alarm_ext(&ext);
    if (ext.rate_enabled) {
        // The contract has no alarm kind for a rate-of-change alert, so the UI could not show
        // what is sounding. Off until it does; the setting itself is left as stored.
        ESP_LOGW(TAG, "Rate-of-change alert is set but not available in this build");
        ext.rate_enabled = 0;
    }
    xSemaphoreTake(g_engine_lock, portMAX_DELAY);
    ae_set_settings(&g_engine, &alarms, &ext);
    cygm_thresholds_t thr = core_thresholds_from(&g_engine);
    xSemaphoreGive(g_engine_lock);

    time_settings_t ts;
    bool have_ts = nvs_load_time_settings(&ts) == ESP_OK;
    memset(&s_wx_cfg, 0, sizeof(s_wx_cfg));
    nvs_load_weather_settings(&s_wx_cfg);
    // The zone and the weather interval come from the settings cache; NVS only while the
    // cache does not carry them.
    char zone[MAX_TIMEZONE_LEN];
    if (!settings_cache_s(CYGM_SETTING_PLACE_TIMEZONE, zone, sizeof(zone)) || zone[0] == '\0') {
        snprintf(zone, sizeof(zone), "%s", have_ts ? ts.timezone : "America/New_York");
    }
    int wmin = cached_weather_minutes();
    if (wmin >= 5 && wmin <= 90) s_wx_cfg.update_interval_min = (uint8_t)wmin;

    CORE_LOCK();
    g_core.thresholds = thr;
    g_core.provider = prov_load_selected();
    g_core.configured = prov_has_credentials(g_core.provider);
    snprintf(g_core.tz, sizeof(g_core.tz), "%s", zone);
    g_core.dst = have_ts ? ts.dst_enabled : true;
    g_core.hour24 = have_ts ? ts.format_24hr : false;
    g_core.mmol = nvs_get_glucose_mmol();
    g_core.dmy = nvs_get_date_dmy();
    g_core.celsius = s_wx_cfg.temp_celsius;
    cgm_provider_t p = g_core.provider;
    bool configured = g_core.configured;
    CORE_UNLOCK();

    time_apply_tz(zone, s_wx_cfg.coords_valid, s_wx_cfg.longitude);   // the Wi-Fi country follows in wifi_manager_init()
    snprintf(s_zone_applied, sizeof(s_zone_applied), "%s", zone);
    ESP_LOGI(TAG, "Provider %s, %s", prov_name(p), configured ? "credentials stored" : "not configured");
}

/* NET_EVT_SETTINGS: a setting this task uses was applied. */
static void apply_settings_change(void)
{
    char tz[MAX_TIMEZONE_LEN];
    if (!settings_cache_s(CYGM_SETTING_PLACE_TIMEZONE, tz, sizeof(tz))) tz[0] = '\0';
    int wmin = cached_weather_minutes();
    ops_settings_delta_t d = ops_settings_delta(s_zone_applied, s_wx_cfg.update_interval_min, tz, wmin);
    if (d.zone) {
        ESP_LOGI(TAG, "Timezone changed in settings [%s]", tz);
        apply_zone(tz, s_wx_cfg.coords_valid, s_wx_cfg.longitude, false);
    }
    if (d.weather) {
        s_wx_cfg.update_interval_min = (uint8_t)wmin;
        if (s_wx_last_ms) s_wx_next_ms = s_wx_last_ms + (int64_t)wmin * 60000;
        ESP_LOGI(TAG, "Weather every %d min", wmin);
    }
}

/* ---------------- Wi-Fi ---------------- */

static void wake_self(void)
{
    if (g_net_task) xTaskNotify(g_net_task, NET_EVT_OPS, eSetBits);
}

static void wifi_publish(bool up)
{
    int8_t rssi = up ? wifi_manager_rssi() : 0;
    CORE_LOCK();
    bool changed = g_core.wifi != up || g_core.rssi != rssi;
    g_core.wifi = up;
    g_core.rssi = rssi;
    if (changed) CORE_UNLOCK(); else xSemaphoreGive(g_core_lock);
}

static void publish_saved(void)
{
    cygm_wifi_list_t list;
    wifi_manager_load_list(&list);
    core_ops_set_saved(&list);
    ops_wipe(&list, sizeof(list));
}

/* An address was obtained on `ssid`. */
static void on_connected(const char *ssid)
{
    char last[CYGM_MAX_SSID_LEN];
    wifi_manager_last_good(last, sizeof(last));
    if (strcmp(last, ssid) != 0) wifi_manager_set_last_good(ssid);
    snprintf(s_wifi.current, sizeof(s_wifi.current), "%s", ssid);
    s_wifi.failures = 0;
    s_wifi.boot_done = true;
    s_wifi.was_up = true;
    s_wifi.last_ok_noted = false;
    time_sntp_start();
    CORE_LOCK();
    bool clear = is_wifi_reason(g_core.last_reason);
    xSemaphoreGive(g_core_lock);
    if (clear) set_reason(CYGM_R_NONE);
}

/* One step of the boot pass or the ladder: a single attempt on the network it picks. */
static void ladder_attempt(void)
{
    cygm_wifi_list_t list;
    wifi_manager_load_list(&list);
    char last[CYGM_MAX_SSID_LEN];
    wifi_manager_last_good(last, sizeof(last));
    uint8_t order[OPS_WIFI_MAX];
    int n = ops_wl_order((const ops_wlist_t *)&list, last, order);
    if (n == 0) {
        ops_wipe(&list, sizeof(list));
        s_wifi.boot_done = true;
        s_wifi.next_ms = core_now_ms() + WIFI_NONE_SAVED_MS;
        return;
    }
    // At boot every saved network once, the last good one first (direct, so a hidden network
    // is found too); after that the ladder's pick.
    int pick = s_wifi.boot_done ? ops_backoff_pick(s_wifi.failures, n) : (s_wifi.boot_idx < n ? s_wifi.boot_idx : 0);
    const cygm_wifi_entry_t *e = &list.net[order[pick]];
    char ssid[CYGM_MAX_SSID_LEN];
    memcpy(ssid, e->ssid, sizeof(ssid));
    ssid[sizeof(ssid) - 1] = '\0';
    ESP_LOGI(TAG, "Wi-Fi attempt: network %d of %d (%s, %u failed since the drop)", pick + 1, n,
             s_wifi.boot_done ? "reconnect" : "boot", (unsigned)s_wifi.failures);
    ops_attempt_t a;
    wifi_manager_attempt(e->ssid, e->pass, LADDER_RETRIES, (e->flags & CYGM_WIFI_F_WPA2_ONLY) != 0, &a);
    ops_wipe(&list, sizeof(list));
    if (a.got_ip) {
        on_connected(ssid);
        return;
    }
    set_reason(ops_wifi_reason(&a, false));   // the Wi-Fi status page says why
    if (!s_wifi.boot_done) {
        if (++s_wifi.boot_idx < n) {
            s_wifi.next_ms = core_now_ms();
            return;
        }
        s_wifi.boot_done = true;
        s_wifi.failures = 1;
    } else {
        s_wifi.failures++;
    }
    uint32_t delay = ops_backoff_ms(s_wifi.failures, esp_random());
    s_wifi.next_ms = core_now_ms() + delay;
    ESP_LOGW(TAG, "Wi-Fi not connected (reason %u); next attempt in %u s", (unsigned)ops_wifi_reason(&a, false),
             (unsigned)(delay / 1000));
}

static void wifi_step(void)
{
    bool up = wifi_manager_is_connected();
    int64_t now_ms = core_now_ms();
    if (core_ops_retry_requested() && !up) {
        s_wifi.failures = 0;
        s_wifi.next_ms = now_ms;
    }
    if (s_wifi.was_up && !up) {
        // Never paused: no Wi-Fi, no glucose. The first retry is immediate.
        ESP_LOGW(TAG, "Wi-Fi link lost; reconnecting");
        s_wifi.failures = 0;
        s_wifi.next_ms = now_ms;
    }
    s_wifi.was_up = up;
    if (!up && !s_scanning && now_ms >= s_wifi.next_ms) {
        ladder_attempt();
        up = wifi_manager_is_connected();
    }
    if (up && !s_wifi.last_ok_noted && tz_time_plausible(time(NULL))) {
        core_ops_note_connected(s_wifi.current, time(NULL));
        s_wifi.last_ok_noted = true;
    }
    wifi_publish(up);
}

/* ---------------- operations: Wi-Fi ---------------- */

static void scan_step(void)
{
    if (s_scanning) {
        bool timed_out = core_now_ms() - s_scan_started_ms > SCAN_TIMEOUT_MS;
        if (!wifi_manager_scan_done() && !timed_out) return;
        s_scanning = false;
        int n = (!timed_out && s_scan_raw) ? wifi_manager_scan_collect(s_scan_raw, OPS_SCAN_IN_MAX) : 0;
        if (timed_out) {
            esp_wifi_scan_stop();
            esp_wifi_clear_ap_list();
        }
        cygm_wifi_list_t list;
        wifi_manager_load_list(&list);
        cygm_ap_t out[OPS_SCAN_MAX];
        size_t m = ops_scan_collapse(s_scan_raw, (size_t)n, (const ops_wlist_t *)&list, out, OPS_SCAN_MAX);
        ops_wipe(&list, sizeof(list));
        core_ops_set_scan(out, m);
        ESP_LOGI(TAG, "Scan: %d records, %u networks listed", n, (unsigned)m);
        core_ops_finish(OPK_SCAN, !timed_out, timed_out ? CYGM_R_WIFI_TIMEOUT : CYGM_R_NONE);
        return;
    }
    core_ops_args_t a;
    if (!core_ops_take(OPK_SCAN, &a)) return;
    if (s_scan_raw != NULL && wifi_manager_scan_start() == ESP_OK) {
        s_scanning = true;
        s_scan_started_ms = core_now_ms();
    } else {
        core_ops_finish(OPK_SCAN, false, CYGM_R_BUSY);
    }
}

typedef struct {
    char prev[CYGM_MAX_SSID_LEN];   /* the network the device was on before the join, "" if none */
} join_ctx_t;

static void j_attempt(void *ctx, const char *ssid, const char *pass, bool hidden, ops_attempt_t *out)
{
    (void)ctx;
    (void)hidden;   // the attempt always names the network directly, so hidden needs nothing more
    // A network already saved keeps its WPA2-only mark when it is joined again.
    cygm_wifi_list_t list;
    wifi_manager_load_list(&list);
    int i = ops_wl_find((const ops_wlist_t *)&list, ssid);
    bool wpa2_only = i >= 0 && (list.net[i].flags & CYGM_WIFI_F_WPA2_ONLY) != 0;
    ops_wipe(&list, sizeof(list));
    wifi_manager_attempt(ssid, pass, JOIN_RETRIES, wpa2_only, out);
}

static bool j_internet(void *ctx)
{
    (void)ctx;
    time_sntp_start();
    if (!wifi_manager_dns_ok()) return false;
    for (int waited = 0; !time_synced() && waited < SNTP_WAIT_MS; waited += 250) vTaskDelay(pdMS_TO_TICKS(250));
    return time_synced();
}

static bool j_save(void *ctx, const char *ssid, const char *pass)
{
    (void)ctx;
    cygm_wifi_list_t list;
    wifi_manager_load_list(&list);
    bool ok = ops_wl_upsert((ops_wlist_t *)&list, ssid, pass) >= 0 && wifi_manager_save_list(&list) == ESP_OK;
    ops_wipe(&list, sizeof(list));
    if (wifi_manager_set_last_good(ssid) != ESP_OK) ok = false;
    publish_saved();
    return ok;
}

static void j_rejoin(void *ctx)
{
    const join_ctx_t *j = ctx;
    bool up = false;
    if (j->prev[0] != '\0') {
        cygm_wifi_list_t list;
        wifi_manager_load_list(&list);
        int i = ops_wl_find((const ops_wlist_t *)&list, j->prev);
        if (i >= 0) {
            ops_attempt_t a;
            wifi_manager_attempt(list.net[i].ssid, list.net[i].pass, JOIN_RETRIES,
                                 (list.net[i].flags & CYGM_WIFI_F_WPA2_ONLY) != 0, &a);
            up = a.got_ip;
        }
        ops_wipe(&list, sizeof(list));
        if (up) on_connected(j->prev);
    }
    if (!up) {
        s_wifi.failures = 0;
        s_wifi.next_ms = core_now_ms();
    }
}

static void join_step(void)
{
    core_ops_args_t a;
    if (s_scanning || !core_ops_take(OPK_JOIN, &a)) return;   // after the scan: the radio is busy
    join_ctx_t ctx;
    snprintf(ctx.prev, sizeof(ctx.prev), "%s", wifi_manager_is_connected() ? s_wifi.current : "");
    const ops_join_ops_t ops = {&ctx, j_attempt, j_internet, j_save, j_rejoin};
    ops_join_result_t r = ops_join_run(&ops, a.ssid, a.pass, a.hidden);
    if (r.connected) on_connected(a.ssid);
    ops_wipe(&a, sizeof(a));
    if (r.connected) note_ops_write(r.saved);
    ESP_LOGI(TAG, "Join: connected=%d saved=%d reason=%u", r.connected, r.saved, (unsigned)r.reason);
    // Connected but not saved ends FAILED with CYGM_R_STORAGE: the screen must not say "saved".
    core_ops_finish(OPK_JOIN, r.connected && r.saved, r.reason);
    wifi_publish(wifi_manager_is_connected());
}

static void forget_step(void)
{
    core_ops_args_t a;
    if (!core_ops_take(OPK_FORGET, &a)) return;
    cygm_wifi_list_t list;
    wifi_manager_load_list(&list);
    bool found = ops_wl_forget((ops_wlist_t *)&list, a.ssid);
    esp_err_t err = found ? wifi_manager_save_list(&list) : ESP_OK;
    ops_wipe(&list, sizeof(list));
    if (found && err == ESP_OK) {
        char last[CYGM_MAX_SSID_LEN];
        wifi_manager_last_good(last, sizeof(last));
        if (strcmp(last, a.ssid) == 0) wifi_manager_set_last_good("");
        if (strcmp(s_wifi.current, a.ssid) == 0) {
            // Leave it, or the link stays up on a network that is no longer saved.
            s_wifi.current[0] = '\0';
            if (wifi_manager_is_connected()) wifi_manager_disconnect();
        }
    }
    if (found) note_ops_write(err == ESP_OK);
    publish_saved();
    ops_wipe(&a, sizeof(a));
    core_ops_finish(OPK_FORGET, found && err == ESP_OK,
                    !found ? CYGM_R_BAD_INPUT : (err != ESP_OK ? CYGM_R_STORAGE : CYGM_R_NONE));
}

static void priority_step(void)
{
    core_ops_args_t a;
    if (!core_ops_take(OPK_PRIORITY, &a)) return;
    cygm_wifi_list_t list;
    wifi_manager_load_list(&list);
    bool found = ops_wl_set_priority((ops_wlist_t *)&list, a.ssid, a.priority);
    esp_err_t err = found ? wifi_manager_save_list(&list) : ESP_OK;
    ops_wipe(&list, sizeof(list));
    if (found) note_ops_write(err == ESP_OK);
    publish_saved();
    core_ops_finish(OPK_PRIORITY, found && err == ESP_OK,
                    !found ? CYGM_R_BAD_INPUT : (err != ESP_OK ? CYGM_R_STORAGE : CYGM_R_NONE));
}

/* ---------------- glucose ---------------- */

static void store_reading(const cgm_glucose_t *g, int64_t now_ms)
{
    time_t now = time(NULL);
    bool synced = tz_time_plausible(now);
    int32_t age0 = rr_age_at_receipt(g->timestamp, synced, now);

    CORE_LOCK();
    g_core.delta_mgdl = rr_delta(g->value, g->timestamp, g_core.ever_received && !s_seeded, g_core.mgdl,
                                 g_core.reading_time);
    s_seeded = false;
    g_core.mgdl = g->value;
    g_core.trend = g->trend;
    g_core.reading_time = g->timestamp;
    g_core.age_at_receipt_s = age0;
    g_core.stamp_ms = now_ms;
    g_core.ever_received = true;
    g_core.data_valid = true;
    CORE_UNLOCK();

    core_history_add(g->timestamp, g->value);
    ESP_LOGI(TAG, "Fetch: %d mg/dL, %s, %d s old", g->value, cgm_trend_description(g->trend), (int)age0);

    cygm_point_t recent[4];
    int n = core_history_recent(recent, 4);
    xSemaphoreTake(g_engine_lock, portMAX_DELAY);
    ae_clock_t c = {
        .mono_ms = now_ms,
        .local_min = synced ? tz_local_minute(now) : -1,
        .age_min = age0 / 60,
        .idle_ms = 0,   // not consulted on a reading
    };
    ae_on_reading(&g_engine, &c, g->value, recent, n);
    ae_status_t st;
    ae_status(&g_engine, now_ms, &st);
    xSemaphoreGive(g_engine_lock);

    CORE_LOCK();
    g_core.alarm = st;
    const cgm_provider_t prov = g_core.provider;
    const int rssi = g_core.wifi ? g_core.rssi : 0;
    CORE_UNLOCK();

    core_sd_log_reading(g->value, (int)g->trend, g->timestamp, (int)prov, synced ? (int)(age0 / 60) : -1, rssi,
                        (int)st.tier);
}

static void set_data_state(bool valid, bool fresh)
{
    xSemaphoreTake(g_engine_lock, portMAX_DELAY);
    ae_set_data_state(&g_engine, valid, fresh);
    xSemaphoreGive(g_engine_lock);
}

static void fetch_done(void)
{
    xSemaphoreTake(g_engine_lock, portMAX_DELAY);
    ae_fetch_done(&g_engine);
    xSemaphoreGive(g_engine_lock);
}

static void publish_engine(int64_t now_ms)   /* engine lock held */
{
    ae_status_t st;
    ae_status(&g_engine, now_ms, &st);
    CORE_LOCK();
    g_core.alarm = st;
    CORE_UNLOCK();
}

/* After a restart the stored history is all the device knows. With a source configured, the last
 * reading is seeded from the newest stored point, withdrawn (data_valid false: never shown or checked
 * as live), so the data-gap ladder runs from that reading's time; with no stored point, or no clock to
 * date it, the age counts from boot. The engine raises a recent stored urgent low (ae_boot_seed). A
 * unit with no source seeds nothing and stays silent. */
static void boot_seed(void)
{
    CORE_LOCK();
    bool configured = g_core.configured;
    xSemaphoreGive(g_core_lock);
    if (!configured) return;

    cygm_point_t newest = {0};
    bool have = core_history_recent(&newest, 1) == 1 && newest.mgdl > 0;
    time_t now = time(NULL);
    bool synced = tz_time_plausible(now);
    bool dated = have && synced && newest.t <= now + RR_FUTURE_SKEW_S;
    int32_t age_s = dated ? rr_age_at_receipt(newest.t, true, now) : -1;
    int64_t now_ms = core_now_ms();

    CORE_LOCK();
    g_core.ever_received = true;
    g_core.data_valid = false;
    g_core.mgdl = have ? newest.mgdl : 0;
    g_core.reading_time = have ? newest.t : 0;
    g_core.delta_mgdl = INT16_MIN;
    g_core.age_at_receipt_s = dated ? age_s : 0;
    g_core.stamp_ms = dated ? now_ms : 0;   // 0: counted from boot
    CORE_UNLOCK();
    s_seeded = true;
    if (dated) {
        ESP_LOGI(TAG, "Boot: last stored reading %d mg/dL, %d min old, withdrawn", newest.mgdl, (int)(age_s / 60));
    } else {
        ESP_LOGI(TAG, "Boot: %s; the data age counts from boot", have ? "last stored reading undated" : "no stored reading");
    }

    xSemaphoreTake(g_engine_lock, portMAX_DELAY);
    ae_clock_t c = {
        .mono_ms = now_ms,
        .local_min = synced ? tz_local_minute(now) : -1,
        .age_min = dated ? age_s / 60 : -1,
        .idle_ms = 0,
    };
    ae_boot_seed(&g_engine, &c, have ? newest.mgdl : 0);
    publish_engine(now_ms);
    xSemaphoreGive(g_engine_lock);
}

/* A sign-out, or a sign-in to another account: the previous account's alarms end with its data. */
static void source_changed(void)
{
    s_seeded = false;
    xSemaphoreTake(g_engine_lock, portMAX_DELAY);
    ae_source_changed(&g_engine);
    publish_engine(core_now_ms());
    xSemaphoreGive(g_engine_lock);
}

static bool cycle_failed(void)
{
    CORE_LOCK();
    bool failed = g_core.fetch_failed || g_core.auth_failed;
    CORE_UNLOCK();
    return failed;
}

void core_net_set_fetch_gap(uint32_t ms) { s_fetch_gap_ms = ms ? ms : FETCH_MIN_GAP_MS; }

/* One glucose cycle. Returns the seconds until the next one. */
static int glucose_cycle(void)
{
    CORE_LOCK();
    cgm_provider_t p = g_core.provider;
    CORE_UNLOCK();

    bool configured = prov_has_credentials(p);
    CORE_LOCK();
    g_core.configured = configured;
    CORE_UNLOCK();
    if (!configured) return RR_POLL_S;

    // Certificates are checked against the clock, so nothing is fetched before SNTP.
    if (!time_synced()) {
        if (!s_time_logged) ESP_LOGI(TAG, "Waiting for SNTP before the first fetch");
        s_time_logged = true;
        return 5;
    }
    bool skipped = !core_mem_ok("glucose fetch");
    s_mem_skips = ops_skip_count(s_mem_skips, skipped);   // three in a row raise MEM_SKIP (R6)
    if (skipped) {
        note_source_result(CYGM_R_SRC_LOW_MEMORY, -1, false);
        return RR_POLL_S;
    }
    if (!net_lock_take(LOCK_TIMEOUT_MS)) {
        ESP_LOGE(TAG, "Network lock not available for the glucose fetch");
        return RR_POLL_S;
    }

    net_diag_clear();
    esp_err_t auth = ESP_OK;
    bool held = false;
    if (!prov_is_authenticated(p)) {
        if (p == CGM_PROVIDER_LIBRE && !s_libre_restore_tried) {
            s_libre_restore_tried = true;
            libre_restore_session();   // the saved token, verified; falls through to a sign-in
        }
        if (!prov_is_authenticated(p)) {
            if (ops_hold_allows_auto(&s_hold, core_now_ms())) {
                ESP_LOGI(TAG, "Signing in to %s from stored credentials", prov_name(p));
                auth = prov_authenticate_stored(p);
                ops_hold_note(&s_hold, auth, core_now_ms());
            } else {
                held = true;
            }
        }
    } else if (prov_needs_refresh(p)) {
        ESP_LOGI(TAG, "Proactive session refresh");
        esp_err_t r = prov_authenticate_stored(p);
        if (r != ESP_OK && !prov_is_authenticated(p)) {
            auth = r;
            ops_hold_note(&s_hold, auth, core_now_ms());
        }
    }

    if (held) {
        // SRC-2: the stored credentials were refused, and asking again every cycle is how an
        // account gets locked. The data state stays "sign in again" until the hold ends or the
        // user signs in.
        net_lock_give();
        ESP_LOGW(TAG, "Automatic sign-in held after a rejection (%d min left)",
                 (int)((s_hold.until_ms - core_now_ms()) / 60000) + 1);
        return RR_POLL_S;
    }

    cgm_glucose_t g;
    memset(&g, 0, sizeof(g));
    esp_err_t ret = ESP_FAIL;
    if (auth == ESP_OK) ret = prov_fetch(p, &g);
    ops_net_class_t cls = net_diag_last();

    int64_t now_ms = core_now_ms();
    time_t now = time(NULL);
    bool signal_loss = false;

    CORE_LOCK();
    bool have_last = g_core.ever_received && !s_seeded;   // the boot seed is not a fetched reading
    time_t last_t = g_core.reading_time;
    xSemaphoreGive(g_core_lock);

    if (auth != ESP_OK) {
        bool rejected = prov_err_is_rejection(auth);
        ESP_LOGW(TAG, "Sign-in failed: %s%s", esp_err_to_name(auth), rejected ? " (credentials refused)" : "");
        CORE_LOCK();
        if (auth == ESP_ERR_NOT_FOUND) g_core.configured = false;
        g_core.auth_failed = rejected;
        g_core.fetch_failed = !rejected && auth != ESP_ERR_NOT_FOUND;
        if (rejected) g_core.data_valid = false;
        g_core.failures++;
        bool valid = g_core.data_valid;
        CORE_UNLOCK();
        set_data_state(valid, false);
        uint16_t reason = auth == ESP_ERR_NOT_FOUND ? CYGM_R_NONE : ops_src_reason(auth, cls);
        if (p == CGM_PROVIDER_NIGHTSCOUT && auth == ESP_ERR_INVALID_ARG) {
            // A stored plain-http address to a public host (from an older build) is refused by the provider.
            char account[128];
            prov_account(p, account, sizeof(account));
            if (url_check_nightscout(account) != URL_SCHEME_OK) reason = CYGM_R_SRC_HTTP_NOT_LOCAL;
            ops_wipe(account, sizeof(account));
        }
        note_source_result(reason, rejected ? 1 : -1, false);
    } else if (ret == ESP_OK && g.valid) {
        rr_verdict_t v = rr_check(g.value, g.timestamp, tz_time_plausible(now), now, have_last, last_t);
        CORE_LOCK();
        g_core.auth_failed = false;
        g_core.fetch_failed = false;
        g_core.failures = 0;
        bool valid = g_core.data_valid;
        CORE_UNLOCK();
        ops_hold_note(&s_hold, ESP_OK, now_ms);
        note_source_result(CYGM_R_NONE, 0, true);
        if (v == RR_ACCEPT) {
            store_reading(&g, now_ms);
        } else {
            static const char *const why[] = {"", "duplicate", "out of order", "implausible", "dated ahead of the clock"};
            ESP_LOGI(TAG, "Reading not stored: %s", why[v]);
            if (v == RR_IMPLAUSIBLE || v == RR_FUTURE) set_data_state(valid, false);
        }
    } else if (ret == ESP_OK) {
        // The service answered but has no fresh reading (warm-up, signal loss): the connection
        // is healthy, so no back-off.
        signal_loss = (g.status == GLUCOSE_STATUS_SIGNAL_LOSS);
        CORE_LOCK();
        g_core.auth_failed = false;
        g_core.fetch_failed = false;
        g_core.failures = 0;
        bool valid = g_core.data_valid;
        CORE_UNLOCK();
        set_data_state(valid, false);
        note_source_result(CYGM_R_NONE, 0, false);
        ESP_LOGW(TAG, "No fresh reading (status %d)", g.status);
    } else {
        bool rejected = (g.status == GLUCOSE_STATUS_NOT_AUTHENTICATED) && prov_err_is_rejection(ret) &&
                        !prov_is_authenticated(p);
        signal_loss = (g.status == GLUCOSE_STATUS_SIGNAL_LOSS);
        CORE_LOCK();
        if (g.status == GLUCOSE_STATUS_NOT_AUTHENTICATED) g_core.data_valid = false;
        g_core.auth_failed = rejected;
        g_core.fetch_failed = !rejected;
        g_core.failures++;
        bool valid = g_core.data_valid;
        CORE_UNLOCK();
        set_data_state(valid, false);
        if (rejected) ops_hold_note(&s_hold, ret, now_ms);
        // A refusal code that is not a rejection here (a session the provider is renewing, its
        // own poll spacing) is transient: a service error, not a bad password.
        uint16_t reason = (!rejected && (prov_err_is_rejection(ret) || ret == ESP_ERR_NOT_SUPPORTED))
                              ? CYGM_R_SRC_SERVICE_ERROR : ops_src_reason(ret, cls);
        note_source_result(reason, rejected ? 1 : -1, false);
        ESP_LOGW(TAG, "Fetch failed: %s (status %d), reason %u", esp_err_to_name(ret), g.status, (unsigned)reason);
    }

    fetch_done();

    // Close after every cycle (proven on the shipped firmware); a plain-HTTP Nightscout
    // connection stays open unless the cycle failed.
    if (prov_uses_tls(p) || ret != ESP_OK || auth != ESP_OK) prov_close(p);
    net_lock_give();
    if (auth == ESP_OK && ret == ESP_OK) core_update_note_fetch(true, now_ms);   // the service answered

    CORE_LOCK();
    g_core.last_fetch_ms = core_now_ms();
    int failures = g_core.failures;
    CORE_UNLOCK();
    int next = rr_backoff_s(failures, signal_loss);
    if (next > RR_POLL_S) ESP_LOGW(TAG, "Back-off: next poll in %d s (failures=%d)", next, failures);
    return next;
}

/* ---------------- operations: glucose source ---------------- */

/* Sign in to `p` through prov_switch() (MISTAKES 2026-09-08: nothing is saved and nobody is
 * signed out unless the new sign-in works). Wipes `creds`, success or failure. */
static bool signin_run(cgm_provider_t p, prov_creds_t *creds, uint16_t *reason)
{
    bool ok = false;
    bool same_account = false;   // the provider's stored account is the one signing in
    *reason = CYGM_R_NONE;
    if (p == CGM_PROVIDER_NIGHTSCOUT && url_check_nightscout(creds->a) != URL_SCHEME_OK) {
        // Refused before anything is sent: http would carry the token across the internet in clear.
        *reason = CYGM_R_SRC_HTTP_NOT_LOCAL;
    } else if (!wifi_manager_is_connected()) {
        *reason = CYGM_R_WIFI_TIMEOUT;
    } else if (!time_synced()) {
        *reason = CYGM_R_CLOCK_UNSET;
    } else if (!core_mem_ok("sign-in")) {
        *reason = CYGM_R_SRC_LOW_MEMORY;
    } else if (!net_lock_take(LOCK_TIMEOUT_MS)) {
        *reason = CYGM_R_BUSY;
    } else {
        net_diag_clear();
        char prev[sizeof(creds->a)];
        prov_account(p, prev, sizeof(prev));
        same_account = strcasecmp(prev, creds->a) == 0;
        ops_wipe(prev, sizeof(prev));
        esp_err_t err = prov_switch(p, creds);
        ops_net_class_t cls = net_diag_last();
        net_lock_give();
        ok = err == ESP_OK;
        *reason = ops_src_reason(err, cls);
    }
    ops_wipe(creds, sizeof(*creds));
    if (!ok) {
        ESP_LOGW(TAG, "Sign-in to %s not completed, reason %u; the previous source is untouched", prov_name(p),
                 (unsigned)*reason);
        core_ops_source_result(*reason, 0);
        return false;
    }
    ESP_LOGI(TAG, "Signed in to %s", prov_name(p));

    if (p == CGM_PROVIDER_LIBRE) s_libre_restore_tried = true;   // the new session is live
    CORE_LOCK();
    bool changed = g_core.provider != p;
    bool other_person = changed || !same_account;
    g_core.provider = p;
    g_core.configured = true;
    g_core.auth_failed = false;
    g_core.fetch_failed = false;
    g_core.failures = 0;
    g_core.faults &= ~CYGM_FAULT_AUTH;
    if (!is_wifi_reason(g_core.last_reason)) g_core.last_reason = CYGM_R_NONE;
    if (other_person) {
        // Another account's reading is not this one's previous reading.
        g_core.ever_received = false;
        g_core.data_valid = false;
        g_core.delta_mgdl = INT16_MIN;
    }
    // The old provider's poll spacing does not apply to the new one; the same provider keeps
    // its own (Dexcom refuses a fetch inside 90 s of the last).
    if (changed) g_core.last_fetch_ms = 0;
    CORE_UNLOCK();
    if (other_person) {
        source_changed();          // and its alarms end with them
        core_history_clear();      // the previous account's readings must not mix with this one's
    }
    ops_hold_clear(&s_hold);       // a user's sign-in that worked ends any hold
    s_src_reason = CYGM_R_NONE;
    publish_source();
    s_fetch_requested = true;      // as soon as the 90 s spacing allows
    return true;
}

static void signin_step(void)
{
    cgm_provider_t p;
    prov_creds_t creds;
    uint16_t reason;
    if (core_take_signin(&p, &creds)) {   // the bench console's request (core_request_signin)
        bool ok = signin_run(p, &creds, &reason);
        ESP_LOGI(TAG, "Console sign-in to %s: %s, reason %u", prov_name(p), ok ? "ok" : "failed", (unsigned)reason);
    }
    core_ops_args_t a;
    if (core_ops_take(OPK_SIGNIN, &a)) {
        p = (cgm_provider_t)a.source;
        memcpy(creds.a, a.a, sizeof(creds.a));
        memcpy(creds.b, a.b, sizeof(creds.b));
        ops_wipe(&a, sizeof(a));
        bool ok = signin_run(p, &creds, &reason);
        core_ops_finish(OPK_SIGNIN, ok, reason);
    }
}

static void signout_step(void)
{
    core_ops_args_t a;
    if (!core_ops_take(OPK_SIGNOUT, &a)) return;
    if (!net_lock_take(LOCK_TIMEOUT_MS)) {
        core_ops_finish(OPK_SIGNOUT, false, CYGM_R_BUSY);
        return;
    }
    prov_signout();
    net_lock_give();

    CORE_LOCK();
    g_core.configured = false;
    g_core.auth_failed = false;
    g_core.fetch_failed = false;
    g_core.failures = 0;
    g_core.ever_received = false;
    g_core.data_valid = false;
    g_core.delta_mgdl = INT16_MIN;
    g_core.last_fetch_ms = 0;
    g_core.faults &= ~CYGM_FAULT_AUTH;
    if (!is_wifi_reason(g_core.last_reason)) g_core.last_reason = CYGM_R_NONE;
    CORE_UNLOCK();
    source_changed();              // no source, no reading: the previous account's alarms end
    core_history_clear();          // signing out drops the readings of the account that was signed in
    ops_hold_clear(&s_hold);
    s_src_reason = CYGM_R_NONE;
    s_libre_restore_tried = false;
    publish_source();
    core_ops_finish(OPK_SIGNOUT, true, CYGM_R_NONE);
}

/* ---------------- operations: place ---------------- */

/* false for coordinates that are not a place (geo_coords_valid()); nothing is converted then. */
static bool to_place(const geocode_result_t *r, cygm_place_t *out)
{
    if (!geo_coords_valid(r->latitude, r->longitude)) return false;
    memset(out, 0, sizeof(*out));
    geo_copy_utf8(out->name, sizeof(out->name), r->name);
    geo_copy_utf8(out->admin1, sizeof(out->admin1), r->admin1);
    memcpy(out->country, r->country_code, sizeof(out->country));
    geo_copy_utf8(out->tz, sizeof(out->tz), r->timezone);
    out->lat_u = (int32_t)lroundf(r->latitude * 1000000.0f);
    out->lon_u = (int32_t)lroundf(r->longitude * 1000000.0f);
    return true;
}

static void place_search_step(void)
{
    core_ops_args_t a;
    if (!core_ops_take(OPK_PLACE_SEARCH, &a)) return;
    uint16_t reason = CYGM_R_NONE;
    cygm_place_t out[CORE_OPS_MAX_PLACES];
    size_t n = 0;
    if (!wifi_manager_is_connected()) {
        reason = CYGM_R_WIFI_TIMEOUT;
    } else if (!time_synced()) {
        reason = CYGM_R_CLOCK_UNSET;
    } else if (!net_lock_take(LOCK_TIMEOUT_MS)) {
        reason = CYGM_R_BUSY;
    } else {
        geocode_result_t *res = heap_caps_calloc(MAX_GEOCODE_RESULTS, sizeof(*res), MALLOC_CAP_SPIRAM);
        uint8_t count = 0;
        esp_err_t err = res ? geocoding_search(a.query, res, &count) : ESP_ERR_NO_MEM;
        net_lock_give();
        if (err != ESP_OK) reason = CYGM_R_PLACE_FAILED;
        else if (count == 0) reason = CYGM_R_PLACE_NONE;
        for (uint8_t i = 0; err == ESP_OK && i < count && n < CORE_OPS_MAX_PLACES; i++) {
            if (to_place(&res[i], &out[n])) n++;
        }
        heap_caps_free(res);
    }
    if (reason == CYGM_R_NONE && n == 0) reason = CYGM_R_PLACE_NONE;   // every result was unusable
    // A new search replaces the list, so a later choice can only pick from what this query found.
    core_ops_set_places(out, n);
    snprintf(s_place_query, sizeof(s_place_query), "%s", a.query);
    ops_wipe(&a, sizeof(a));
    ESP_LOGI(TAG, "Place search: %u result(s), reason %u", (unsigned)n, (unsigned)reason);
    core_ops_finish(OPK_PLACE_SEARCH, n > 0, reason);
}

static void place_choose_step(void)
{
    core_ops_args_t a;
    if (!core_ops_take(OPK_PLACE_CHOOSE, &a)) return;
    cygm_place_t pl;
    if (!core_ops_place(a.index, &pl)) {
        core_ops_finish(OPK_PLACE_CHOOSE, false, CYGM_R_PLACE_NONE);
        return;
    }
    // The weather store keys a place by its query in a 10-character field that is compared
    // with the key of the coordinates it last resolved; writing the same bounded key to both
    // marks these coordinates as resolved, so the weather fetch uses them as they are.
    char key[MAX_ZIPCODE_LEN];
    geo_copy_utf8(key, sizeof(key), s_place_query);
    char label[MAX_LOCATION_LEN];
    snprintf(label, sizeof(label), "%.30s, %.30s", pl.name, pl.admin1[0] ? pl.admin1 : pl.country);
    float lat = (float)pl.lat_u / 1000000.0f, lon = (float)pl.lon_u / 1000000.0f;
    int32_t c;
    bool celsius = settings_cache_i(CYGM_SETTING_DISPLAY_TEMP_C, &c) ? c != 0 : s_wx_cfg.temp_celsius;
    uint8_t interval = (s_wx_cfg.update_interval_min >= 5 && s_wx_cfg.update_interval_min <= 90)
                           ? s_wx_cfg.update_interval_min : 15;
    esp_err_t err = nvs_save_weather_settings(key, celsius, interval);
    if (err == ESP_OK) err = nvs_save_weather_coords(key, lat, lon, label);
    if (err == ESP_OK) {
        snprintf(s_wx_cfg.zipcode, sizeof(s_wx_cfg.zipcode), "%s", key);
        snprintf(s_wx_cfg.geocoded_zipcode, sizeof(s_wx_cfg.geocoded_zipcode), "%s", key);
        snprintf(s_wx_cfg.location, sizeof(s_wx_cfg.location), "%s", label);
        s_wx_cfg.latitude = lat;
        s_wx_cfg.longitude = lon;
        s_wx_cfg.coords_valid = true;
        s_wx_cfg.temp_celsius = celsius;
        s_wx_cfg.update_interval_min = interval;
        if (pl.tz[0] != '\0') apply_zone(pl.tz, true, lon, true);
        // The old place's weather is not this one's: withdraw it and fetch on the next pass.
        CORE_LOCK();
        g_core.wx_valid = false;
        CORE_UNLOCK();
        s_wx_next_ms = 0;
    }
    note_ops_write(err == ESP_OK);
    // place.name is a read-only row over wx_location, written above through the NVS wrapper.
    settings_reload_ro();
    // Place name and coordinates stay out of the log.
    ESP_LOGI(TAG, "Place chosen [timezone %s]: %s", pl.tz[0] ? pl.tz : "unchanged", esp_err_to_name(err));
    ops_wipe(&a, sizeof(a));
    core_ops_finish(OPK_PLACE_CHOOSE, err == ESP_OK, err == ESP_OK ? CYGM_R_NONE : CYGM_R_STORAGE);
}

/* ---------------- operations: reset ---------------- */

/* Erase every key of the namespace the level names (ops_reset_erases()). Keys are collected
 * first: an iterator must not be open while entries are erased. */
static esp_err_t erase_keys(cygm_reset_level_t level)
{
    char (*keys)[NVS_KEY_NAME_MAX_SIZE] = heap_caps_calloc(RESET_KEYS_MAX, NVS_KEY_NAME_MAX_SIZE, MALLOC_CAP_SPIRAM);
    if (keys == NULL) return ESP_ERR_NO_MEM;
    int n = 0;
    nvs_iterator_t it = NULL;
    esp_err_t res = nvs_entry_find(NVS_DEFAULT_PART_NAME, NVS_NS, NVS_TYPE_ANY, &it);
    while (res == ESP_OK && n < RESET_KEYS_MAX) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        if (ops_reset_erases(level, info.key)) snprintf(keys[n++], NVS_KEY_NAME_MAX_SIZE, "%s", info.key);
        res = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        for (int i = 0; i < n; i++) {
            esp_err_t e = nvs_erase_key(h, keys[i]);
            if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) err = e;
        }
        esp_err_t c = nvs_commit(h);
        if (err == ESP_OK) err = c;
        nvs_close(h);
    }
    heap_caps_free(keys);
    ESP_LOGW(TAG, "Reset: %d keys erased: %s", n, esp_err_to_name(err));
    return err;
}

/* The reading history's partition, wiped to its last byte and given a fresh file system. A
 * format alone writes a new root and leaves the old data blocks readable from the flash. Takes
 * tens of seconds; the slices yield so the idle task (the task watchdog) keeps running. */
static esp_err_t erase_storage(void)
{
    // Unregistered first, so no history save (the restart's included) can write into it. A
    // partition that was never mounted (or a retry after a failure) is not an error.
    esp_err_t err = esp_vfs_littlefs_unregister("storage");
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "storage");
    if (part == NULL) return ESP_ERR_NOT_FOUND;
    ESP_LOGW(TAG, "Reset: erasing the history partition (%u KB)", (unsigned)(part->size / 1024));
    for (size_t off = 0; off < part->size; off += RESET_ERASE_SLICE) {
        size_t len = part->size - off < RESET_ERASE_SLICE ? part->size - off : RESET_ERASE_SLICE;
        err = esp_partition_erase_range(part, off, len);
        if (err != ESP_OK) return err;
        vTaskDelay(1);
    }
    return esp_littlefs_format("storage");
}

static void reset_step(void)
{
    core_ops_args_t a;
    if (!core_ops_take(OPK_RESET, &a)) return;
    cygm_reset_level_t level = a.level;
    ops_wipe(&a, sizeof(a));
    static const char *const name[] = {"settings", "sign out and forget networks", "everything"};
    ESP_LOGW(TAG, "Reset requested: %s", name[level]);
    // Held until the restart: nothing may use a provider while its credentials go.
    net_lock_take(portMAX_DELAY);
    for (int i = 0; i < CGM_PROVIDER_COUNT; i++) prov_close((cgm_provider_t)i);
    esp_err_t err;
    if (level == CYGM_RESET_EVERYTHING) {
        core_history_clear();   // the readings in RAM go too; nothing else clears them on this path
        err = erase_storage();
        // The settings store only after the readings are gone: wiping it after a failed erase
        // would leave a device without settings that does not restart.
        if (err == ESP_OK) err = nvs_factory_reset();
        ESP_LOGW(TAG, "Reset: %s", esp_err_to_name(err));
    } else {
        err = erase_keys(level);
        if (err == ESP_OK && level == CYGM_RESET_SIGNOUT_NETWORKS) {
            wifi_manager_disconnect();
            wifi_manager_erase_driver_store();
            core_history_clear();   // before the restart's save could write the readings back
        }
    }
    if (err != ESP_OK) {
        // No restart: the user sees the failure and can try again. Nothing was half-applied that a
        // retry cannot finish (every step is idempotent).
        net_lock_give();
        ESP_LOGE(TAG, "Reset failed (%s); not restarting", esp_err_to_name(err));
        core_ops_finish(OPK_RESET, false, CYGM_R_STORAGE);
        return;
    }
    core_ops_finish(OPK_RESET, true, CYGM_R_NONE);
    vTaskDelay(pdMS_TO_TICKS(RESET_SHOW_MS));
    core_sd_flush_wait(1000);   // on core_net: written here and now
    // As the console's reboot: the panel itself only resets at power-up or with the RST button.
    ESP_LOGW(TAG, "Restarting after the reset");
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
}

/* ---------------- weather ---------------- */

static void weather_step(int64_t now_ms)
{
    if (s_wx_cfg.zipcode[0] == '\0' || now_ms < s_wx_next_ms) return;
    if (!wifi_manager_is_connected() || !time_synced()) return;

    bool need_geocode = !s_wx_cfg.coords_valid || strcmp(s_wx_cfg.zipcode, s_wx_cfg.geocoded_zipcode) != 0;
    if (!net_lock_take(LOCK_TIMEOUT_MS)) return;

    bool ok = true;
    if (need_geocode) {
        geocode_result_t results[MAX_GEOCODE_RESULTS];
        uint8_t n = 0;
        ok = geocoding_search(s_wx_cfg.zipcode, results, &n) == ESP_OK && n > 0;
        if (ok) {
            const geocode_result_t *r = &results[0];
            char location[MAX_LOCATION_LEN];
            snprintf(location, sizeof(location), "%.30s, %.30s", r->name,
                     r->admin1[0] ? r->admin1 : r->country);
            s_wx_cfg.latitude = r->latitude;
            s_wx_cfg.longitude = r->longitude;
            s_wx_cfg.coords_valid = true;
            snprintf(s_wx_cfg.location, sizeof(s_wx_cfg.location), "%s", location);   // the heartbeat's city
            snprintf(s_wx_cfg.geocoded_zipcode, sizeof(s_wx_cfg.geocoded_zipcode), "%s", s_wx_cfg.zipcode);
            nvs_save_weather_coords(s_wx_cfg.zipcode, r->latitude, r->longitude, location);
            // Place name and coordinates stay out of the log.
            ESP_LOGI(TAG, "Location resolved [timezone %s]", r->timezone[0] ? r->timezone : "none");
            if (r->timezone[0] != '\0') apply_zone(r->timezone, true, r->longitude, true);
        } else {
            ESP_LOGW(TAG, "Location search failed; weather skipped this cycle");
        }
    }

    bool resolved = need_geocode && ok;
    weather_now_t wx;
    if (ok && s_wx_cfg.coords_valid) ok = weather_fetch(s_wx_cfg.latitude, s_wx_cfg.longitude, &wx) == ESP_OK;
    net_lock_give();
    if (resolved) settings_reload_ro();   // a new wx_location behind the read-only place.name

    if (ok) {
        CORE_LOCK();
        g_core.wx = wx;
        g_core.wx_valid = true;
        CORE_UNLOCK();
        int interval_min = s_wx_cfg.update_interval_min;
        if (interval_min < 5 || interval_min > 90) interval_min = 15;
        s_wx_last_ms = core_now_ms();
        s_wx_next_ms = s_wx_last_ms + (int64_t)interval_min * 60000;
        core_update_note_fetch(false, s_wx_last_ms);
    } else {
        s_wx_next_ms = core_now_ms() + WX_RETRY_MS;
    }
}

/* ---------------- heartbeat ---------------- */

/* The cygm.me heartbeat (heartbeat.h), after the glucose cycle and the weather. The place goes along
 * only when the user has set one: the weather card's geocoded name and coordinates. */
static void heartbeat_tick(void)
{
    const hb_place_t place = {
        .set = s_wx_cfg.zipcode[0] != '\0' && s_wx_cfg.coords_valid,
        .lat = s_wx_cfg.latitude,
        .lon = s_wx_cfg.longitude,
        .city = s_wx_cfg.location,
    };
    heartbeat_step(core_now_ms(), wifi_manager_is_connected(), time_synced(), &place);
}

/* ---------------- task ---------------- */

void core_net_task(void *arg)
{
    (void)arg;
    core_mem_log("core start");
    esp_err_t err = nvs_config_init();
    if (err != ESP_OK) ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
    settings_boot_load();
    if (core_history_init() != ESP_OK) ESP_LOGE(TAG, "History unavailable");
    core_sd_start();   // the boot probe: after the history, before Wi-Fi and the first fetch
    core_days_start();
    load_settings();
    boot_seed();
    core_ops_init();
    s_scan_raw = heap_caps_calloc(OPS_SCAN_IN_MAX, sizeof(*s_scan_raw), MALLOC_CAP_SPIRAM);
    publish_source();

    CORE_LOCK();
    char tz[MAX_TIMEZONE_LEN];
    snprintf(tz, sizeof(tz), "%s", g_core.tz);
    CORE_UNLOCK();
    core_mem_log("Wi-Fi init");
    if (wifi_manager_init(tz) != ESP_OK) ESP_LOGE(TAG, "Wi-Fi init failed");
    wifi_manager_set_waker(wake_self);
    core_mem_log("Wi-Fi up");
    publish_saved();

    net_lock_take(portMAX_DELAY);
    prov_init_all();
    net_lock_give();

    memset(&s_wifi, 0, sizeof(s_wifi));
    s_next_fetch_ms = 0;

    for (;;) {
        // A reset first: once one is asked for, nothing else should start.
        reset_step();
        wifi_step();
        scan_step();
        join_step();
        forget_step();
        priority_step();
        bool up = wifi_manager_is_connected();

        signin_step();
        signout_step();
        place_search_step();
        place_choose_step();
        core_ops_tick(core_now_ms());
        publish_faults();

        if (up) {
            CORE_LOCK();
            int64_t last = g_core.last_fetch_ms;
            CORE_UNLOCK();
            int64_t now_ms = core_now_ms();
            // Every fetch, scheduled or requested, keeps 90 s from the previous one: inside that
            // the Dexcom provider refuses and the refusal would read as a failed fetch.
            bool spaced = (last == 0 || now_ms - last >= (int64_t)s_fetch_gap_ms);
            bool due = (now_ms >= s_next_fetch_ms || s_fetch_requested) && spaced;
            if (due) {
                s_fetch_requested = false;
                core_mem_cycle_begin();
                int next_s = glucose_cycle();
                core_mem_cycle_end(cycle_failed());
                s_next_fetch_ms = core_now_ms() + (int64_t)next_s * 1000;
            }
            weather_step(core_now_ms());
        }
        heartbeat_tick();
        // The firmware update service: the rollback self-test, a check asked for by hand, the daily check.
        core_update_net_step(core_now_ms());

        core_history_maybe_flush(false);
        core_sd_step(core_now_ms());   // the memory card: a probe or a flush when one is due
        core_days_step(core_now_ms());   // past days: a step of a card read, or the list

        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, pdMS_TO_TICKS(1000));
        if (bits & NET_EVT_FETCH) s_fetch_requested = true;
        if (bits & NET_EVT_SETTINGS) apply_settings_change();
        // A flush asked for before a restart or a power off is served now, not after the next pass's
        // network work (a join or a sign-in can hold a pass for a minute).
        if (bits & NET_EVT_SD) core_sd_step(core_now_ms());
        // A day asked for, or the rest of one being read: its next 300 ms step now.
        if (bits & NET_EVT_DAYS) core_days_step(core_now_ms());
    }
}

#endif /* !CONFIG_CYGM_MODEL_FAKE */
