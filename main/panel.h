/*
 * AXS15231B QSPI panel: bus, init, TE, and the transport task that rotates each finished
 * LVGL frame (480x320 landscape, little-endian RGB565, PSRAM) into the panel's native
 * 320x480 portrait order (big-endian on the wire) through two internal DMA bounce strips.
 *
 * LVGL renders in direct mode into two full-size buffers. flush_cb (last area only) posts the
 * buffer to the transport and returns once the *other* buffer, the one LVGL renders into next,
 * is no longer being read. LVGL 8.4 copies the previous frame's dirty areas into that buffer
 * (refr_sync_areas) at the start of the next refresh without checking `flushing`, so the wait
 * has to finish inside flush_cb. The transport never takes the LVGL lock.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

typedef enum {
    TE_EDGE_RISING = 0,
    TE_EDGE_FALLING = 1,
} te_edge_t;

typedef struct {
    uint32_t pclk_hz;
    int strip;          /* landscape columns (= portrait rows) per transfer */
    int nstrips;
    bool te_sync;
    te_edge_t te_edge;
    int rotation;       /* 90 or 270 */
    bool xfer_stream;   /* CASET once per frame instead of draw_bitmap per strip */
} panel_settings_t;

typedef struct {
    int64_t window_us;          /* since the last reset */
    uint32_t frames;            /* frames sent to the panel */
    uint32_t posted;            /* frames posted by LVGL */
    uint32_t superseded;        /* posted frames replaced by a newer one before they were started */
    uint32_t resent;            /* frames sent again from the front buffer (bench, soak) */
    uint32_t strips;            /* strips sent */
    uint64_t rot_us_sum;        /* rotate + byte-swap, all strips */
    uint32_t rot_strip_max_us;
    uint32_t rot_frame_max_us;
    uint64_t send_us_sum;       /* first strip queued -> last strip DMA done */
    uint32_t send_max_us;
    uint32_t send_min_us;
    uint32_t te_waits;
    uint32_t te_timeouts;       /* no edge within 25 ms: frame sent unsynced */
    uint32_t te_skipped;        /* edges missed between back-to-back frames */
    uint32_t te_prev_seq;       /* internal: edge number of the previous streamed frame */
    uint32_t te_late_ready;     /* frames that reached the TE wait after the edge they started on */
    int32_t te_slack_min_us;    /* smallest (edge - ready) time; negative = ready late */
    uint32_t cold_starts;       /* frames whose strip 0 was not built during the previous frame */
    uint32_t gap_max_us;        /* previous frame's last DMA done -> this frame ready for TE */
    uint64_t gap_us_sum;
    uint32_t gap_n;
    uint32_t caset_max_us;
    uint64_t te_wait_us_sum;
    uint64_t te_lat_us_sum;     /* TE edge -> first strip queued */
    uint32_t te_lat_max_us;
    uint32_t draw_errors;       /* esp_lcd_panel_draw_bitmap failures */
    uint32_t dma_timeouts;      /* a queued strip did not report done within 50 ms */
    int64_t first_start_us;
    int64_t last_start_us;
    int64_t last_end_us;
    /* LVGL side */
    uint32_t render_n;
    uint64_t render_us_sum;     /* render_start_cb -> flush_cb(last) */
    uint32_t render_max_us;
    uint32_t lv_waits;          /* flush_cb waited for the transport to release the other buffer */
    uint32_t lv_wait_timeouts;
    uint64_t lv_wait_us_sum;
    uint32_t lv_wait_max_us;
    /* determinism check of the rotated wire data (soak) */
    uint32_t csum_frames;
    uint32_t csum_mismatch;
    uint32_t csum_ref;
} panel_stats_t;

typedef struct {
    uint32_t rising;
    uint32_t falling;
    uint32_t period_n;          /* rising-to-rising intervals */
    uint32_t period_avg_us, period_min_us, period_max_us;
    uint32_t high_n, high_avg_us, high_min_us, high_max_us;
    uint32_t low_n, low_avg_us, low_min_us, low_max_us;
    int level_now;
} te_measure_t;

esp_err_t panel_init(void);
/* Call with the LVGL lock held, after lvgl_port_init(). */
lv_disp_t *panel_lvgl_register(void);

void panel_get_settings(panel_settings_t *out);
/* Re-creates the panel IO at the new clock (the controller keeps its state). */
esp_err_t panel_set_clock(uint32_t hz);
/* rows must divide 480 and be even, up to STRIP_MAX. */
esp_err_t panel_set_strip(int rows);
void panel_set_te_sync(bool on);
esp_err_t panel_set_xfer_stream(bool on);
/* Prints the transport's current step and hand-off state. */
void panel_diag(void);
void panel_set_te_edge(te_edge_t edge);
esp_err_t panel_set_rotation(int degrees);

/* Register write / read on the command line, serialized with the transport. */
esp_err_t panel_send_cmd(uint8_t cmd, const uint8_t *data, size_t len);
esp_err_t panel_read_reg(uint8_t opcode, uint8_t cmd, uint8_t *buf, size_t len);

void panel_stats_take(panel_stats_t *out, bool reset);
void panel_te_measure(uint32_t ms, te_measure_t *out);

/* Send the front buffer `frames` times back to back, without LVGL. Blocks. */
esp_err_t panel_stream(uint32_t frames, uint32_t timeout_ms);
/* Keep re-sending the front buffer whenever nothing new is posted. */
void panel_set_resend(bool on);
/* Checksum of every frame's wire data, compared against the first frame of the same content. */
void panel_set_checksum(bool on);

/* The last frame posted by LVGL: a complete 480x320 RGB565 little-endian image, and the
 * generation number of that post. */
const uint16_t *panel_front_buffer(void);
uint32_t panel_front_gen(void);
/* Copy the wire bytes (portrait 320x480, big-endian RGB565) of the next frame of generation
 * `gen` the transport sends into dst, plus a CRC32 of each strip. The caller must make sure
 * such a frame gets sent (panel_stream(1) re-sends the front buffer). */
esp_err_t panel_capture_wire_arm(uint16_t *dst, uint32_t *strip_crc, int max_strips, uint32_t gen);
esp_err_t panel_capture_wire_wait(int *nstrips, int *strip_rows, uint32_t timeout_ms);
