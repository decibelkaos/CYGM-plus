/*
 * Spoken weather (CONFIG_CYGM_VOICE): implements cygm_speak_weather() and cygm_voice_available()
 * from main/model/cygm_weather.h. With the option off, model/cygm_weather.c supplies logging
 * versions and the functions below do nothing but answer the console.
 *
 * No task of its own: the audio watcher calls voice_load() once at start and voice_service() when
 * woken, and the audio task resolves clip ids with voice_segment(). Every decoded clip is in PSRAM.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "audio_player.h"

/* Reads, checks and decodes the bank from the `voice` partition into PSRAM. Watcher task only. */
void voice_load(void);

/* Speaks the weather if cygm_speak_weather() asked for it. Watcher task only. */
void voice_service(void);

/* The PCM (or pause) for a clip or pause id; false if the id is unknown or no bank is loaded. */
bool voice_segment(uint8_t id, audio_seg_t *seg);

/* The loudest decoded sample of the loaded bank (what 100 percent is scaled from); 0 without one.
 * Set once by voice_load(); the audio task reads it with no lock. */
int16_t voice_bank_peak(void);

/* Console commands speak, say and voice. Returns true if cmd was one of them; on "help" prints its
 * line and returns false. */
bool voice_console_cmd(const char *cmd, const char *args);
