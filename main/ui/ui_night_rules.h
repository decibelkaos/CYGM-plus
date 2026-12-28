/*
 * Night mode's colours (W16 NIGHT), pure C so the host tests can check them. display.night_color picks
 * the palette: 0 Zone (the reading's zone colour, dimmed), 1 Red, 2 Amber, 3 Green, 4 Blue, 5 White.
 */
#pragma once

#include <stdint.h>

enum { NIGHT_COLOR_ZONE = 0, NIGHT_COLOR_RED, NIGHT_COLOR_AMBER, NIGHT_COLOR_GREEN, NIGHT_COLOR_BLUE,
       NIGHT_COLOR_WHITE, NIGHT_COLOR_KINDS };

/* rgb scaled to pct percent of its brightness, each channel rounded. */
uint32_t night_dim_rgb(uint32_t rgb, int pct);
/* The reading's colour for a palette choice; zone_rgb is the day zone colour of the value. */
uint32_t night_ink_rgb(int color, uint32_t zone_rgb);
