/*
 * AXS15231B QSPI display pipeline for the JC3248W535C. See panel.h for the contract.
 *
 * The frame-transport structure (a dedicated flush task, TE-gated frame starts, software
 * rotation into internal DMA bounce buffers, two LVGL frame buffers with release-on-copy)
 * follows the design of the TouchDeck project's deck_panel.cpp (MIT License,
 * Copyright (c) 2026 Rafał Stolarek); this is an independent C implementation for
 * ESP-IDF esp_lcd and LVGL 8.4. The panel driver is espressif/esp_lcd_axs15231b
 * (Apache-2.0); the init table is the board vendor's.
 */
#include "panel.h"

#include <string.h>
#include "board_config.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_axs15231b.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"

static const char *TAG = "panel";

#define FB_BYTES        ((size_t)UI_W * UI_H * 2)
#define BOUNCE_BYTES    ((size_t)LCD_NATIVE_W * STRIP_MAX * 2)
#define TE_TIMEOUT_MS   25
/* An edge older than this is too late to start a frame on: at 40 MHz a frame takes 15.86 ms of a
 * 16.15 ms TE period, so a later start would let the scan overtake the write. Skipping to the
 * next edge costs one frame of latency instead of a tear. */
#define TE_FRESH_US     250
#define LV_WAIT_MAX_US  250000
#define DMA_TIMEOUT_MS  50
#define BUS_TAKE_MS     500

#define QSPI_OP_WRITE_CMD   0x02u
#define QSPI_OP_WRITE_COLOR 0x32u

/* Vendor init table, verbatim from the board vendor's DEMO_LVGL esp_bsp.c (see
 * docs/hardware/BOARD_JC3248W535C.md section 3). Sent after the driver's SLPOUT/MADCTL/COLMOD.
 * It never sends DISPON; panel_init does that with the driver's inverted disp_on_off(false). */
static const axs15231b_lcd_init_cmd_t s_init_cmds[] = {
    {0xBB, (uint8_t []){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5A, 0xA5}, 8, 0},
    {0xA0, (uint8_t []){0xC0, 0x10, 0x00, 0x02, 0x00, 0x00, 0x04, 0x3F, 0x20, 0x05, 0x3F, 0x3F, 0x00, 0x00, 0x00, 0x00, 0x00}, 17, 0},
    {0xA2, (uint8_t []){0x30, 0x3C, 0x24, 0x14, 0xD0, 0x20, 0xFF, 0xE0, 0x40, 0x19, 0x80, 0x80, 0x80, 0x20, 0xf9, 0x10, 0x02, 0xff, 0xff, 0xF0, 0x90, 0x01, 0x32, 0xA0, 0x91, 0xE0, 0x20, 0x7F, 0xFF, 0x00, 0x5A}, 31, 0},
    {0xD0, (uint8_t []){0xE0, 0x40, 0x51, 0x24, 0x08, 0x05, 0x10, 0x01, 0x20, 0x15, 0x42, 0xC2, 0x22, 0x22, 0xAA, 0x03, 0x10, 0x12, 0x60, 0x14, 0x1E, 0x51, 0x15, 0x00, 0x8A, 0x20, 0x00, 0x03, 0x3A, 0x12}, 30, 0},
    {0xA3, (uint8_t []){0xA0, 0x06, 0xAa, 0x00, 0x08, 0x02, 0x0A, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x55, 0x55}, 22, 0},
    {0xC1, (uint8_t []){0x31, 0x04, 0x02, 0x02, 0x71, 0x05, 0x24, 0x55, 0x02, 0x00, 0x41, 0x00, 0x53, 0xFF, 0xFF, 0xFF, 0x4F, 0x52, 0x00, 0x4F, 0x52, 0x00, 0x45, 0x3B, 0x0B, 0x02, 0x0d, 0x00, 0xFF, 0x40}, 30, 0},
    {0xC3, (uint8_t []){0x00, 0x00, 0x00, 0x50, 0x03, 0x00, 0x00, 0x00, 0x01, 0x80, 0x01}, 11, 0},
    {0xC4, (uint8_t []){0x00, 0x24, 0x33, 0x80, 0x00, 0xea, 0x64, 0x32, 0xC8, 0x64, 0xC8, 0x32, 0x90, 0x90, 0x11, 0x06, 0xDC, 0xFA, 0x00, 0x00, 0x80, 0xFE, 0x10, 0x10, 0x00, 0x0A, 0x0A, 0x44, 0x50}, 29, 0},
    {0xC5, (uint8_t []){0x18, 0x00, 0x00, 0x03, 0xFE, 0x3A, 0x4A, 0x20, 0x30, 0x10, 0x88, 0xDE, 0x0D, 0x08, 0x0F, 0x0F, 0x01, 0x3A, 0x4A, 0x20, 0x10, 0x10, 0x00}, 23, 0},
    {0xC6, (uint8_t []){0x05, 0x0A, 0x05, 0x0A, 0x00, 0xE0, 0x2E, 0x0B, 0x12, 0x22, 0x12, 0x22, 0x01, 0x03, 0x00, 0x3F, 0x6A, 0x18, 0xC8, 0x22}, 20, 0},
    {0xC7, (uint8_t []){0x50, 0x32, 0x28, 0x00, 0xa2, 0x80, 0x8f, 0x00, 0x80, 0xff, 0x07, 0x11, 0x9c, 0x67, 0xff, 0x24, 0x0c, 0x0d, 0x0e, 0x0f}, 20, 0},
    {0xC9, (uint8_t []){0x33, 0x44, 0x44, 0x01}, 4, 0},
    {0xCF, (uint8_t []){0x2C, 0x1E, 0x88, 0x58, 0x13, 0x18, 0x56, 0x18, 0x1E, 0x68, 0x88, 0x00, 0x65, 0x09, 0x22, 0xC4, 0x0C, 0x77, 0x22, 0x44, 0xAA, 0x55, 0x08, 0x08, 0x12, 0xA0, 0x08}, 27, 0},
    {0xD5, (uint8_t []){0x40, 0x8E, 0x8D, 0x01, 0x35, 0x04, 0x92, 0x74, 0x04, 0x92, 0x74, 0x04, 0x08, 0x6A, 0x04, 0x46, 0x03, 0x03, 0x03, 0x03, 0x82, 0x01, 0x03, 0x00, 0xE0, 0x51, 0xA1, 0x00, 0x00, 0x00}, 30, 0},
    {0xD6, (uint8_t []){0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE, 0x93, 0x00, 0x01, 0x83, 0x07, 0x07, 0x00, 0x07, 0x07, 0x00, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x00, 0x84, 0x00, 0x20, 0x01, 0x00}, 30, 0},
    {0xD7, (uint8_t []){0x03, 0x01, 0x0b, 0x09, 0x0f, 0x0d, 0x1E, 0x1F, 0x18, 0x1d, 0x1f, 0x19, 0x40, 0x8E, 0x04, 0x00, 0x20, 0xA0, 0x1F}, 19, 0},
    {0xD8, (uint8_t []){0x02, 0x00, 0x0a, 0x08, 0x0e, 0x0c, 0x1E, 0x1F, 0x18, 0x1d, 0x1f, 0x19}, 12, 0},
    {0xD9, (uint8_t []){0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F}, 12, 0},
    {0xDD, (uint8_t []){0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F}, 12, 0},
    {0xDF, (uint8_t []){0x44, 0x73, 0x4B, 0x69, 0x00, 0x0A, 0x02, 0x90}, 8,  0},
    {0xE0, (uint8_t []){0x3B, 0x28, 0x10, 0x16, 0x0c, 0x06, 0x11, 0x28, 0x5c, 0x21, 0x0D, 0x35, 0x13, 0x2C, 0x33, 0x28, 0x0D}, 17, 0},
    {0xE1, (uint8_t []){0x37, 0x28, 0x10, 0x16, 0x0b, 0x06, 0x11, 0x28, 0x5C, 0x21, 0x0D, 0x35, 0x14, 0x2C, 0x33, 0x28, 0x0F}, 17, 0},
    {0xE2, (uint8_t []){0x3B, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x35, 0x44, 0x32, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0D}, 17, 0},
    {0xE3, (uint8_t []){0x37, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x35, 0x44, 0x32, 0x0C, 0x14, 0x14, 0x36, 0x32, 0x2F, 0x0F}, 17, 0},
    {0xE4, (uint8_t []){0x3B, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x39, 0x44, 0x2E, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0D}, 17, 0},
    {0xE5, (uint8_t []){0x37, 0x07, 0x12, 0x18, 0x0E, 0x0D, 0x17, 0x39, 0x44, 0x2E, 0x0C, 0x14, 0x14, 0x36, 0x3A, 0x2F, 0x0F}, 17, 0},
    {0xA4, (uint8_t []){0x85, 0x85, 0x95, 0x82, 0xAF, 0xAA, 0xAA, 0x80, 0x10, 0x30, 0x40, 0x40, 0x20, 0xFF, 0x60, 0x30}, 16, 0},
    {0xA4, (uint8_t []){0x85, 0x85, 0x95, 0x85}, 4, 0},
    {0xBB, (uint8_t []){0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 8, 0},
    {0x13, (uint8_t []){0x00}, 0, 0},
    {0x11, (uint8_t []){0x00}, 0, 120},
    {0x2C, (uint8_t []){0x00, 0x00, 0x00, 0x00}, 4, 0},
};

/* ---- hardware handles ---- */
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static uint16_t *s_fb[2];
static uint16_t *s_bounce[2];

/* ---- settings (written under s_bus_mux, read by the transport once per frame) ---- */
static volatile uint32_t s_pclk_hz = LCD_PCLK_HZ_DEFAULT;
static volatile int s_strip = STRIP_DEFAULT;
static volatile bool s_te_sync = true;
static volatile te_edge_t s_te_edge = TE_EDGE_RISING;
static volatile int s_rotation = 270;   /* display.flip's default (1): the first frame is the right way up */
/* false: esp_lcd_panel_draw_bitmap per strip (CASET + RAMWR/RAMWRC each time);
 * true: CASET once per frame, then one colour transfer per strip. */
static volatile bool s_xfer_stream = true;

/* ---- frame hand-off state, under s_lock ---- */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static int s_pending = -1;          /* posted, not started */
static int s_front = -1;            /* last posted: the complete current image */
static uint32_t s_front_gen;        /* bumps on every post */
static bool s_busy[2];              /* posted or being read by the transport */
static uint32_t s_stream_left;
static bool s_stream_active;
static bool s_resend;
static bool s_checksum;

static TaskHandle_t s_task;
static SemaphoreHandle_t s_bus_mux;     /* held by the transport for a whole frame */
static SemaphoreHandle_t s_done;        /* one token per completed colour transfer */
static SemaphoreHandle_t s_released;    /* the transport finished reading a frame buffer */
static SemaphoreHandle_t s_stream_done;
static SemaphoreHandle_t s_capture_done;

static int s_bidx;                      /* running ping-pong index across frames */
static int64_t s_prev_end_us;            /* last DMA done of the previous frame */

/* Where the transport is, for diagnosing a stall from the console. */
enum { PH_IDLE, PH_MUX, PH_BUILD, PH_CASET, PH_TE, PH_SEND, PH_PREPICK, PH_DMA };
static volatile int s_phase, s_phase_strip;
static volatile int64_t s_phase_us;
#define PHASE(p, s) (s_phase = (p), s_phase_strip = (s), s_phase_us = esp_timer_get_time())
static volatile int64_t s_last_done_us;

/* ---- TE ---- */
static portMUX_TYPE s_te_lock = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_te_sem;
static volatile int64_t s_te_edge_us;   /* last edge of the selected polarity */
static volatile uint32_t s_te_seq;      /* count of selected-polarity edges */
typedef struct {
    uint32_t rising, falling;
    int64_t last_rise, last_fall;
    uint32_t p_n, p_min, p_max; uint64_t p_sum;
    uint32_t h_n, h_min, h_max; uint64_t h_sum;
    uint32_t l_n, l_min, l_max; uint64_t l_sum;
} te_acc_t;
static te_acc_t s_te_acc;

/* ---- stats ---- */
static panel_stats_t s_st;
static int64_t s_render_t0;

/* ---- wire capture ---- */
static uint16_t *s_cap_dst;
static uint32_t *s_cap_crc;
static int s_cap_max;
static volatile bool s_cap_armed;
static uint32_t s_cap_gen;
static int s_cap_nstrips, s_cap_rows;

/* ---- soak checksum ---- */
static uint32_t s_csum_gen = UINT32_MAX;

static lv_disp_draw_buf_t s_draw_buf;
static lv_disp_drv_t s_drv;

#define SWAP_HALVES(w) ((((w) >> 8) & 0x00FF00FFu) | (((w) << 8) & 0xFF00FF00u))

static inline void acc_add(uint32_t v, uint32_t *n, uint32_t *mn, uint32_t *mx, uint64_t *sum)
{
    if (*n == 0 || v < *mn) {
        *mn = v;
    }
    if (v > *mx) {
        *mx = v;
    }
    (*n)++;
    *sum += v;
}

static void IRAM_ATTR te_isr(void *arg)
{
    const int64_t now = esp_timer_get_time();
    const int level = gpio_ll_get_level(&GPIO, PIN_LCD_TE);
    bool give = false;
    portENTER_CRITICAL_ISR(&s_te_lock);
    te_acc_t *a = &s_te_acc;
    if (level) {
        a->rising++;
        if (a->last_rise) {
            acc_add((uint32_t)(now - a->last_rise), &a->p_n, &a->p_min, &a->p_max, &a->p_sum);
        }
        if (a->last_fall) {
            acc_add((uint32_t)(now - a->last_fall), &a->l_n, &a->l_min, &a->l_max, &a->l_sum);
        }
        a->last_rise = now;
    } else {
        a->falling++;
        if (a->last_rise) {
            acc_add((uint32_t)(now - a->last_rise), &a->h_n, &a->h_min, &a->h_max, &a->h_sum);
        }
        a->last_fall = now;
    }
    if ((level ? TE_EDGE_RISING : TE_EDGE_FALLING) == s_te_edge) {
        s_te_edge_us = now;
        s_te_seq++;
        give = true;
    }
    portEXIT_CRITICAL_ISR(&s_te_lock);
    if (give) {
        BaseType_t woken = pdFALSE;
        xSemaphoreGiveFromISR(s_te_sem, &woken);
        if (woken) {
            portYIELD_FROM_ISR();
        }
    }
}

static bool IRAM_ATTR on_color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *edata, void *ctx)
{
    s_last_done_us = esp_timer_get_time();
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_done, &woken);
    /* esp_lcd's SPI post-transaction hook drops this callback's return value. The SPI ISR runs
     * on the transport's core, so without an explicit yield the woken transport would only run
     * at the next tick, up to 1 ms later (measured: 359 us average gap, 1042 us worst). */
    if (woken) {
        portYIELD_FROM_ISR();
    }
    return woken == pdTRUE;
}

/* Landscape (lx, ly) -> portrait (px, py) = (319 - ly, lx). Two landscape rows per pass so
 * every store is a 32-bit word holding two horizontally adjacent portrait pixels. */
static void IRAM_ATTR rotate90(const uint16_t *fb, uint32_t *dst, int lx0, int rows)
{
    for (int ly = 0; ly < UI_H; ly += 2) {
        const uint32_t *r0 = (const uint32_t *)(fb + ly * UI_W + lx0);
        const uint32_t *r1 = (const uint32_t *)(fb + (ly + 1) * UI_W + lx0);
        uint32_t *d = dst + (LCD_NATIVE_W - 2 - ly) / 2;
        for (int i = 0; i < rows; i += 2) {
            const uint32_t a = r0[i / 2];
            const uint32_t b = r1[i / 2];
            const uint32_t w0 = (b & 0xFFFFu) | (a << 16);
            const uint32_t w1 = (b >> 16) | (a & 0xFFFF0000u);
            d[i * (LCD_NATIVE_W / 2)] = SWAP_HALVES(w0);
            d[(i + 1) * (LCD_NATIVE_W / 2)] = SWAP_HALVES(w1);
        }
    }
}

/* Landscape (lx, ly) -> portrait (px, py) = (ly, 479 - lx). */
static void IRAM_ATTR rotate270(const uint16_t *fb, uint32_t *dst, int py0, int rows)
{
    for (int ly = 0; ly < UI_H; ly += 2) {
        uint32_t *d = dst + ly / 2;
        for (int r = 0; r < rows; r += 2) {
            const int lx = UI_W - 1 - py0 - r;
            const uint32_t a = *(const uint32_t *)(fb + ly * UI_W + lx - 1);
            const uint32_t b = *(const uint32_t *)(fb + (ly + 1) * UI_W + lx - 1);
            const uint32_t w0 = (a >> 16) | (b & 0xFFFF0000u);
            const uint32_t w1 = (a & 0xFFFFu) | (b << 16);
            d[r * (LCD_NATIVE_W / 2)] = SWAP_HALVES(w0);
            d[(r + 1) * (LCD_NATIVE_W / 2)] = SWAP_HALVES(w1);
        }
    }
}

static uint32_t fletcher_words(const uint32_t *w, size_t n, uint32_t *a, uint32_t *b)
{
    uint32_t x = *a, y = *b;
    for (size_t i = 0; i < n; i++) {
        x += w[i];
        y += x;
    }
    *a = x;
    *b = y;
    return x ^ (y * 0x9E3779B1u);
}

static void release_buffer(int idx)
{
    portENTER_CRITICAL(&s_lock);
    s_busy[idx] = false;
    portEXIT_CRITICAL(&s_lock);
    xSemaphoreGive(s_released);
}

/* Returns the buffer index to send, or -1. */
static int pick_frame(bool *resend, uint32_t *gen, bool *stream)
{
    int idx = -1;
    *resend = false;
    *stream = false;
    portENTER_CRITICAL(&s_lock);
    if (s_pending >= 0) {
        idx = s_pending;
        s_pending = -1;
    } else if ((s_stream_left > 0 || s_resend) && s_front >= 0) {
        idx = s_front;
        s_busy[idx] = true;
        *resend = true;
        if (s_stream_left > 0) {
            s_stream_left--;
            *stream = true;
        }
    }
    *gen = s_front_gen;
    portEXIT_CRITICAL(&s_lock);
    return idx;
}

typedef struct {
    int idx;
    bool resend;
    bool stream;
    uint32_t gen;
    const uint16_t *fb;
    int rows;
    bool rot270;
    bool window_once;
    bool csum_on;
    bool cap;
    bool built;         /* strip 0 is already in s_bounce[b0] */
    int b0;
    uint32_t ca, cb, csum;
    uint32_t rot_sum, rot_strip_max;
} frame_t;

/* Settings are captured per frame, so a change never lands in the middle of one. */
static bool next_frame(frame_t *f)
{
    memset(f, 0, sizeof(*f));
    f->idx = pick_frame(&f->resend, &f->gen, &f->stream);
    if (f->idx < 0) {
        return false;
    }
    f->fb = s_fb[f->idx];
    f->rows = s_strip;
    f->rot270 = (s_rotation == 270);
    f->window_once = s_xfer_stream;
    f->csum_on = s_checksum;
    f->cap = s_cap_armed && f->gen == s_cap_gen;
    return true;
}

/* Rotate strip s of the frame into bounce buffer b. */
static void build_strip(frame_t *f, int s, int b)
{
    uint32_t *dst = (uint32_t *)s_bounce[b];
    const size_t bytes = (size_t)LCD_NATIVE_W * f->rows * 2;
    const int64_t r0 = esp_timer_get_time();
    if (f->rot270) {
        rotate270(f->fb, dst, s * f->rows, f->rows);
    } else {
        rotate90(f->fb, dst, s * f->rows, f->rows);
    }
    const uint32_t r = (uint32_t)(esp_timer_get_time() - r0);
    f->rot_sum += r;
    if (r > f->rot_strip_max) {
        f->rot_strip_max = r;
    }
    if (f->csum_on) {
        f->csum = fletcher_words(dst, bytes / 4, &f->ca, &f->cb);
    }
    if (f->cap && s < s_cap_max) {
        memcpy(s_cap_dst + (size_t)s * LCD_NATIVE_W * f->rows, dst, bytes);
        s_cap_crc[s] = esp_rom_crc32_le(0, (const uint8_t *)dst, bytes);
    }
}

/* Start on a TE edge of the selected polarity no older than TE_FRESH_US: one that arrived
 * while the previous frame was finishing still counts, an older one does not. */
static void wait_te(bool stream)
{
    static uint32_t used_seq;
    const int64_t w0 = esp_timer_get_time();
    const int64_t deadline = w0 + TE_TIMEOUT_MS * 1000;
    bool got = false;
    uint32_t seq = 0;
    int64_t edge = 0;
    for (;;) {
        portENTER_CRITICAL(&s_te_lock);
        seq = s_te_seq;
        edge = s_te_edge_us;
        portEXIT_CRITICAL(&s_te_lock);
        const int64_t now = esp_timer_get_time();
        if (seq != used_seq) {
            used_seq = seq;
            if (now - edge < TE_FRESH_US) {
                got = true;
                break;
            }
        }
        if (now >= deadline) {
            break;
        }
        const TickType_t left = pdMS_TO_TICKS((deadline - now) / 1000) + 1;
        xSemaphoreTake(s_te_sem, left);
    }
    const int64_t w1 = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    s_st.te_waits++;
    s_st.te_wait_us_sum += (uint64_t)(w1 - w0);
    if (!got) {
        s_st.te_timeouts++;
    } else {
        const uint32_t lat = (uint32_t)(w1 - edge);
        const int32_t slack = (int32_t)(edge - w0);
        if (slack < 0) {
            s_st.te_late_ready++;
        }
        if (s_st.te_waits == 1 || slack < s_st.te_slack_min_us) {
            s_st.te_slack_min_us = slack;
        }
        s_st.te_lat_us_sum += lat;
        if (lat > s_st.te_lat_max_us) {
            s_st.te_lat_max_us = lat;
        }
        if (stream && s_st.te_prev_seq && seq > s_st.te_prev_seq + 1) {
            s_st.te_skipped += seq - s_st.te_prev_seq - 1;
        }
        s_st.te_prev_seq = stream ? seq : 0;
    }
    portEXIT_CRITICAL(&s_lock);
}

/* Sends f. While its last strip is on the wire, picks the following frame and builds that
 * frame's strip 0 into the free bounce buffer; returns true when *next is ready that way. */
static bool send_frame(frame_t *f, frame_t *next)
{
    const int n = LCD_NATIVE_H / f->rows;
    int queued = 0;
    bool err = false;
    bool have_next = false;

    while (xSemaphoreTake(s_done, 0) == pdTRUE) {
    }

    /* The ping-pong index runs on across frames: the last strip of the previous frame may
     * still be on the wire in the other buffer. */
    int b = f->built ? f->b0 : s_bidx;
    if (!f->built) {
        portENTER_CRITICAL(&s_lock);
        s_st.cold_starts++;
        portEXIT_CRITICAL(&s_lock);
        PHASE(PH_BUILD, 0);
        build_strip(f, 0, b);
    }
    const int64_t c0 = esp_timer_get_time();
    if (f->window_once) {
        PHASE(PH_CASET, 0);
        /* The column window never changes, so it is set once, before the TE wait. */
        static const uint8_t caset[4] = {0, 0, (LCD_NATIVE_W - 1) >> 8, (LCD_NATIVE_W - 1) & 0xFF};
        esp_lcd_panel_io_tx_param(s_io, (int)((QSPI_OP_WRITE_CMD << 24) | (0x2Au << 8)), caset, sizeof(caset));
    }
    {
        const int64_t ready = esp_timer_get_time();
        portENTER_CRITICAL(&s_lock);
        if (f->window_once && (uint32_t)(ready - c0) > s_st.caset_max_us) {
            s_st.caset_max_us = (uint32_t)(ready - c0);
        }
        /* Only back-to-back frames (strip 0 built during the previous one) measure the gap. */
        if (f->built && s_prev_end_us) {
            const uint32_t g = (uint32_t)(ready - s_prev_end_us);
            s_st.gap_us_sum += g;
            s_st.gap_n++;
            if (g > s_st.gap_max_us) {
                s_st.gap_max_us = g;
            }
        }
        portEXIT_CRITICAL(&s_lock);
        s_prev_end_us = 0;
    }
    if (s_te_sync) {
        PHASE(PH_TE, 0);
        wait_te(f->stream);
    }
    const int64_t f0 = esp_timer_get_time();
    s_last_done_us = 0;
    for (int s = 0; s < n; s++) {
        if (s == n - 1) {
            /* Every pixel is in a bounce buffer now; LVGL may render into this frame buffer. */
            release_buffer(f->idx);
        }
        /* The first strip is RAMWR (2Ch), every later one RAMWRC (3Ch): no RASET exists in QSPI
         * mode, so strips must go out in order. Either call waits for the previous strip's DMA
         * before its command phase, which frees the buffer the next build_strip() writes. */
        esp_err_t e;
        PHASE(PH_SEND, s);
        if (f->window_once) {
            const uint32_t ram = (s == 0) ? 0x2Cu : 0x3Cu;
            e = esp_lcd_panel_io_tx_color(s_io, (int)((QSPI_OP_WRITE_COLOR << 24) | (ram << 8)), s_bounce[b],
                                          (size_t)LCD_NATIVE_W * f->rows * 2);
        } else {
            e = esp_lcd_panel_draw_bitmap(s_panel, 0, s * f->rows, LCD_NATIVE_W, (s + 1) * f->rows, s_bounce[b]);
        }
        if (e != ESP_OK) {
            err = true;
            if (s < n - 1) {
                release_buffer(f->idx);
            }
            break;
        }
        queued++;
        b ^= 1;
        if (s + 1 < n) {
            PHASE(PH_BUILD, s + 1);
            build_strip(f, s + 1, b);
        } else if (PHASE(PH_PREPICK, 0), next_frame(next)) {
            build_strip(next, 0, b);
            next->built = true;
            next->b0 = b;
            have_next = true;
        }
    }
    s_bidx = b;

    PHASE(PH_DMA, queued);
    int done = 0;
    while (done < queued) {
        if (xSemaphoreTake(s_done, pdMS_TO_TICKS(DMA_TIMEOUT_MS)) != pdTRUE) {
            break;
        }
        done++;
    }
    const int64_t end = s_last_done_us ? s_last_done_us : esp_timer_get_time();
    const uint32_t send_us = (uint32_t)(end - f0);
    s_prev_end_us = end;

    portENTER_CRITICAL(&s_lock);
    s_st.frames++;
    s_st.strips += (uint32_t)queued;
    if (f->resend) {
        s_st.resent++;
    }
    s_st.rot_us_sum += f->rot_sum;
    if (f->rot_strip_max > s_st.rot_strip_max_us) {
        s_st.rot_strip_max_us = f->rot_strip_max;
    }
    if (f->rot_sum > s_st.rot_frame_max_us) {
        s_st.rot_frame_max_us = f->rot_sum;
    }
    s_st.send_us_sum += send_us;
    if (send_us > s_st.send_max_us) {
        s_st.send_max_us = send_us;
    }
    if (s_st.send_min_us == 0 || send_us < s_st.send_min_us) {
        s_st.send_min_us = send_us;
    }
    if (s_st.first_start_us == 0) {
        s_st.first_start_us = f0;
    }
    s_st.last_start_us = f0;
    s_st.last_end_us = end;
    if (err) {
        s_st.draw_errors++;
    }
    if (done < queued) {
        s_st.dma_timeouts++;
    }
    if (f->csum_on && !err) {
        s_st.csum_frames++;
        if (f->gen != s_csum_gen) {
            s_csum_gen = f->gen;
            s_st.csum_ref = f->csum;
        } else if (f->csum != s_st.csum_ref) {
            s_st.csum_mismatch++;
        }
    }
    portEXIT_CRITICAL(&s_lock);

    if (f->cap) {
        s_cap_nstrips = n;
        s_cap_rows = f->rows;
        s_cap_armed = false;
        xSemaphoreGive(s_capture_done);
    }
    return have_next;
}

static void transport_task(void *arg)
{
    static frame_t cur, next;
    bool have = false;
    for (;;) {
        if (!have) {
            have = next_frame(&cur);
        }
        if (!have) {
            bool finished = false;
            portENTER_CRITICAL(&s_lock);
            if (s_stream_active && s_stream_left == 0) {
                s_stream_active = false;
                finished = true;
            }
            portEXIT_CRITICAL(&s_lock);
            if (finished) {
                xSemaphoreGive(s_stream_done);
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
            continue;
        }
        PHASE(PH_MUX, 0);
        xSemaphoreTake(s_bus_mux, portMAX_DELAY);
        have = send_frame(&cur, &next);
        xSemaphoreGive(s_bus_mux);
        PHASE(PH_IDLE, 0);
        if (have) {
            cur = next;
        }
    }
}

static esp_err_t create_io(uint32_t hz)
{
    esp_lcd_panel_io_spi_config_t io_cfg = AXS15231B_PANEL_IO_QSPI_CONFIG(PIN_LCD_CS, on_color_done, NULL);
    io_cfg.pclk_hz = hz;
    esp_err_t err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_HOST, &io_cfg, &s_io);
    if (err != ESP_OK) {
        return err;
    }
    const axs15231b_vendor_config_t vendor = {
        .init_cmds = s_init_cmds,
        .init_cmds_size = sizeof(s_init_cmds) / sizeof(s_init_cmds[0]),
        .flags = { .use_qspi_interface = 1 },
    };
    const esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = (void *)&vendor,
    };
    return esp_lcd_new_panel_axs15231b(s_io, &dev, &s_panel);
}

static void post_frame(int x)
{
    portENTER_CRITICAL(&s_lock);
    if (s_pending >= 0 && s_pending != x) {
        s_busy[s_pending] = false;
        s_st.superseded++;
    }
    s_pending = x;
    s_busy[x] = true;
    s_front = x;
    s_front_gen++;
    s_st.posted++;
    portEXIT_CRITICAL(&s_lock);
    xTaskNotifyGive(s_task);
}

esp_err_t panel_init(void)
{
    for (int i = 0; i < 2; i++) {
        s_fb[i] = heap_caps_aligned_alloc(64, FB_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_bounce[i] = heap_caps_aligned_alloc(64, BOUNCE_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!s_fb[i] || !s_bounce[i]) {
            ESP_LOGE(TAG, "buffer allocation failed");
            return ESP_ERR_NO_MEM;
        }
        memset(s_fb[i], 0, FB_BYTES);
    }
    ESP_LOGI(TAG, "frame buffers %p %p (PSRAM, %u B each), bounce %p %p (internal DMA, %u B each)",
             s_fb[0], s_fb[1], (unsigned)FB_BYTES, s_bounce[0], s_bounce[1], (unsigned)BOUNCE_BYTES);

    s_bus_mux = xSemaphoreCreateMutex();
    s_done = xSemaphoreCreateCounting(64, 0);
    s_released = xSemaphoreCreateBinary();
    s_stream_done = xSemaphoreCreateBinary();
    s_capture_done = xSemaphoreCreateBinary();
    s_te_sem = xSemaphoreCreateBinary();
    if (!s_bus_mux || !s_done || !s_released || !s_stream_done || !s_capture_done || !s_te_sem) {
        return ESP_ERR_NO_MEM;
    }

    spi_bus_config_t bus = AXS15231B_PANEL_BUS_QSPI_CONFIG(PIN_LCD_SCLK, PIN_LCD_D0, PIN_LCD_D1,
                                                            PIN_LCD_D2, PIN_LCD_D3, BOUNCE_BYTES);
    /* The SPI ISR must run on the transport's core. With the ISR on core 0 and the transport
     * acquiring the bus on core 1, the bus-lock handover after a queued strip occasionally
     * never completed and spi_device_acquire_bus() blocked forever (core dumps
     * logs/coredump_1.txt and _2.txt, both in spi_bus_lock.c dev_wait). */
    bus.isr_cpu_id = (TRANSPORT_CORE == 1) ? ESP_INTR_CPU_AFFINITY_1 : ESP_INTR_CPU_AFFINITY_0;
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_SPI_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "spi bus");
    ESP_RETURN_ON_ERROR(create_io(s_pclk_hz), TAG, "panel io");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "init");
    ESP_LOGI(TAG, "QSPI %lu Hz, vendor init table (%u commands) sent", (unsigned long)s_pclk_hz,
             (unsigned)(sizeof(s_init_cmds) / sizeof(s_init_cmds[0])));

    const gpio_config_t te = {
        .pin_bit_mask = 1ULL << PIN_LCD_TE,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&te), TAG, "te gpio");
    const esp_err_t isr = gpio_install_isr_service(0);
    if (isr != ESP_OK && isr != ESP_ERR_INVALID_STATE) {
        return isr;
    }
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(PIN_LCD_TE, te_isr, NULL), TAG, "te isr");

    if (xTaskCreatePinnedToCore(transport_task, "lcd_xport", 4096, NULL, TRANSPORT_PRIO, &s_task,
                                TRANSPORT_CORE) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    /* Black first frame through the real path, then display on (false = DISPON in this driver). */
    post_frame(0);
    for (int i = 0; i < 50; i++) {
        panel_stats_t st;
        panel_stats_take(&st, false);
        if (st.frames > 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, false), TAG, "disp on");
    panel_stats_t st;
    panel_stats_take(&st, true);
    ESP_LOGI(TAG, "black frame sent (%lu frame, %lu draw errors, %lu DMA timeouts), DISPON sent",
             (unsigned long)st.frames, (unsigned long)st.draw_errors, (unsigned long)st.dma_timeouts);
    return ESP_OK;
}

/* ---- LVGL ---- */

static void render_start_cb(lv_disp_drv_t *drv)
{
    s_render_t0 = esp_timer_get_time();
}

static void flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p)
{
    if (!lv_disp_flush_is_last(drv)) {
        lv_disp_flush_ready(drv);
        return;
    }
    const int64_t now = esp_timer_get_time();
    const int x = ((uint16_t *)color_p == s_fb[0]) ? 0 : 1;
    const int y = x ^ 1;
    if (s_render_t0) {
        const uint32_t r = (uint32_t)(now - s_render_t0);
        s_render_t0 = 0;
        portENTER_CRITICAL(&s_lock);
        s_st.render_n++;
        s_st.render_us_sum += r;
        if (r > s_st.render_max_us) {
            s_st.render_max_us = r;
        }
        portEXIT_CRITICAL(&s_lock);
    }
    post_frame(x);

    /* LVGL renders the next frame into y; hold it off only while the transport reads y. */
    bool waited = false;
    bool timed_out = false;
    for (;;) {
        portENTER_CRITICAL(&s_lock);
        const bool busy = s_busy[y];
        portEXIT_CRITICAL(&s_lock);
        if (!busy) {
            break;
        }
        waited = true;
        if (esp_timer_get_time() - now > LV_WAIT_MAX_US) {
            timed_out = true;
            break;
        }
        xSemaphoreTake(s_released, pdMS_TO_TICKS(2));
    }
    if (waited) {
        const uint32_t w = (uint32_t)(esp_timer_get_time() - now);
        portENTER_CRITICAL(&s_lock);
        s_st.lv_waits++;
        s_st.lv_wait_us_sum += w;
        if (w > s_st.lv_wait_max_us) {
            s_st.lv_wait_max_us = w;
        }
        if (timed_out) {
            s_st.lv_wait_timeouts++;
        }
        portEXIT_CRITICAL(&s_lock);
    }
    lv_disp_flush_ready(drv);
}

lv_disp_t *panel_lvgl_register(void)
{
    lv_disp_draw_buf_init(&s_draw_buf, s_fb[0], s_fb[1], UI_W * UI_H);
    lv_disp_drv_init(&s_drv);
    s_drv.hor_res = UI_W;
    s_drv.ver_res = UI_H;
    s_drv.draw_buf = &s_draw_buf;
    s_drv.direct_mode = 1;
    s_drv.flush_cb = flush_cb;
    s_drv.render_start_cb = render_start_cb;
    return lv_disp_drv_register(&s_drv);
}

/* ---- settings ---- */

/* Console-side access to the bus. Bounded, so a wedged transport cannot hang the console. */
static bool bus_take(void)
{
    if (xSemaphoreTake(s_bus_mux, pdMS_TO_TICKS(BUS_TAKE_MS)) == pdTRUE) {
        return true;
    }
    ESP_LOGE(TAG, "bus busy for %d ms: transport phase %d strip %d for %lld us", BUS_TAKE_MS, s_phase,
             s_phase_strip, (long long)(esp_timer_get_time() - s_phase_us));
    return false;
}

void panel_get_settings(panel_settings_t *out)
{
    out->pclk_hz = s_pclk_hz;
    out->strip = s_strip;
    out->nstrips = LCD_NATIVE_H / s_strip;
    out->te_sync = s_te_sync;
    out->te_edge = s_te_edge;
    out->rotation = s_rotation;
    out->xfer_stream = s_xfer_stream;
}

esp_err_t panel_set_clock(uint32_t hz)
{
    if (hz < 1000000 || hz > 80000000) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bus_take()) {
        return ESP_ERR_TIMEOUT;
    }
    esp_lcd_panel_del(s_panel);
    esp_lcd_panel_io_del(s_io);
    s_panel = NULL;
    s_io = NULL;
    const esp_err_t err = create_io(hz);
    if (err == ESP_OK) {
        s_pclk_hz = hz;
    }
    xSemaphoreGive(s_bus_mux);
    ESP_LOGI(TAG, "QSPI clock %lu Hz: %s", (unsigned long)hz, esp_err_to_name(err));
    return err;
}

esp_err_t panel_set_strip(int rows)
{
    if (rows < 2 || rows > STRIP_MAX || (rows & 1) || (LCD_NATIVE_H % rows) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!bus_take()) {
        return ESP_ERR_TIMEOUT;
    }
    s_strip = rows;
    xSemaphoreGive(s_bus_mux);
    return ESP_OK;
}

void panel_set_te_sync(bool on)
{
    s_te_sync = on;
}

esp_err_t panel_set_xfer_stream(bool on)
{
    if (!bus_take()) {
        return ESP_ERR_TIMEOUT;
    }
    s_xfer_stream = on;
    xSemaphoreGive(s_bus_mux);
    return ESP_OK;
}

void panel_set_te_edge(te_edge_t edge)
{
    s_te_edge = edge;
}

esp_err_t panel_set_rotation(int degrees)
{
    if (degrees != 90 && degrees != 270) {
        return ESP_ERR_INVALID_ARG;
    }
    s_rotation = degrees;
    return ESP_OK;
}

esp_err_t panel_send_cmd(uint8_t cmd, const uint8_t *data, size_t len)
{
    if (!bus_take()) {
        return ESP_ERR_TIMEOUT;
    }
    const esp_err_t err = esp_lcd_panel_io_tx_param(s_io, (int)((QSPI_OP_WRITE_CMD << 24) | ((uint32_t)cmd << 8)), data, len);
    xSemaphoreGive(s_bus_mux);
    return err;
}

esp_err_t panel_read_reg(uint8_t opcode, uint8_t cmd, uint8_t *buf, size_t len)
{
    if (!bus_take()) {
        return ESP_ERR_TIMEOUT;
    }
    const esp_err_t err = esp_lcd_panel_io_rx_param(s_io, (int)(((uint32_t)opcode << 24) | ((uint32_t)cmd << 8)), buf, len);
    xSemaphoreGive(s_bus_mux);
    return err;
}

/* ---- stats, TE measurement ---- */

void panel_stats_take(panel_stats_t *out, bool reset)
{
    static int64_t s_reset_us;
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    *out = s_st;
    out->window_us = now - s_reset_us;
    if (reset) {
        memset(&s_st, 0, sizeof(s_st));
        s_csum_gen = UINT32_MAX;
        s_reset_us = now;
    }
    portEXIT_CRITICAL(&s_lock);
}

void panel_te_measure(uint32_t ms, te_measure_t *out)
{
    portENTER_CRITICAL(&s_te_lock);
    memset(&s_te_acc, 0, sizeof(s_te_acc));
    portEXIT_CRITICAL(&s_te_lock);
    vTaskDelay(pdMS_TO_TICKS(ms));
    portENTER_CRITICAL(&s_te_lock);
    const te_acc_t a = s_te_acc;
    portEXIT_CRITICAL(&s_te_lock);
    memset(out, 0, sizeof(*out));
    out->rising = a.rising;
    out->falling = a.falling;
    out->period_n = a.p_n;
    out->period_avg_us = a.p_n ? (uint32_t)(a.p_sum / a.p_n) : 0;
    out->period_min_us = a.p_min;
    out->period_max_us = a.p_max;
    out->high_n = a.h_n;
    out->high_avg_us = a.h_n ? (uint32_t)(a.h_sum / a.h_n) : 0;
    out->high_min_us = a.h_min;
    out->high_max_us = a.h_max;
    out->low_n = a.l_n;
    out->low_avg_us = a.l_n ? (uint32_t)(a.l_sum / a.l_n) : 0;
    out->low_min_us = a.l_min;
    out->low_max_us = a.l_max;
    out->level_now = gpio_get_level(PIN_LCD_TE);
}

/* ---- streaming, resend, checksum, capture ---- */

esp_err_t panel_stream(uint32_t frames, uint32_t timeout_ms)
{
    xSemaphoreTake(s_stream_done, 0);
    portENTER_CRITICAL(&s_lock);
    const bool ok = s_front >= 0;
    if (ok) {
        s_stream_left = frames;
        s_stream_active = true;
    }
    portEXIT_CRITICAL(&s_lock);
    if (!ok) {
        return ESP_ERR_INVALID_STATE;
    }
    xTaskNotifyGive(s_task);
    if (xSemaphoreTake(s_stream_done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        portENTER_CRITICAL(&s_lock);
        s_stream_left = 0;
        s_stream_active = false;
        portEXIT_CRITICAL(&s_lock);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

void panel_set_resend(bool on)
{
    portENTER_CRITICAL(&s_lock);
    s_resend = on;
    portEXIT_CRITICAL(&s_lock);
    xTaskNotifyGive(s_task);
}

void panel_set_checksum(bool on)
{
    portENTER_CRITICAL(&s_lock);
    s_checksum = on;
    s_csum_gen = UINT32_MAX;
    portEXIT_CRITICAL(&s_lock);
}

const uint16_t *panel_front_buffer(void)
{
    portENTER_CRITICAL(&s_lock);
    const int f = s_front;
    portEXIT_CRITICAL(&s_lock);
    return f >= 0 ? s_fb[f] : NULL;
}

uint32_t panel_front_gen(void)
{
    portENTER_CRITICAL(&s_lock);
    const uint32_t g = s_front_gen;
    portEXIT_CRITICAL(&s_lock);
    return g;
}

esp_err_t panel_capture_wire_arm(uint16_t *dst, uint32_t *strip_crc, int max_strips, uint32_t gen)
{
    if (!bus_take()) {
        return ESP_ERR_TIMEOUT;
    }
    xSemaphoreTake(s_capture_done, 0);
    s_cap_dst = dst;
    s_cap_crc = strip_crc;
    s_cap_max = max_strips;
    s_cap_gen = gen;
    s_cap_armed = true;
    xSemaphoreGive(s_bus_mux);
    return ESP_OK;
}

esp_err_t panel_capture_wire_wait(int *nstrips, int *strip_rows, uint32_t timeout_ms)
{
    if (xSemaphoreTake(s_capture_done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        s_cap_armed = false;
        return ESP_ERR_TIMEOUT;
    }
    *nstrips = s_cap_nstrips;
    *strip_rows = s_cap_rows;
    return ESP_OK;
}

void panel_diag(void)
{
    static const char *const names[] = {"idle", "mux", "build", "caset", "te", "send", "prepick", "dma"};
    portENTER_CRITICAL(&s_lock);
    const int pending = s_pending, front = s_front;
    const bool b0 = s_busy[0], b1 = s_busy[1];
    const uint32_t left = s_stream_left;
    portEXIT_CRITICAL(&s_lock);
    const int ph = s_phase;
    printf("XPORT phase=%s strip=%d for_us=%lld pending=%d front=%d busy=%d%d stream_left=%lu bidx=%d task_state=%d\n",
           (ph >= 0 && ph < 8) ? names[ph] : "?", s_phase_strip, (long long)(esp_timer_get_time() - s_phase_us),
           pending, front, b0, b1, (unsigned long)left, s_bidx, (int)eTaskGetState(s_task));
}