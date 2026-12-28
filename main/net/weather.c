/*
 * Weather fetch, from the shipped firmware's features/weather_system.c (fetch_weather). The
 * drawing, the task and the heap gate that closed provider clients are gone; the request and the
 * bounded response buffer are unchanged. The parse is weather_parse.c (host-tested); it also reads
 * tomorrow's high and low. Sunrise and sunset are not in the contract and are not parsed.
 */
#include "weather.h"

#include <string.h>

#include "core_mem.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "net_lock.h"
#include "wx_codes.h"

static const char *TAG = "WEATHER";

#define WEATHER_HTTP_BUFFER_SIZE 2048
static char s_body[WEATHER_HTTP_BUFFER_SIZE];
static int s_body_len;

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_DATA) {
        if (s_body_len + evt->data_len < WEATHER_HTTP_BUFFER_SIZE - 1) {
            memcpy(s_body + s_body_len, evt->data, evt->data_len);
            s_body_len += evt->data_len;
            s_body[s_body_len] = '\0';
        } else {
            ESP_LOGE(TAG, "Weather response larger than %d bytes, ignored", WEATHER_HTTP_BUFFER_SIZE);
        }
    }
    return ESP_OK;
}

esp_err_t weather_fetch(float lat, float lon, weather_now_t *out)
{
    NET_LOCK_ASSERT();
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    if (!core_mem_ok("weather fetch")) return ESP_ERR_NO_MEM;

    char url[512];
    wx_forecast_url(url, sizeof(url), lat, lon);

    s_body_len = 0;
    s_body[0] = '\0';

    esp_http_client_config_t config = {
        .url = url,
        .event_handler = on_event,
        .timeout_ms = 15000,
        .user_agent = "CYGM/1.0",
        .method = HTTP_METHOD_GET,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        // A redirect would carry the coordinates in this URL to another host.
        .disable_auto_redirect = true,
    };
    // The URL and the response both carry the user's coordinates, so neither is logged.
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to initialize HTTP client for weather");
        return ESP_FAIL;
    }
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    ESP_LOGI(TAG, "Weather request: %s (status: %d)", esp_err_to_name(err), status);
    if (err != ESP_OK) return err;
    if (status != 200) return ESP_FAIL;

    if (!weather_parse(s_body, (size_t)s_body_len, out)) {
        ESP_LOGE(TAG, "Weather response not usable");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Weather updated: %d F (Hi: %d F, Lo: %d F), WMO %d, tomorrow %s %d/%d F", out->temp_f,
             out->high_f, out->low_f, out->wmo_code, out->tmrw_valid ? "Hi/Lo" : "missing", out->tmrw_high_f,
             out->tmrw_low_f);
    return ESP_OK;
}
