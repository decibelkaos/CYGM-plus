/*
 * Copy for the What's new card, shown once after an update (ui_whatsnew.c). Edit this file with every
 * version that changes what the user sees: one short line per bullet (under 60 characters), plain
 * words, no file names. The thanks line closes the card; the owner names the contributors in it.
 */
#pragma once

static const char *const whats_new_bullets[] = {
    "Predicted low has its own tone and volume now",
    "Set it to sound, or to show on screen only, apart from Low",
    "It starts with the sound your Low alarm had",
    "No data now waits for the first reading after a restart",
    "An update shows its download in the chart's place",
};
#define WHATS_NEW_COUNT (sizeof(whats_new_bullets) / sizeof(whats_new_bullets[0]))

#define WHATS_NEW_THANKS \
    "Thank you to everyone testing CYGM+ and sending in what they find. This update is built on it."
