/*
 * Guition JC3248W535C_I_Y (ESP32-S3 N16R8, AXS15231B 320x480 QSPI LCD + I2C touch).
 * Pin sources and status: docs/hardware/BOARD_JC3248W535C.md section 2.
 */
#pragma once

/* Panel, native orientation is portrait. */
#define LCD_NATIVE_W        320
#define LCD_NATIVE_H        480
/* UI, landscape, rotated in software (the controller cannot swap axes beyond 360 columns). */
#define UI_W                480
#define UI_H                320

/* QSPI LCD on SPI2. No reset GPIO (the panel reset is the EN net) and no DC line. */
#define LCD_SPI_HOST        SPI2_HOST
#define PIN_LCD_CS          45
#define PIN_LCD_SCLK        47
#define PIN_LCD_D0          21
#define PIN_LCD_D1          48
#define PIN_LCD_D2          40
#define PIN_LCD_D3          39
#define PIN_LCD_TE          38

/* Backlight: GPIO1 drives a low-side N-MOSFET, active high, 10 k pull-down holds it off in reset. */
#define PIN_LCD_BL          1
/* Above the audible band and far above camera banding rates. */
#define BL_PWM_HZ           25000

/* Touch: same controller chip, I2C0. 4.7 k pull-ups on the board. INT goes to GPIO3 through R17. */
#define TOUCH_I2C_PORT      0
#define PIN_TOUCH_SDA       4
#define PIN_TOUCH_SCL       8
#define PIN_TOUCH_INT       3
#define TOUCH_I2C_ADDR      0x3B
#define TOUCH_I2C_HZ        400000

/* Transport defaults (runtime-changeable from the console). */
#define LCD_PCLK_HZ_DEFAULT (40 * 1000 * 1000)
/* 48 rows = 10 strips: at 40 MHz the per-strip command overhead decides whether a frame fits
 * one TE period (docs/development/STAGE0_1_RESULTS.md). */
#define STRIP_DEFAULT       48
/* Largest strip the bounce buffers and the SPI bus are sized for: 320 * 48 * 2 = 30720 bytes,
 * below the 32 KB single-transaction limit of the S3 GPSPI DMA. */
#define STRIP_MAX           48

/* Task placement. The transport is pinned away from the LVGL renderer so rotation and
 * rendering overlap. */
#define TRANSPORT_CORE      1
#define TRANSPORT_PRIO      20
#define LVGL_CORE           0
#define LVGL_PRIO           5
#define TOUCH_PRIO          6
#define CONSOLE_PRIO        3

/* ---- track A: audio ---- */
/* I2S class-D amp U4 (NS4168 or AX98357A, unconfirmed) to speaker connector P6, always powered.
 * No MCLK pin: GPIO0 is the BOOT button. */
#define PIN_I2S_BCLK        42
#define PIN_I2S_WS          2
#define PIN_I2S_DOUT        41
/* Below LVGL so audio cannot starve the UI, above the console so a command cannot starve audio. */
#define AUDIO_CORE          0
#define AUDIO_PRIO          4
/* ---- end track A ---- */
