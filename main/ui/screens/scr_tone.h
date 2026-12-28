/*
 * The tone picker (AUD-5, track ALMUI), drawn over the active page: the 28 tones in the 2.8
 * firmware's display order and groups, opened scrolled to the current tone with it ticked. Play
 * previews a tone at volume through audio_preview_play(); the playing row offers Stop
 * (audio_preview_stop()). A tap on a row stores its tone and returns to the page underneath.
 * Lock held.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cygm_settings.h"

/* tone_id: the tone setting. volume_id: the setting whose value the preview plays at, or 0 to
 * play at fixed_volume (the urgent low's 100). */
void scr_tone_open(const char *title, cygm_setting_id_t tone_id, cygm_setting_id_t volume_id, uint8_t fixed_volume);
/* For the console: the picker's state, and the slot of the row that is playing (-1 none). */
bool scr_tone_up(void);
int scr_tone_playing(void);
/* For the console: Play or Stop on a slot's row (as a tap on its button), choose a slot. */
bool scr_tone_press(int slot);
bool scr_tone_choose(int slot);
