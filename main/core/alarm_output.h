/*
 * What the alarm engine asks of the sound and light hardware. A later stage implements these
 * for the board's speaker and backlight; until then the weak defaults in alarm_output_log.c
 * only log. All three are called from the core's tick task with the engine lock held, so an
 * implementation must return at once: start a tone sequence and come back, never play it here.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One repetition of an alarm tone (alarm_tone_t index) at volume_pct 0..100. The engine calls
 * it again every 3 s while the alarm keeps sounding, with the volume it wants for that repeat
 * (escalation and the urgent-low 100 % are already applied). */
void alarm_output_play(uint8_t tone, uint8_t volume_pct);

/* Stop any tone now. */
void alarm_output_silence(void);

/* The alert takeover is up (on) or gone. led: the tier asks for the LED flash. */
void alarm_output_visual(bool on, bool led);

#ifdef __cplusplus
}
#endif
