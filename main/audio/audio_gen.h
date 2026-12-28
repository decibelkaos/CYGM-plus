/*
 * Tone generator: a phase-accumulator oscillator with a 5 ms amplitude ramp on every level change,
 * and the volume curve. Pure C with no ESP-IDF dependency, so tests/audio builds it on the host.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* 32 kHz: every tone is at most 2800 Hz and speech is 16 kHz (an exact x2), and the DMA ring that
 * must live in internal RAM costs a third less than at 48 kHz. */
#define AUDIO_RATE_HZ        32000
#define AUDIO_FRAMES_PER_MS  (AUDIO_RATE_HZ / 1000)
#define AUDIO_FADE_MS        5
#define AUDIO_FADE_FRAMES    (AUDIO_FADE_MS * AUDIO_FRAMES_PER_MS)
#define AUDIO_FULL_SCALE     32767
#define AUDIO_MAX_HZ         15000   /* below the 16 kHz Nyquist limit */

typedef enum {
    AUDIO_WAVE_SQUARE = 0,
    AUDIO_WAVE_SINE,
    AUDIO_WAVE_PATTERN,   /* "whatever the pattern says", only meaningful as an override argument */
} audio_wave_t;

typedef struct {
    uint32_t phase;
    uint32_t inc;
    int32_t  amp;          /* current amplitude, Q15 shifted left by 8 so a ramp has 240 even steps */
    int32_t  target;
    int32_t  step;
    uint8_t  wave;
    bool     pending;      /* a waveform change waits until the old one has faded to zero */
    uint32_t next_inc;
    int32_t  next_target;
    uint8_t  next_wave;
} audio_gen_t;

/* Volume 0-100 to peak amplitude 0..AUDIO_FULL_SCALE. The 2.8" firmware's duty table put the
 * square wave's fundamental at (volume/100)^1.5 of full scale; this keeps that curve. */
uint16_t audio_volume_to_amp(uint8_t pct);

/* pct * master / 100, rounded, both clamped to 100. */
uint8_t audio_volume_scale(uint8_t pct, uint8_t master_pct);

void audio_gen_init(audio_gen_t *g);

/* Retune. hz 0 or amp 0 fades to silence at the current pitch. A pitch change while sounding is
 * phase-continuous; an amplitude change ramps over at most AUDIO_FADE_FRAMES. */
void audio_gen_set(audio_gen_t *g, uint32_t hz, uint16_t amp, audio_wave_t wave);

/* Writes frames stereo frames (L == R) into out. */
void audio_gen_fill(audio_gen_t *g, int16_t *out, uint32_t frames);

/* True once the output is exactly zero and no sound is pending. */
bool audio_gen_silent(const audio_gen_t *g);
