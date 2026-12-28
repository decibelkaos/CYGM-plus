/*
 * AXS15231B touch over I2C, polled. Raw 8-byte packets are decoded, filtered and mapped to
 * the 480x320 landscape UI with the same math esp_lcd_touch uses (mirror against x_max 319 /
 * y_max 479, then swap), driven by the panel rotation.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

typedef struct {
    bool ack;                   /* 0x3B answered the boot probe */
    uint32_t polls;
    uint32_t i2c_errors;
    uint32_t contact_frames;    /* 00 <1..2> xH xL yH yL with coordinates in range */
    uint32_t idle_frames;       /* filler the controller returns when nothing is touching */
    uint32_t bad_packets;       /* contact header but coordinates out of range */
    uint32_t presses;           /* released -> pressed transitions */
    uint32_t int_edges;         /* falling edges seen on the INT pin candidate */
    uint16_t raw_x_min, raw_x_max, raw_y_min, raw_y_max;
    bool swap_xy, mirror_x, mirror_y;
} touch_stats_t;

esp_err_t touch_init(void);
/* Call with the LVGL lock held. */
void touch_lvgl_register(lv_disp_t *disp);
void touch_set_log(bool on);
void touch_get_stats(touch_stats_t *out);
/* Override the mapping (esp_lcd_touch order: mirror first, then swap). */
void touch_set_map(bool swap_xy, bool mirror_x, bool mirror_y);
/* Re-derive the mapping from the panel rotation (90 or 270). */
void touch_map_for_rotation(int degrees);
/* The last raw (portrait) point, for the touch test screen. */
void touch_last_raw(uint16_t *tx, uint16_t *ty);
