/*
 * Speaker output through the I2S class-D amplifier on connector P6, and the alarm-sound watcher.
 *
 * main.c calls audio_start() once. It opens the I2S channel from a task pinned to AUDIO_CORE (so
 * the DMA interrupt lands there too) and starts the watchdog task.
 *
 * Exactly one thing starts and stops alarm sound, chosen at compile time:
 *  - real data core (CONFIG_CYGM_MODEL_FAKE=n): the alarm engine, through alarm_output_play() and
 *    alarm_output_silence() (main/core/alarm_output.h), implemented in audio.c;
 *  - synthetic model (CONFIG_CYGM_MODEL_FAKE=y, no engine): a watcher that polls
 *    cygm_get_snapshot() every 250 ms and sounds alarm_kind while alarm_active && !alarm_snoozed.
 * A real alarm always wins over audio_tone(), console tests and cues. Every function here returns
 * at once.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "alarm_types.h"
#include "audio_gen.h"
#include "audio_patterns.h"
#include "audio_player.h"
#include "cygm_model.h"
#include "esp_err.h"

/* The master volume, not stored: the per-tier volumes are alarm settings the engine applies. It
 * scales only the fake-model watcher's tiers (not urgent low), cues and alarmtest's default, never
 * the engine's alarm_output_play(), which arrives with its final volume. */
#define AUDIO_MASTER_DEFAULT 100

typedef struct {
    bool              ok;                 /* channel open and the DMA advancing */
    uint64_t          frames_written;     /* frames accepted by i2s_channel_write */
    uint32_t          dma_buffers_sent;   /* DMA completions counted in the ISR (liveness) */
    uint32_t          underruns;          /* DMA ran a whole ring ahead of the writer: silence went out */
    uint32_t          write_timeouts;
    uint32_t          write_errors;
    uint32_t          restarts;           /* channel re-initialisations */
    uint32_t          init_failures;
    uint32_t          stalls;             /* watchdog firings */
    uint32_t          snapshot_failures;
    uint32_t          blind_episodes;
    cygm_alarm_kind_t alarm_kind;         /* what the fake-model watcher has decided to sound */
    uint8_t           alarm_volume;
    bool              blind;
    uint32_t          engine_plays;       /* alarm_output_play() calls */
    uint32_t          engine_silences;    /* alarm_output_silence() calls */
    uint8_t           engine_tone;        /* the last play's alarm_tone_t and volume */
    uint8_t           engine_volume;
    uint32_t          speech_refused;     /* speech the audio task turned down (alarm, test or already speaking) */
    int               source;             /* audio_src_t of what is playing */
    uint8_t           master;
    bool              idle_stop;
} audio_stats_t;

esp_err_t audio_init(void);   /* also called by audio_start(); returns the I2S open result */
void      audio_start(void);
/* False while the channel is not open, while a transmit stall is outstanding (only DMA progress
 * clears one), or while a fault is forced from the console. */
bool      audio_ok(void);
/* Bench hook (console "audio fault on|off"): forces audio_ok() false, nothing else changes. */
void      audio_force_fault(bool on);
bool      audio_fault_forced(void);

/* Continuous tone at exactly volume_pct (no master scaling) until audio_stop(). */
void audio_tone(uint32_t freq_hz, uint8_t volume_pct);
/* Stops audio_tone(), a console test and a cue. Never stops an alarm: only alarm_active does. */
void audio_stop(void);

void    audio_set_master_volume(uint8_t pct);
uint8_t audio_get_master_volume(void);

/* One-shot cue, dropped if an alarm or a test is playing. */
void audio_cue(audio_cue_t cue);

/* Settings preview on the test layer, always under an alarm: one repetition of tone at exactly
 * volume (0..100), no master volume. Never sounds while an alarm is set, and is dropped (not
 * resumed) when one arrives. audio_preview_stop() ends it within one 5 ms block. */
void audio_preview_play(alarm_tone_t tone, uint8_t volume);
void audio_preview_stop(void);

/* Plays kind's pattern for seconds, bypassing the snapshot. volume < 0 uses the tier rule (tier
 * volume times master, urgent low fixed at 100); wave AUDIO_WAVE_PATTERN keeps the table's. */
void audio_alarm_test(cygm_alarm_kind_t kind, uint32_t seconds, int volume, audio_wave_t wave);

void audio_get_stats(audio_stats_t *out);

/* An alarm is sounding: the engine played within the last 5 s (real core), or the fake watcher's
 * decision is not quiet. Speech is never started while this is true. */
bool audio_alarm_sounding(void);

/* Posts speech as voice clip ids (and pause ids) and returns at once; the audio task resolves
 * them to the PCM in PSRAM. false if an alarm is sounding; the audio task refuses it too if an
 * alarm or a test is playing by then. */
bool audio_speak_ids(const uint8_t *ids, size_t n, uint8_t volume);
bool audio_speaking(void);

/* Wakes the watcher task now (for a speech request) instead of at its next 250 ms poll. */
void audio_watch_wake(void);

/* Console commands tone, alarmtest, cue, vol and audio. Returns true if cmd was one of them. On
 * "help" it prints its own line and returns false so the main help still prints. */
bool audio_console_cmd(const char *cmd, const char *args);
