#include "shot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board_config.h"
#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "panel.h"

#define SHOT_BYTES  ((size_t)UI_W * UI_H * 2)
#define CHUNK       4096
#define NCHUNK      ((SHOT_BYTES + CHUNK - 1) / CHUNK)
#define MAX_STRIPS  (LCD_NATIVE_H / 2)
/* tools/shot.py asks again for damaged chunks of the same snapshot right after SHOT-END, so the
 * buffers outlive the stream by this much and are then freed. */
#define KEEP_US     (30 * 1000 * 1000)

static uint8_t *s_fb_snap;
static uint8_t *s_wire_snap;
static uint32_t s_strip_crc[MAX_STRIPS];
static int s_nstrips, s_rows;
static bool s_have_fb, s_have_wire;
static SemaphoreHandle_t s_buf_lock;        /* the console task streams; the release timer frees */
static esp_timer_handle_t s_release;

static void wipe(uint8_t *p)
{
    /* A capture can hold a typed secret (the keyboard's eye open): clear it before the memory is reused. */
    if (p == NULL) return;
    volatile uint8_t *v = p;
    for (size_t i = 0; i < SHOT_BYTES; i++) v[i] = 0;
}

static void free_buffers(void)
{
    wipe(s_fb_snap);
    wipe(s_wire_snap);
    heap_caps_free(s_fb_snap);
    heap_caps_free(s_wire_snap);
    s_fb_snap = NULL;
    s_wire_snap = NULL;
    s_have_fb = false;
    s_have_wire = false;
}

static void release_cb(void *arg)
{
    (void)arg;
    if (xSemaphoreTake(s_buf_lock, 0) != pdTRUE) {
        esp_timer_start_once(s_release, 1000 * 1000);   /* a stream is running: try again in 1 s */
        return;
    }
    const bool had = s_fb_snap || s_wire_snap;
    free_buffers();
    xSemaphoreGive(s_buf_lock);
    if (had) {
        printf("SHOT-INFO capture buffers freed, psram_free=%u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }
}

/* Every entry point runs between buf_begin() and buf_end(). */
static bool buf_begin(void)
{
    if (!s_buf_lock) {
        s_buf_lock = xSemaphoreCreateMutex();
        const esp_timer_create_args_t args = { .callback = release_cb, .name = "shot_free" };
        if (!s_buf_lock || esp_timer_create(&args, &s_release) != ESP_OK) {
            printf("SHOT-ERROR no memory\n");
            return false;
        }
    }
    xSemaphoreTake(s_buf_lock, portMAX_DELAY);
    esp_timer_stop(s_release);
    return true;
}

static void buf_end(void)
{
    if (s_fb_snap || s_wire_snap) {
        esp_timer_start_once(s_release, KEEP_US);
    }
    xSemaphoreGive(s_buf_lock);
}

/* The frame buffer copy always; the wire copy only for shot_wire(). */
static esp_err_t ensure_buffers(bool wire)
{
    if (!s_fb_snap) {
        s_fb_snap = heap_caps_aligned_alloc(64, SHOT_BYTES, MALLOC_CAP_SPIRAM);
    }
    if (wire && !s_wire_snap) {
        s_wire_snap = heap_caps_aligned_alloc(64, SHOT_BYTES, MALLOC_CAP_SPIRAM);
    }
    return (s_fb_snap && (!wire || s_wire_snap)) ? ESP_OK : ESP_ERR_NO_MEM;
}

static bool write_all(const void *buf, size_t n)
{
    const uint8_t *p = buf;
    while (n) {
        const size_t k = n > 2048 ? 2048 : n;
        const int w = usb_serial_jtag_write_bytes(p, k, pdMS_TO_TICKS(1000));
        if (w <= 0) {
            return false;
        }
        p += w;
        n -= (size_t)w;
    }
    return true;
}

static bool send_chunk(const uint8_t *data, int idx)
{
    const size_t off = (size_t)idx * CHUNK;
    const size_t len = (SHOT_BYTES - off) < CHUNK ? (SHOT_BYTES - off) : CHUNK;
    const uint32_t crc = esp_rom_crc32_le(0, data + off, len);
    const uint8_t hdr[12] = {
        'S', 'H', 'C', 'K',
        (uint8_t)idx, (uint8_t)(idx >> 8),
        (uint8_t)len, (uint8_t)(len >> 8),
        (uint8_t)crc, (uint8_t)(crc >> 8), (uint8_t)(crc >> 16), (uint8_t)(crc >> 24),
    };
    return write_all(hdr, sizeof(hdr)) && write_all(data + off, len);
}

/* Logs are silenced while binary data is on the wire; a stray line would cost a chunk retry. */
static void stream(const char *name, const uint8_t *data, const char *meta, const int *only, int nonly)
{
    const uint32_t crc = esp_rom_crc32_le(0, data, SHOT_BYTES);
    printf("SHOT-BEGIN name=%s %s bytes=%u chunk=%u n=%u crc=%08lX\n", name, meta, (unsigned)SHOT_BYTES,
           (unsigned)CHUNK, (unsigned)NCHUNK, (unsigned long)crc);
    fflush(stdout);
    esp_log_level_set("*", ESP_LOG_NONE);
    const int64_t t0 = esp_timer_get_time();
    size_t sent = 0;
    bool ok = true;
    const int count = only ? nonly : (int)NCHUNK;
    for (int i = 0; i < count && ok; i++) {
        const int idx = only ? only[i] : i;
        if (idx < 0 || idx >= (int)NCHUNK) {
            continue;
        }
        ok = send_chunk(data, idx);
        sent += CHUNK + 12;
    }
    usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(2000));
    const int64_t us = esp_timer_get_time() - t0;
    esp_log_level_set("*", ESP_LOG_INFO);
    /* "*" drops every per-tag level, including the one that keeps the Wi-Fi driver's INFO lines
     * (network name, access-point MAC) out of the log; wifi_manager_init() sets the same. */
    esp_log_level_set("wifi", ESP_LOG_WARN);
    printf("\nSHOT-END name=%s ok=%d ms=%lu bytes_per_s=%lu\n", name, ok ? 1 : 0, (unsigned long)(us / 1000),
           (unsigned long)(us > 0 ? (uint64_t)sent * 1000000ULL / (uint64_t)us : 0));
    fflush(stdout);
}

static esp_err_t refresh_and_copy(uint32_t *gen)
{
    lv_obj_invalidate(lv_scr_act());
    lv_obj_invalidate(lv_layer_top());
    lv_obj_invalidate(lv_layer_sys());
    lv_refr_now(NULL);
    const uint16_t *front = panel_front_buffer();
    if (!front) {
        return ESP_ERR_INVALID_STATE;
    }
    *gen = panel_front_gen();
    memcpy(s_fb_snap, front, SHOT_BYTES);
    return ESP_OK;
}

static void fb_meta(char *meta, size_t n)
{
    snprintf(meta, n, "w=%d h=%d fmt=RGB565LE", UI_W, UI_H);
}

static esp_err_t do_shot_fb(void)
{
    if (ensure_buffers(false) != ESP_OK) {
        printf("SHOT-ERROR no memory\n");
        return ESP_ERR_NO_MEM;
    }
    if (!lvgl_port_lock(1000)) {
        printf("SHOT-ERROR LVGL lock timeout\n");
        return ESP_ERR_TIMEOUT;
    }
    const int64_t t0 = esp_timer_get_time();
    uint32_t gen;
    const esp_err_t err = refresh_and_copy(&gen);
    const int64_t t1 = esp_timer_get_time();
    lvgl_port_unlock();
    if (err != ESP_OK) {
        printf("SHOT-ERROR %s\n", esp_err_to_name(err));
        return err;
    }
    s_have_fb = true;
    printf("SHOT-INFO capture_us=%lu (refresh + copy, LVGL lock held)\n", (unsigned long)(t1 - t0));
    char meta[64];
    fb_meta(meta, sizeof(meta));
    stream("fb", s_fb_snap, meta, NULL, 0);
    return ESP_OK;
}

static esp_err_t do_shot_wire(void)
{
    if (ensure_buffers(true) != ESP_OK) {
        printf("SHOT-ERROR no memory\n");
        return ESP_ERR_NO_MEM;
    }
    /* The lock stays held until the capture is done, so no newer frame can replace this one. */
    if (!lvgl_port_lock(1000)) {
        printf("SHOT-ERROR LVGL lock timeout\n");
        return ESP_ERR_TIMEOUT;
    }
    uint32_t gen;
    esp_err_t err = refresh_and_copy(&gen);
    if (err == ESP_OK) {
        panel_capture_wire_arm((uint16_t *)s_wire_snap, s_strip_crc, MAX_STRIPS, gen);
        err = panel_stream(1, 500);
        if (err == ESP_OK) {
            err = panel_capture_wire_wait(&s_nstrips, &s_rows, 500);
        }
    }
    lvgl_port_unlock();
    if (err != ESP_OK) {
        printf("SHOT-ERROR %s\n", esp_err_to_name(err));
        return err;
    }
    s_have_fb = true;
    s_have_wire = true;
    char meta[64];
    fb_meta(meta, sizeof(meta));
    stream("fb", s_fb_snap, meta, NULL, 0);

    panel_settings_t ps;
    panel_get_settings(&ps);
    char wmeta[64];
    snprintf(wmeta, sizeof(wmeta), "w=%d h=%d fmt=RGB565BE rot=%d strips=%d rows=%d", LCD_NATIVE_W,
             LCD_NATIVE_H, ps.rotation, s_nstrips, s_rows);
    printf("SHOT-STRIPS name=wire");
    for (int i = 0; i < s_nstrips; i++) {
        printf("%c%08lX", i ? ',' : ' ', (unsigned long)s_strip_crc[i]);
    }
    printf("\n");
    stream("wire", s_wire_snap, wmeta, NULL, 0);
    return ESP_OK;
}

static esp_err_t do_shot_resend(const char *args)
{
    char name[8] = {0};
    const char *p = args;
    while (*p == ' ') {
        p++;
    }
    int k = 0;
    while (*p && *p != ' ' && k < 7) {
        name[k++] = *p++;
    }
    const bool fb = strcmp(name, "fb") == 0;
    const bool wire = strcmp(name, "wire") == 0;
    if ((!fb && !wire) || (fb && !s_have_fb) || (wire && !s_have_wire)) {
        printf("SHOT-ERROR nothing to resend for '%s'\n", name);
        return ESP_ERR_INVALID_STATE;
    }
    int idx[NCHUNK];
    int n = 0;
    while (*p && n < (int)NCHUNK) {
        while (*p == ' ' || *p == ',') {
            p++;
        }
        if (!*p) {
            break;
        }
        char *end;
        const long v = strtol(p, &end, 10);
        if (end == p) {
            break;
        }
        idx[n++] = (int)v;
        p = end;
    }
    char meta[64];
    if (fb) {
        fb_meta(meta, sizeof(meta));
    } else {
        snprintf(meta, sizeof(meta), "w=%d h=%d fmt=RGB565BE", LCD_NATIVE_W, LCD_NATIVE_H);
    }
    stream(name, fb ? s_fb_snap : s_wire_snap, meta, idx, n);
    return ESP_OK;
}

esp_err_t shot_fb(void)
{
    if (!buf_begin()) {
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t err = do_shot_fb();
    buf_end();
    return err;
}

esp_err_t shot_wire(void)
{
    if (!buf_begin()) {
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t err = do_shot_wire();
    buf_end();
    return err;
}

esp_err_t shot_resend(const char *args)
{
    if (!buf_begin()) {
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t err = do_shot_resend(args);
    buf_end();
    return err;
}
