/*
 * The backlight policy's choice of level (backlight_policy.c), as a pure function: no ESP-IDF, no settings
 * reads, built into the firmware and the host tests alike (tests/host/test_bl_rules.c).
 *
 * The order, first that applies wins:
 *   1. alarm boost, 100 %;
 *   2. the slider's preview while it is dragged (5..100);
 *   3. the released preview, held until the setting lands (5..100);
 *   4. no level yet: 0 until the first explicit level arrives (main.c's boot order), whatever night says;
 *   5. the night level (display.night_brightness, 5..100) while night mode is on and the home screen is shown;
 *   6. the day level (0..100): by day, and at night while a page covers the home screen.
 */
#pragma once

#include <stdbool.h>

typedef struct {
    bool boost;         /* the engine's alarm visual or the takeover on screen */
    int  preview;       /* the slider's level while dragged, -1 when none */
    int  held;          /* the released preview level until the setting lands, -1 when none */
    bool night;         /* display.night */
    int  night_level;   /* display.night_brightness */
    bool home;          /* the home screen is the active screen */
    int  day;           /* the day level: display.brightness or an explicit backlight_set() */
    bool day_set;       /* a day level has arrived */
} bl_inputs_t;

/* The percent for the panel; *reason (may be NULL) is set to a static string: "alarm boost", "preview",
 * "preview released, waiting for the setting", "night level", "day level (page open at night)" or
 * "day level". */
int bl_target(const bl_inputs_t *in, const char **reason);
