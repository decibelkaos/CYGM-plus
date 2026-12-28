/*
 * Stage 1 render-quality test screens. Every function here must be called with the LVGL lock
 * held. Pages: 1 colour and geometry, 2 text on dark, 3 text on light, 4 glucose digits,
 * 5 touch test. Corner markers (top layer) are on every page: TL red, TR green, BL blue,
 * BR magenta.
 */
#pragma once

#include <stdbool.h>

#define TESTCARD_PAGES 5

void testcard_init(void);
void testcard_show(int page);
int testcard_page(void);
void testcard_tear(bool on);
/* Corner markers on the top layer; the glucose home screen hides them. */
void testcard_markers_show(bool on);
bool testcard_tear_on(void);
/* Prints "LAYOUT ..." / "REGION name x y w h key=value..." / "LAYOUT-END" for the checker. */
void testcard_layout_print(void);
