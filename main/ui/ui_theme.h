/*
 * Colour tokens (ui_colors.h) and small widget helpers for the 480x320 UI. Every helper must be
 * called with the LVGL lock held.
 *
 * Production-screen rules: no lv_anim_start, no shadows, no lv_label_set_recolor. Touch targets
 * 48 px or more on each axis; no text below 10 px.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cygm_model.h"
#include "lvgl.h"
#include "ui_colors.h"

#define UI_HIT_MIN          48         /* minimum touch target, px per axis */

/* A bare object: no theme padding, border, scrollbar or click. */
lv_obj_t *ui_plain(lv_obj_t *parent);
/* Label with font and colour, no theme style. */
lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, uint32_t rgb, const char *txt);
/* The glass card of the 1.1 look: navy at 235, 1 px edge at 140, radius 10, no shadow. */
void ui_glass_card(lv_obj_t *obj);
/* The card's colour as it lands on the black field. */
lv_color_t ui_card_color(void);

/* Change helpers: each touches the object only when the value really changes, because LVGL
 * invalidates on every set call, even with an identical value. */
void ui_set_text(lv_obj_t *label, const char *txt);
void ui_set_text_color(lv_obj_t *obj, uint32_t rgb);
void ui_set_bg(lv_obj_t *obj, uint32_t rgb, lv_opa_t opa);
void ui_set_hidden(lv_obj_t *obj, bool hidden);

/* Zone colour of a value against the snapshot thresholds (an alarm tier fires at <= low and
 * >= high): red urgent, yellow low, amber high, green in range. */
uint32_t ui_zone_rgb(int mgdl, const cygm_thresholds_t *t);
/* "112" in mg/dL or "6.2" in mmol/L: integer tenths, (mgdl * 555 + 500) / 1000. */
void ui_fmt_glucose(int mgdl, bool mmol, char *buf, size_t n);
