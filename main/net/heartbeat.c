/*
 * The cygm.me device heartbeat, ported from the shipped firmware's features/heartbeat.c: the same
 * request, the same pseudonymous id, the same rules for the location (heartbeat.h). What changed is
 * the plumbing: it runs on this firmware's network task, under its lock and memory gate, instead of
 * taking a mutex and closing provider clients to make room.
 */
#include "sdkconfig.h"

#if !CONFIG_CYGM_MODEL_FAKE

#include "heartbeat.h"

#include <stdio.h>
#include <string.h>

#include "core_mem.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net_lock.h"
#include "nvs_config.h"
#include "ops_rules.h"
#include "version.h"

static const char *TAG = "HEARTBEAT";

#define HB_LOCK_WAIT_MS 1000   /* the network task is the lock's only other user: anything longer is a stuck holder */
#define HB_TIMEOUT_MS   7000   /* connect and each read; a skipped beat costs nothing, a long one delays a fetch */

_Static_assert(HB_ID_BYTES == CYGM_DEVICE_ID_BYTES, "the id stored in NVS is the id sent");

static char s_id[HB_ID_CHARS + 1];
static bool s_was_up, s_edge_pending;
static int64_t s_last_ms;             /* the last attempt, whatever its outcome; 0 = none */
static uint32_t s_period_ms;

/* Read from the console task: 32-bit values only, so a read never tears. */
static volatile hb_result_t s_result;
static volatile uint32_t s_ok, s_fail, s_skip;
static volatile uint32_t s_ok_s;      /* uptime in seconds at the last answered beat; 0 = none */
static volatile int s_http;
static volatile bool s_located;

/* A beat asked for by the console: requests counted by the console, served up to s_force_done by the
 * network task. A spinlock, not __atomic builtins: those link libcalls that live in IRAM. */
static portMUX_TYPE s_force_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_force_req, s_force_done;
static hb_result_t s_force_result;

/* 16 random bytes kept in NVS, never the MAC. "Erase everything" removes it, so the unit comes back
 * as a new device, by design. If it cannot be stored this boot uses its own. */
static const char *device_id(void)
{
    if (s_id[0] != '\0') return s_id;
    uint8_t id[HB_ID_BYTES];
    if (nvs_load_device_id(id) != ESP_OK) {
        esp_fill_random(id, sizeof(id));
        if (nvs_save_device_id(id) != ESP_OK) ESP_LOGW(TAG, "Device id not stored; this boot uses its own");
    }
    hb_id_hex(id, s_id);
    ops_wipe(id, sizeof(id));
    return s_id;
}

static hb_result_t beat(const hb_place_t *place)
{
    s_http = 0;
    s_located = false;
    if (!net_lock_take(HB_LOCK_WAIT_MS)) return HB_RESULT_BUSY;
    if (!core_mem_ok("heartbeat")) {
        net_lock_give();
        return HB_RESULT_MEM;
    }
    hb_result_t r = HB_RESULT_ERROR;
    char url[HB_URL_MAX];
    bool located = false;
    int n = hb_build_url(url, sizeof(url), device_id(), CYGM_VERSION_MAJOR, CYGM_VERSION_MINOR, CYGM_VERSION_PATCH,
                         place, &located);
    int status = 0;
    if (n > 0) {
        esp_http_client_config_t config = {
            .url = url,
            .method = HTTP_METHOD_GET,
            .timeout_ms = HB_TIMEOUT_MS,
            .transport_type = HTTP_TRANSPORT_OVER_SSL,
            .buffer_size = 512,
            .buffer_size_tx = 512,
            // The query string carries the device's city and coordinates: authenticate the server,
            // and never follow a redirect, which would hand them to whatever host it names.
            .crt_bundle_attach = esp_crt_bundle_attach,
            .disable_auto_redirect = true,
        };
        esp_http_client_handle_t client = esp_http_client_init(&config);
        if (client != NULL) {
            // Fire and forget: the status line and headers are read, the body never is.
            esp_err_t err = esp_http_client_open(client, 0);
            if (err == ESP_OK && esp_http_client_fetch_headers(client) < 0) err = ESP_FAIL;
            if (err == ESP_OK) status = esp_http_client_get_status_code(client);
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            r = err != ESP_OK ? HB_RESULT_NET : (status == 200 ? HB_RESULT_OK : HB_RESULT_HTTP);
        }
    }
    ops_wipe(url, sizeof(url));
    net_lock_give();
    s_http = status;
    s_located = located;
    return r;
}

/* An attempt was made (or skipped): count it and start the next period. */
static void note(hb_result_t r, int64_t now_ms)
{
    s_result = r;
    if (r == HB_RESULT_OK) {
        s_ok++;
        uint32_t up_s = (uint32_t)(esp_timer_get_time() / 1000000);
        s_ok_s = up_s ? up_s : 1;
    } else if (r == HB_RESULT_BUSY || r == HB_RESULT_MEM) {
        s_skip++;
    } else {
        s_fail++;
    }
    s_last_ms = now_ms ? now_ms : 1;
    s_edge_pending = false;
    s_period_ms = heartbeat_period_ms(esp_random());
    if (r == HB_RESULT_OK) {
        ESP_LOGI(TAG, "Heartbeat sent");
    } else {
        ESP_LOGW(TAG, "Heartbeat %s (http %d); next in about %u min", hb_result_name(r), s_http,
                 (unsigned)(s_period_ms / 60000));
    }
}

void heartbeat_step(int64_t now_ms, bool wifi_up, bool clock_set, const hb_place_t *place)
{
    if (s_period_ms == 0) s_period_ms = heartbeat_period_ms(esp_random());
    if (wifi_up && !s_was_up) s_edge_pending = true;
    s_was_up = wifi_up;

    taskENTER_CRITICAL(&s_force_mux);
    uint32_t want = s_force_req;
    bool forced = want != s_force_done;
    taskEXIT_CRITICAL(&s_force_mux);
    if (forced) {
        hb_result_t r;
        if (!wifi_up) {
            r = HB_RESULT_OFFLINE;
        } else if (!clock_set) {
            r = HB_RESULT_CLOCK;
        } else {
            r = beat(place);
            note(r, now_ms);
        }
        taskENTER_CRITICAL(&s_force_mux);
        s_force_result = r;
        s_force_done = want;
        taskEXIT_CRITICAL(&s_force_mux);
        return;
    }

    if (!clock_set || !heartbeat_due(now_ms, s_last_ms, wifi_up, s_edge_pending, s_period_ms)) return;
    note(beat(place), now_ms);
}

bool heartbeat_force(uint32_t wait_ms, hb_result_t *out)
{
    taskENTER_CRITICAL(&s_force_mux);
    uint32_t req = ++s_force_req;
    taskEXIT_CRITICAL(&s_force_mux);
    // The network task passes its loop at least once a second, or finishes the operation it is in.
    for (uint32_t waited = 0;; waited += 100) {
        taskENTER_CRITICAL(&s_force_mux);
        bool served = (int32_t)(s_force_done - req) >= 0;
        hb_result_t r = s_force_result;
        taskEXIT_CRITICAL(&s_force_mux);
        if (served) {
            if (out) *out = r;
            return true;
        }
        if (waited >= wait_ms) return false;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void heartbeat_status(char *out, size_t size)
{
    uint32_t ok_s = s_ok_s;
    long last_s = ok_s ? (long)((uint32_t)(esp_timer_get_time() / 1000000) - ok_s) : -1L;
    snprintf(out, size, "hb=%s n=%lu fail=%lu skip=%lu last_s=%ld http=%d loc=%d", hb_result_name(s_result),
             (unsigned long)s_ok, (unsigned long)s_fail, (unsigned long)s_skip, last_s, s_http, s_located ? 1 : 0);
}

#endif /* !CONFIG_CYGM_MODEL_FAKE */
