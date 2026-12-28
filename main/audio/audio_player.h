/*
 * The mixer that decides what the speaker plays: four layers, highest first.
 *   alarm  - set by the alarm engine or the fake-model watcher; nothing else can mask it.
 *   manual - console tests (tone, alarmtest), audio_tone() and the settings preview; timed or until
 *            stopped. A test under an alarm is paused; a preview is dropped.
 *   voice  - spoken weather: 16 kHz PCM clips, played once, dropped (not paused) when an alarm or
 *            a test starts, and never started while either is set.
 *   cue    - one-shot boot, success and battery sounds; dropped if anything else is playing.
 * Single-threaded: only the audio task calls these. Pure C, built on the host by tests/audio.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "audio_gen.h"
#include "audio_patterns.h"

typedef enum {
    AUDIO_SRC_NONE = 0,
    AUDIO_SRC_ALARM,
    AUDIO_SRC_MANUAL,
    AUDIO_SRC_CUE,
    AUDIO_SRC_VOICE,
} audio_src_t;

#define AUDIO_VOICE_RATE      16000
#define AUDIO_VOICE_UPSAMPLE  (AUDIO_RATE_HZ / AUDIO_VOICE_RATE)   /* output frames per speech sample */
#define AUDIO_VOICE_FADE_MS   20     /* envelope at each clip edge */
#define AUDIO_SPEECH_MAX      40     /* segments in one sentence, at least voice_compose.h's VOICE_SEQ_MAX */

/* Speech level (system.voice_volume). At 100 percent the loudest clip of the bank peaks at 0.9 of
 * full scale; each 10 percent below that is 3 dB quieter, so 10 percent is -27 dB. Every speech
 * sample is also hard-limited to the same 0.9 of full scale, so no setting and no bank can clip. */
#define AUDIO_VOICE_PEAK_TARGET   29491                 /* 0.9 x 32767 */
#define AUDIO_VOICE_STEP_DB       3                     /* per 10 percent */
#define AUDIO_VOICE_NOMINAL_PEAK  8231                  /* -12 dBFS, what tools/make_voice_bank.py writes */
#define AUDIO_VOICE_GAIN_MAX      (16 * 32768)          /* Q15: a near-silent bank is not boosted past 24 dB */
#define AUDIO_VOICE_VOLUME_MIN    10
#define AUDIO_VOICE_VOLUME_MAX    100

_Static_assert(AUDIO_RATE_HZ % AUDIO_VOICE_RATE == 0, "speech is upsampled by an integer ratio");

typedef struct {
    const int16_t *pcm;       /* NULL: a pause */
    uint32_t       samples;   /* at AUDIO_VOICE_RATE */
} audio_seg_t;

typedef struct {
    audio_seg_t seg[AUDIO_SPEECH_MAX];
    uint8_t     count;
    uint8_t     volume;       /* system.voice_volume, 10-100 percent (rounded to the nearest 10) */
    int16_t     bank_peak;    /* the loudest decoded sample of the whole bank; 0 = the nominal -12 dBFS */
} audio_speech_t;

typedef struct {
    audio_gen_t     gen;
    audio_runner_t  run;
    audio_src_t     playing;
    uint8_t         cur_vol;
    audio_wave_t    cur_wave;
    bool            reload;

    const audio_pattern_t *alarm;
    uint8_t                alarm_vol;

    const audio_pattern_t *manual;
    uint8_t                manual_vol;
    audio_wave_t           manual_wave;
    uint32_t               manual_left;   /* frames, UINT32_MAX = until stopped */
    bool                   preview;       /* the manual layer holds a settings preview */

    const audio_pattern_t *cue;
    uint8_t                cue_vol;

    audio_step_t    tone_step;            /* storage for audio_player_tone() */
    audio_pattern_t tone_pat;

    audio_speech_t  speech;
    bool            speaking;
    bool            v_cancel;             /* fading out because an alarm or a test took over */
    uint8_t         v_seg;
    uint8_t         v_phase;              /* which output frame within the current 16 kHz sample */
    uint32_t        v_pos;                /* 16 kHz sample within the segment */
    int32_t         v_gain;               /* Q15 */
    int32_t         v_step;
} audio_player_t;

void audio_player_init(audio_player_t *p);

/* pat NULL = no alarm. The same pattern with a new volume ramps the level without restarting. */
void audio_player_alarm(audio_player_t *p, const audio_pattern_t *pat, uint8_t vol);

/* The alarm engine's path: start pat from its first step on every call, even if it is the
 * pattern already playing. pat NULL silences, the same as audio_player_alarm(p, NULL, 0). */
void audio_player_alarm_restart(audio_player_t *p, const audio_pattern_t *pat, uint8_t vol);

/* frames 0 = until audio_player_stop_manual(). wave AUDIO_WAVE_PATTERN keeps the pattern's. */
void audio_player_manual(audio_player_t *p, const audio_pattern_t *pat, uint8_t vol, audio_wave_t wave,
                         uint32_t frames);
void audio_player_tone(audio_player_t *p, uint32_t hz, uint8_t vol, audio_wave_t wave, uint32_t frames);
void audio_player_stop_manual(audio_player_t *p);   /* also drops a cue */

/* A settings preview on the manual layer: pat once at exactly vol. Never sounds while an alarm is
 * set: refused then, and dropped (not paused) when an alarm arrives. A console test replaces it. */
void audio_player_preview(audio_player_t *p, const audio_pattern_t *pat, uint8_t vol);
/* Ends a preview; a console test on the same layer is left playing. */
void audio_player_stop_preview(audio_player_t *p);
bool audio_player_previewing(const audio_player_t *p);

void audio_player_cue(audio_player_t *p, const audio_pattern_t *pat, uint8_t vol);

/* Q15 gain for speech at `volume` percent from a bank whose loudest sample is bank_peak:
 * AUDIO_VOICE_PEAK_TARGET / bank_peak at 100 percent, AUDIO_VOICE_STEP_DB less per 10 percent
 * below, capped at AUDIO_VOICE_GAIN_MAX. */
int32_t audio_voice_gain_q15(uint8_t volume, int32_t bank_peak);
/* The volume to speak at from a settings read: the value when the read worked (clamped to 10-100),
 * else last_good (a getter that misses its lock keeps the last value that worked). */
uint8_t audio_voice_volume_pick(bool read_ok, int32_t value, uint8_t last_good);

/* Starts speech, copying *s. Refused (false) while an alarm or a test is set, or while speaking. */
bool audio_player_speak(audio_player_t *p, const audio_speech_t *s);
/* Fades speech out within AUDIO_FADE_MS and drops it. */
void audio_player_stop_speech(audio_player_t *p);
bool audio_player_speaking(const audio_player_t *p);

void audio_player_render(audio_player_t *p, int16_t *out, uint32_t frames);

audio_src_t audio_player_source(const audio_player_t *p);
/* Nothing selected and the output already at zero. */
bool audio_player_idle(const audio_player_t *p);
