/*
 * Colour tokens of the 480x320 UI, as 0xRRGGBB, with no LVGL so host tests can read them
 * (tests/host/test_kit.c checks the contrast of every text and background pair the kit draws).
 * ui_theme.h includes this file. Test card 1 carries the original twelve swatches.
 *
 * Text must keep a WCAG contrast of 4.5:1 on its background (3:1 at 24 px and larger). The brand
 * accent blue and red are too light under white text; buttons with white text use the _BTN_
 * shades, and red text on a card or panel uses COLOR_TEXT_RED.
 */
#pragma once

#define COLOR_BG            0x000000   /* the field is black */
#define COLOR_TEXT_WHITE    0xFFFFFF
#define COLOR_TEXT_GRAY     0x9CA3AF   /* 5.8:1 on a card, 8.3:1 on black */
#define COLOR_TEXT_DIM      0x6B7280   /* 3.0:1 on a card: never for text that must be read there */
#define COLOR_ACCENT_BLUE   0x3B82F6   /* fills, rings, indicators; white on it is only 3.7:1 */
#define COLOR_ACCENT_LIGHT  0x60A5FA
#define COLOR_GREEN         0x22C55E   /* in range */
#define COLOR_YELLOW        0xFACC15   /* low / warning */
#define COLOR_ORANGE        0xF59E0B   /* high */
#define COLOR_RED           0xEF4444   /* urgent; white on it is only 3.8:1, on a card 3.9:1 */
#define COLOR_BTN_BLUE      0x2563EB   /* a button with white text (5.2:1): Next, Save, Keep, Stop */
#define COLOR_BTN_RED       0xDC2626   /* a button or solid banner with white text (4.8:1) */
#define COLOR_TEXT_RED      0xF87171   /* red text on a card (5.3:1) or a panel (5.5:1) */
#define CYGM_CARD_BG        0x1B2A4E
#define CYGM_CARD_OPA       235
#define CYGM_PANEL_BG       0x16244A
#define CYGM_BTN_BG         0x25386A
#define CYGM_EDGE           0x4B66A6
#define CYGM_EDGE_OPA       140
