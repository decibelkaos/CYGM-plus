/*
 * geocoding_api.c
 *
 * Online geocoding using Open-Meteo Geocoding API
 * API documentation: https://open-meteo.com/en/docs/geocoding-api
 *
 * Every reply is read as a stream (geo_parse.c): a ten-result search is over 4 KB, and the fixed
 * 4096-byte buffer this used before dropped the tail of such a reply, so the parse failed.
 */

#include "geocoding_api.h"
#include "core_mem.h"
#include "net_lock.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include <string.h>
#include <ctype.h>

static const char *TAG = "GEOCODING";

#define GEOCODING_API_URL "https://geocoding-api.open-meteo.com/v1/search"

/* Where the body of a reply goes as it arrives. */
typedef struct {
    void (*feed)(void *parser, const char *data, size_t len);
    void *parser;
} sink_t;

static esp_err_t on_http_event(esp_http_client_event_t *evt) {
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->user_data != NULL && evt->data_len > 0) {
        sink_t *s = evt->user_data;
        s->feed(s->parser, evt->data, (size_t)evt->data_len);
    }
    return ESP_OK;
}

static void feed_search(void *p, const char *d, size_t n) { geo_search_feed(p, d, n); }
static void feed_postal(void *p, const char *d, size_t n) { geo_postal_feed(p, d, n); }
static void feed_tz(void *p, const char *d, size_t n) { geo_tz_feed(p, d, n); }

/* One GET over verified TLS, its body streamed into `sink`. The URL carries the user's query or
 * coordinates, so neither it nor a redirect target is ever logged or followed. */
static esp_err_t get_streamed(const char *url, sink_t *sink, int *status) {
    esp_http_client_config_t config = {
        .url = url,
        .event_handler = on_http_event,
        .user_data = sink,
        .timeout_ms = 10000,
        .buffer_size = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return ESP_FAIL;
    esp_err_t err = esp_http_client_perform(client);
    *status = esp_http_client_get_status_code(client);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return err;
}

/** URL-encode a string (spaces -> %20, etc.). */
static void url_encode(const char *input, char *output, size_t output_size) {
    const char *hex = "0123456789ABCDEF";
    size_t out_idx = 0;

    while (*input && out_idx < output_size - 4) {
        if ((*input >= 'A' && *input <= 'Z') ||
            (*input >= 'a' && *input <= 'z') ||
            (*input >= '0' && *input <= '9') ||
            *input == '-' || *input == '_' || *input == '.' || *input == '~') {
            output[out_idx++] = *input;
        } else if (*input == ' ') {
            output[out_idx++] = '+';
        } else {
            output[out_idx++] = '%';
            output[out_idx++] = hex[(*input >> 4) & 0x0F];
            output[out_idx++] = hex[*input & 0x0F];
        }
        input++;
    }
    output[out_idx] = '\0';
}

// ===========================================================================
// Postal-code fallback
//
// Open-Meteo's geocoding is a CITY-NAME search: it resolves US ZIPs but returns
// nothing for Canadian and most international postal codes. When the city search
// yields 0 results we detect a postal-code-shaped query, resolve it through
// Zippopotam.us (free, no key), then fetch the IANA timezone from Open-Meteo's
// timezone=auto endpoint, which Zippopotam does not provide.
//
// All over validated TLS, under the network lock the caller already holds.
// ===========================================================================

// Classify a query as a postal code and produce the Zippopotam country code +
// normalized lookup token. Returns false (skip the fallback) for non-postal text.
static bool postal_code_detect(const char *query, char *cc, char *norm) {
    char compact[16];           // uppercased, spaces/hyphens removed
    char outward[8] = {0};      // chars before the first space (UK outward code)
    int n = 0, ow = 0;
    bool space_seen = false;
    for (const char *p = query; *p && n < (int)sizeof(compact) - 1; p++) {
        if (*p == ' ' || *p == '-') { space_seen = true; continue; }
        char u = (char)toupper((unsigned char)*p);
        compact[n++] = u;
        if (!space_seen && ow < (int)sizeof(outward) - 1) outward[ow++] = u;
    }
    compact[n] = '\0';
    if (n == 0) return false;

    // Canada FSA: letter-digit-letter (check BEFORE GB). Zippopotam needs the
    // 3-char FSA only ("K1G 0N1" -> "K1G"; the full code returns {}).
    if (n >= 3 && isalpha((unsigned char)compact[0]) &&
        isdigit((unsigned char)compact[1]) && isalpha((unsigned char)compact[2])) {
        strcpy(cc, "ca");
        compact[3] = '\0';
        strcpy(norm, compact);
        return true;
    }

    // US ZIP: exactly 5 digits, or ZIP+4 (9 digits) -> first 5. (Mostly a safety
    // net; Open-Meteo already resolves US ZIPs before we get here.)
    bool all_digits = true;
    for (int i = 0; i < n; i++) {
        if (!isdigit((unsigned char)compact[i])) { all_digits = false; break; }
    }
    if (all_digits && (n == 5 || n == 9)) {
        strcpy(cc, "us");
        compact[5] = '\0';
        strcpy(norm, compact);
        return true;
    }

    // UK outward code: letter+digit, or 2 letters+digit. Use the part before the
    // first space, else the leading run (capped at 4 chars).
    if (isalpha((unsigned char)compact[0]) &&
        (isdigit((unsigned char)compact[1]) ||
         (n >= 3 && isalpha((unsigned char)compact[1]) && isdigit((unsigned char)compact[2])))) {
        strcpy(cc, "gb");
        const char *src = (space_seen && ow > 0) ? outward : compact;
        char tmp[8];
        snprintf(tmp, sizeof(tmp), "%.4s", src);   // cap at 4 chars
        strcpy(norm, tmp);
        return true;
    }

    return false;
}

// Resolve a postal code to lat/lon + place via Zippopotam. ESP_OK on a hit; ESP_FAIL on a
// clean miss (404/empty) or the transport error.
static esp_err_t zippopotam_lookup(const char *cc, const char *norm, geocode_result_t *out) {
    char url[128];
    // The postal code is in the path, so the URL itself is not logged.
    snprintf(url, sizeof(url), "https://api.zippopotam.us/%s/%s", cc, norm);
    ESP_LOGI(TAG, "Postal fallback lookup");

    if (!core_mem_ok("postal lookup")) return ESP_ERR_NO_MEM;

    geo_postal_parse_t parser;
    geo_postal_begin(&parser);
    sink_t sink = {feed_postal, &parser};
    int status = 0;
    esp_err_t err = get_streamed(url, &sink, &status);
    if (err != ESP_OK) return err;
    if (status != 200) {
        ESP_LOGI(TAG, "Postal lookup miss (HTTP %d)", status);
        return ESP_FAIL;
    }
    return geo_postal_finish(&parser, out) ? ESP_OK : ESP_FAIL;
}

// Fill an IANA timezone from lat/lon via Open-Meteo timezone=auto. Best-effort:
// leaves tz_out untouched on failure (caller already cleared it).
static void fill_timezone_from_latlon(float lat, float lon, char *tz_out, size_t tz_len) {
    char url[160];
    snprintf(url, sizeof(url),
             "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&timezone=auto&forecast_days=1",
             lat, lon);

    if (!core_mem_ok("timezone lookup")) return;

    geo_tz_parse_t parser;
    geo_tz_begin(&parser);
    sink_t sink = {feed_tz, &parser};
    int status = 0;
    if (get_streamed(url, &sink, &status) != ESP_OK || status != 200) return;
    geo_tz_finish(&parser, tz_out, tz_len);
}

// Orchestrate the postal fallback: detect -> Zippopotam -> timezone. Fills
// results[0] and *count=1 on success; leaves *count=0 on a miss.
static void postal_code_fallback(const char *query, geocode_result_t *results, uint8_t *count) {
    char cc[4] = {0}, norm[8] = {0};
    if (!postal_code_detect(query, cc, norm) || norm[0] == '\0') return;

    geocode_result_t r;
    if (zippopotam_lookup(cc, norm, &r) != ESP_OK) return;
    fill_timezone_from_latlon(r.latitude, r.longitude, r.timezone, sizeof(r.timezone));

    results[0] = r;
    *count = 1;
    ESP_LOGI(TAG, "Postal fallback resolved [%s]", r.timezone[0] ? r.timezone : "no-tz");
}

/**
 * Search for locations by city name or postal code. Tries the Open-Meteo
 * city-name search first and falls back to a Zippopotam postal-code lookup
 * (US/CA/GB) plus an Open-Meteo timezone when that returns nothing.
 */
esp_err_t geocoding_search(const char *search_query, geocode_result_t *results, uint8_t *result_count) {
    NET_LOCK_ASSERT();
    if (!search_query || !results || !result_count) {
        return ESP_ERR_INVALID_ARG;
    }

    *result_count = 0;
    for (int i = 0; i < MAX_GEOCODE_RESULTS; i++) {
        results[i].valid = false;
    }

    char encoded_query[320];   // 100 bytes of query, each at most "%XX", and the NUL
    url_encode(search_query, encoded_query, sizeof(encoded_query));

    // More results than are shown, so the population sort can find the big cities.
    char url[512];
    snprintf(url, sizeof(url), "%s?name=%s&count=%d&language=en&format=json", GEOCODING_API_URL,
             encoded_query, GEO_FETCH_MAX);

    // The query is the user's own place name; neither it nor the URL is logged.
    ESP_LOGI(TAG, "Geocoding search starting");

    if (!core_mem_ok("location search")) return ESP_ERR_NO_MEM;
    geo_search_parse_t *parser = heap_caps_malloc(sizeof(*parser), MALLOC_CAP_SPIRAM);
    if (parser == NULL) return ESP_ERR_NO_MEM;
    geo_search_begin(parser);
    sink_t sink = {feed_search, parser};
    int status = 0;
    esp_err_t err = get_streamed(url, &sink, &status);
    int n = (err == ESP_OK && status == 200) ? geo_search_finish(parser, results, MAX_GEOCODE_RESULTS) : -1;
    heap_caps_free(parser);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP GET failed: %s", esp_err_to_name(err));
        return err;
    }
    if (status != 200) {
        ESP_LOGE(TAG, "HTTP GET returned status %d", status);
        return ESP_FAIL;
    }
    if (n < 0) {
        ESP_LOGE(TAG, "Search reply did not parse");
        return ESP_FAIL;
    }
    if (n == 0) {
        ESP_LOGI(TAG, "No city results; trying postal-code fallback");
        postal_code_fallback(search_query, results, result_count);   // count = 1 on a hit
        return ESP_OK;   // no results, even after the fallback, is not an error
    }

    *result_count = (uint8_t)n;
    // Place names and coordinates go to the screen, never to the log.
    ESP_LOGI(TAG, "Found %d location(s) (sorted by population)", n);
    return ESP_OK;
}
