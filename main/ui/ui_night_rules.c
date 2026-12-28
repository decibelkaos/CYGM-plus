#include "ui_night_rules.h"

#include "ui_colors.h"

#define ZONE_PCT 55   /* the zone colours at night; a green zone shows as white at this level */

/* The fixed palette, indexed by display.night_color (Zone is computed). */
static const uint32_t PALETTE[NIGHT_COLOR_KINDS] = {
    [NIGHT_COLOR_RED] = 0x8F2424,
    [NIGHT_COLOR_AMBER] = 0x8A5410,
    [NIGHT_COLOR_GREEN] = 0x1F7A3C,
    [NIGHT_COLOR_BLUE] = 0x2F57B8,
    [NIGHT_COLOR_WHITE] = 0x8C8C8C,
};

uint32_t night_dim_rgb(uint32_t rgb, int pct)
{
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    uint32_t out = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        const uint32_t c = (rgb >> shift) & 0xFF;
        out |= ((c * (uint32_t)pct + 50) / 100) << shift;
    }
    return out;
}

uint32_t night_ink_rgb(int color, uint32_t zone_rgb)
{
    if (color > NIGHT_COLOR_ZONE && color < NIGHT_COLOR_KINDS) {
        return PALETTE[color];
    }
    /* The day numeral is white while in range, so the zone choice keeps that at night. */
    return night_dim_rgb(zone_rgb == COLOR_GREEN ? COLOR_TEXT_WHITE : zone_rgb, ZONE_PCT);
}
