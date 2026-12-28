/*
 * The update service's HTTP, flash and hash work: see ota_client.h. The safety checks are the shipped
 * 2.4-inch firmware's (verified TLS, no redirects, the URL prefix, the slot size, the image's own
 * descriptor newer than the running one); its RAM workarounds are not, because mbedTLS and these
 * buffers live in PSRAM on this board.
 */
#include "sdkconfig.h"

#if !CONFIG_CYGM_MODEL_FAKE

#include "ota_client.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "net_lock.h"
#include "update_rules.h"
#include "version.h"
#include "voice_bank.h"

static const char *TAG = "OTA";

#define OTA_CHUNK             16384      /* each read, and the client's receive buffer */
#define OTA_TIMEOUT_MS        30000      /* connect and each read of a download */
#define OTA_MANIFEST_TIMEOUT  10000
#define OTA_MANIFEST_RX       1024
#define OTA_RESUME_WAIT_MS    2000
#define OTA_ERASE_SLICE       (64 * 1024)   /* one flash block per erase call, then a yield */
#define VOICE_SUBTYPE         0x40          /* partitions.csv; main/audio/voice.c reads the same partition */

/* The response headers the event handler keeps. */
typedef struct {
    char range[64];
} resp_t;

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    resp_t *r = evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_HEADER && r != NULL && evt->header_key != NULL && evt->header_value != NULL &&
        strcasecmp(evt->header_key, "Content-Range") == 0) {
        snprintf(r->range, sizeof(r->range), "%s", evt->header_value);
    }
    return ESP_OK;
}

static void close_client(esp_http_client_handle_t c)
{
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
}

/* A GET with the headers read: the client, its status and Content-Length (-1 unknown), or NULL when
 * there was no answer. `from` >= 0 asks for "bytes=<from>-". */
static esp_http_client_handle_t open_get(const char *url, int timeout_ms, int rx, resp_t *resp, int64_t from,
                                         int *status, int64_t *len)
{
    *status = 0;
    *len = -1;
    if (resp) resp->range[0] = '\0';
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = timeout_ms,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .buffer_size = rx,
        .buffer_size_tx = 1024,
        // What arrives here is executed: authenticate the server, and never follow a redirect, which
        // would fetch from wherever it points instead of the checked URL.
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true,
        .event_handler = resp ? on_event : NULL,
        .user_data = resp,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (c == NULL) {
        ESP_LOGE(TAG, "HTTP client init failed");
        return NULL;
    }
    if (from >= 0) {
        char range[32];
        snprintf(range, sizeof(range), "bytes=%" PRId64 "-", from);
        esp_http_client_set_header(c, "Range", range);
    }
    esp_err_t err = esp_http_client_open(c, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Connect failed: %s", esp_err_to_name(err));
        close_client(c);
        return NULL;
    }
    *len = esp_http_client_fetch_headers(c);
    *status = esp_http_client_get_status_code(c);
    if (*len < 0) {
        ESP_LOGW(TAG, "No response headers (%" PRId64 ")", *len);
        close_client(c);
        return NULL;
    }
    return c;
}

cygm_update_reason_t ota_fetch_manifest(const char *url, char *buf, size_t size, size_t *len)
{
    NET_LOCK_ASSERT();
    *len = 0;
    if (buf == NULL || size < 2) return CYGM_UPD_R_MANIFEST_BAD;
    buf[0] = '\0';
    if (!upd_url_ok(url)) return CYGM_UPD_R_URL_REFUSED;
    int status;
    int64_t cl;
    esp_http_client_handle_t c = open_get(url, OTA_MANIFEST_TIMEOUT, OTA_MANIFEST_RX, NULL, -1, &status, &cl);
    if (c == NULL) return CYGM_UPD_R_MANIFEST;
    if (status != 200) {
        ESP_LOGW(TAG, "Manifest: http %d", status);
        close_client(c);
        return CYGM_UPD_R_MANIFEST;
    }
    size_t n = 0;
    bool failed = false;
    while (n < size - 1) {
        int r = esp_http_client_read(c, buf + n, (int)(size - 1 - n));
        if (r < 0) failed = true;
        if (r <= 0) break;
        n += (size_t)r;
    }
    bool full = n == size - 1;
    bool whole = esp_http_client_is_complete_data_received(c);
    close_client(c);
    buf[n] = '\0';
    *len = n;
    if (full) {
        ESP_LOGW(TAG, "Manifest fills the %u-byte buffer", (unsigned)size);
        return CYGM_UPD_R_MANIFEST_BAD;
    }
    if (failed || !whole) {
        ESP_LOGW(TAG, "Manifest: the body ended early (%u bytes)", (unsigned)n);
        return CYGM_UPD_R_MANIFEST;
    }
    return CYGM_UPD_R_NONE;
}

/* ---------------- streaming a file ---------------- */

typedef struct {
    cygm_update_reason_t net_fail;   /* no answer or the reads failed: DOWNLOAD (app) or VOICE (bank) */
    cygm_update_reason_t bad_len;    /* a Content-Length that does not fit: IMAGE_BAD (app) or VOICE */
    uint32_t exact;                  /* the length the answer must have; 0: any from 1 to max */
    uint32_t max;
    cygm_update_reason_t (*begin)(void *ctx, uint32_t total);
    cygm_update_reason_t (*write)(void *ctx, const uint8_t *data, size_t n, uint32_t at);
    void *ctx;
} stream_t;

static cygm_update_reason_t stream(const char *url, const stream_t *st, ota_progress_fn progress)
{
    if (!upd_url_ok(url)) return CYGM_UPD_R_URL_REFUSED;
    uint8_t *buf = heap_caps_malloc(OTA_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        ESP_LOGE(TAG, "No PSRAM for the %d-byte read buffer", OTA_CHUNK);
        return CYGM_UPD_R_MEMORY;
    }
    resp_t resp;
    int status;
    int64_t cl;
    const size_t int_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    esp_http_client_handle_t c = open_get(url, OTA_TIMEOUT_MS, OTA_CHUNK, &resp, -1, &status, &cl);
    // Where the client's 16 KB receive buffer and the TLS session landed: the internal heap's change.
    ESP_LOGI(TAG, "Connected: http %d, %" PRId64 " bytes; internal heap %u before, %u after", status, cl,
             (unsigned)int_before, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

    cygm_update_reason_t r = CYGM_UPD_R_NONE;
    if (c == NULL || status != 200) {
        r = st->net_fail;
    } else if (st->exact ? cl != (int64_t)st->exact : !upd_app_length_ok(cl, st->max)) {
        ESP_LOGE(TAG, "Content-Length %" PRId64 " refused (want %s %" PRIu32 ")", cl, st->exact ? "exactly" : "at most",
                 st->exact ? st->exact : st->max);
        r = st->bad_len;
    }
    const uint32_t total = r == CYGM_UPD_R_NONE ? (uint32_t)cl : 0;
    if (r == CYGM_UPD_R_NONE) r = st->begin(st->ctx, total);
    if (r == CYGM_UPD_R_NONE && progress) progress(0);

    uint32_t done = 0;
    uint8_t pct = 0;
    bool resumed = false;
    while (r == CYGM_UPD_R_NONE && done < total) {
        uint32_t want = total - done < OTA_CHUNK ? total - done : OTA_CHUNK;
        int n = esp_http_client_read(c, (char *)buf, (int)want);
        if (n > 0) {
            r = st->write(st->ctx, buf, (size_t)n, done);
            done += (uint32_t)n;
            uint8_t p = upd_percent(done, total);
            if (p != pct && progress) progress(p);
            pct = p;
            continue;
        }
        // A read error, a timeout, or the connection closed before the end: one resume.
        close_client(c);
        c = NULL;
        if (resumed) {
            ESP_LOGE(TAG, "Download failed again at %" PRIu32 " of %" PRIu32 " bytes", done, total);
            r = st->net_fail;
            break;
        }
        resumed = true;
        ESP_LOGW(TAG, "Read failed (%d) at %" PRIu32 " of %" PRIu32 " bytes; resuming in 2 s", n, done, total);
        vTaskDelay(pdMS_TO_TICKS(OTA_RESUME_WAIT_MS));
        c = open_get(url, OTA_TIMEOUT_MS, OTA_CHUNK, &resp, done, &status, &cl);
        if (c == NULL || status != 206 || cl != (int64_t)(total - done) || !upd_content_range_ok(resp.range, done, total)) {
            ESP_LOGE(TAG, "Resume refused: http %d, %" PRId64 " bytes", status, cl);
            r = st->net_fail;
        }
    }
    if (c) close_client(c);
    heap_caps_free(buf);
    if (r == CYGM_UPD_R_NONE) ESP_LOGI(TAG, "Downloaded %" PRIu32 " bytes%s", done, resumed ? " (resumed once)" : "");
    return r;
}

/* ---------------- the app image ---------------- */

typedef struct {
    const esp_partition_t *part;
    esp_ota_handle_t h;
    bool open;
} app_ctx_t;

static cygm_update_reason_t app_begin(void *ctx, uint32_t total)
{
    app_ctx_t *a = ctx;
    (void)total;
    // Sequential writes: each sector is erased as the stream reaches it, not 4 MB up front.
    esp_err_t e = esp_ota_begin(a->part, OTA_WITH_SEQUENTIAL_WRITES, &a->h);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(e));
        return CYGM_UPD_R_FLASH;
    }
    a->open = true;
    return CYGM_UPD_R_NONE;
}

static cygm_update_reason_t app_write(void *ctx, const uint8_t *data, size_t n, uint32_t at)
{
    app_ctx_t *a = ctx;
    esp_err_t e = esp_ota_write(a->h, data, n);
    if (e == ESP_OK) return CYGM_UPD_R_NONE;
    ESP_LOGE(TAG, "esp_ota_write at %" PRIu32 ": %s", at, esp_err_to_name(e));
    // The first write checks the image magic: a file that is not an app image is not a flash fault.
    return e == ESP_ERR_OTA_VALIDATE_FAILED ? CYGM_UPD_R_IMAGE_BAD : CYGM_UPD_R_FLASH;
}

cygm_update_reason_t ota_download_app(const char *url, const esp_partition_t *part, ota_progress_fn progress)
{
    NET_LOCK_ASSERT();
    if (part == NULL) return CYGM_UPD_R_FLASH;
    app_ctx_t a = {.part = part};
    const stream_t st = {
        .net_fail = CYGM_UPD_R_DOWNLOAD,
        .bad_len = CYGM_UPD_R_IMAGE_BAD,
        .max = part->size,
        .begin = app_begin,
        .write = app_write,
        .ctx = &a,
    };
    cygm_update_reason_t r = stream(url, &st, progress);
    if (a.open) {
        if (r == CYGM_UPD_R_NONE) {
            // Checks the image's segments and its appended SHA-256; the handle is freed either way.
            esp_err_t e = esp_ota_end(a.h);
            if (e != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_end: %s", esp_err_to_name(e));
                r = CYGM_UPD_R_IMAGE_BAD;
            }
        } else {
            esp_ota_abort(a.h);
        }
    }
    return r;
}

cygm_update_reason_t ota_check_slot(const esp_partition_t *part)
{
    esp_app_desc_t d;
    esp_err_t e = part ? esp_ota_get_partition_description(part, &d) : ESP_ERR_INVALID_ARG;
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "Written image has no descriptor: %s", esp_err_to_name(e));
        return CYGM_UPD_R_IMAGE_BAD;
    }
    const esp_app_desc_t *run = esp_app_get_description();
    char new_proj[sizeof(d.project_name) + 1], new_ver[sizeof(d.version) + 1], run_proj[sizeof(d.project_name) + 1];
    snprintf(new_proj, sizeof(new_proj), "%.*s", (int)sizeof(d.project_name), d.project_name);
    snprintf(new_ver, sizeof(new_ver), "%.*s", (int)sizeof(d.version), d.version);
    snprintf(run_proj, sizeof(run_proj), "%.*s", (int)sizeof(run->project_name), run->project_name);
    const upd_ver_t running = {CYGM_VERSION_MAJOR, CYGM_VERSION_MINOR, CYGM_VERSION_PATCH};
    cygm_update_reason_t r = upd_image_check(new_proj, new_ver, run_proj, &running);
    if (r == CYGM_UPD_R_NONE) {
        ESP_LOGI(TAG, "Written image: %s %s", new_proj, new_ver);
    } else {
        ESP_LOGE(TAG, "Written image refused: %s %s, running %s %s (another project, or not newer)", new_proj, new_ver,
                 run_proj, CYGM_VERSION_STRING);
    }
    return r;
}

/* ---------------- the voice bank ---------------- */

static const esp_partition_t *voice_part(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)VOICE_SUBTYPE, "voice");
}

bool ota_voice_sha256(uint32_t len, uint8_t out[32])
{
    const esp_partition_t *p = voice_part();
    if (p == NULL || len == 0 || len > p->size) return false;
    uint8_t *buf = heap_caps_malloc(OTA_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) return false;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool ok = mbedtls_sha256_starts(&sha, 0) == 0;
    for (uint32_t off = 0; ok && off < len; off += OTA_CHUNK) {
        uint32_t n = len - off < OTA_CHUNK ? len - off : OTA_CHUNK;
        ok = esp_partition_read(p, off, buf, n) == ESP_OK && mbedtls_sha256_update(&sha, buf, n) == 0;
    }
    ok = ok && mbedtls_sha256_finish(&sha, out) == 0;
    mbedtls_sha256_free(&sha);
    heap_caps_free(buf);
    return ok;
}

static cygm_update_reason_t voice_begin(void *ctx, uint32_t total)
{
    const esp_partition_t *p = ctx;
    const uint32_t span = (total + p->erase_size - 1) / p->erase_size * p->erase_size;
    ESP_LOGW(TAG, "Erasing %" PRIu32 " bytes of the voice partition", span);
    for (uint32_t off = 0; off < span; off += OTA_ERASE_SLICE) {
        uint32_t n = span - off < OTA_ERASE_SLICE ? span - off : OTA_ERASE_SLICE;
        esp_err_t e = esp_partition_erase_range(p, off, n);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "Voice erase at %" PRIu32 ": %s", off, esp_err_to_name(e));
            return CYGM_UPD_R_VOICE;
        }
        vTaskDelay(1);
    }
    return CYGM_UPD_R_NONE;
}

static cygm_update_reason_t voice_write(void *ctx, const uint8_t *data, size_t n, uint32_t at)
{
    esp_err_t e = esp_partition_write((const esp_partition_t *)ctx, at, data, n);
    if (e == ESP_OK) return CYGM_UPD_R_NONE;
    ESP_LOGE(TAG, "Voice write at %" PRIu32 ": %s", at, esp_err_to_name(e));
    return CYGM_UPD_R_VOICE;
}

cygm_update_reason_t ota_download_voice(const char *url, uint32_t size, const uint8_t sha[32], ota_progress_fn progress)
{
    NET_LOCK_ASSERT();
    const esp_partition_t *p = voice_part();
    if (p == NULL || size == 0 || size > p->size || sha == NULL) {
        ESP_LOGE(TAG, "No voice partition for %" PRIu32 " bytes", size);
        return CYGM_UPD_R_VOICE;
    }
    const stream_t st = {
        .net_fail = CYGM_UPD_R_VOICE,
        .bad_len = CYGM_UPD_R_VOICE,
        .exact = size,
        .max = size,
        .begin = voice_begin,
        .write = voice_write,
        .ctx = (void *)p,
    };
    cygm_update_reason_t r = stream(url, &st, progress);
    if (r != CYGM_UPD_R_NONE) return r;
    uint8_t got[32];
    if (!ota_voice_sha256(size, got)) {
        ESP_LOGE(TAG, "Voice bank read-back failed");
        return CYGM_UPD_R_VOICE;
    }
    if (memcmp(got, sha, sizeof(got)) != 0) {
        ESP_LOGE(TAG, "Voice bank read back with another SHA-256");
        return CYGM_UPD_R_VOICE;
    }
    ESP_LOGI(TAG, "Voice bank written and verified (%" PRIu32 " bytes)", size);
    return CYGM_UPD_R_NONE;
}

void ota_voice_describe(char *out, size_t size)
{
    const esp_partition_t *p = voice_part();
    uint8_t head[VOICE_BANK_HEADER_BYTES];
    voice_bank_info_t info;
    if (p == NULL) {
        snprintf(out, size, "voice_bank=none voice_bytes=0");
        return;
    }
    if (esp_partition_read(p, 0, head, sizeof(head)) != ESP_OK) {
        snprintf(out, size, "voice_bank=unreadable voice_bytes=0");
        return;
    }
    voice_bank_err_t e = voice_bank_header(head, sizeof(head), &info);
    snprintf(out, size, "voice_bank=%s voice_bytes=%" PRIu32, e == VOICE_BANK_OK ? "ok" : "invalid",
             e == VOICE_BANK_OK ? info.total_bytes : 0);
    if (e != VOICE_BANK_OK) {
        size_t used = strlen(out);
        snprintf(out + used, size - used, " voice_why=\"%s\"", voice_bank_err_name(e));
    }
}

#endif /* !CONFIG_CYGM_MODEL_FAKE */
