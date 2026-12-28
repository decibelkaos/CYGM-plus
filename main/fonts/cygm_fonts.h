/*
 * Custom fonts from the Montserrat Medium TTF that ships in
 * managed_components/lvgl__lvgl/scripts/built_in_font (SIL Open Font License); each .c file's
 * header carries the command that made it.
 */
#pragma once

#include "lvgl.h"

/* 200 px, 4 bpp, uncompressed: "-", ".", "0"-"9" only. Digits are 141-144 px tall. Made with
 * lv_font_conv 1.5.2; the command line is also in docs/development/STAGE2_UI.md. */
LV_FONT_DECLARE(font_glucose_200)

/* 184 px (chart arrangement) and 120 px (dual-card arrangement), the same glyphs. Digits are
 * 130-133 and 85-87 px tall. Not rasterised from the TTF: running lv_font_conv was not permitted
 * for this stage, so these are the 200 px font resampled by area weighting with
 * tools/font_scale.py. The lv_font_conv line of the 200 px font with --size 184 or --size 120 can
 * replace them whenever that tool may be run. */
LV_FONT_DECLARE(font_glucose_184)
LV_FONT_DECLARE(font_glucose_120)
