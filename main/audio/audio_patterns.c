#include "audio_patterns.h"

#include <stddef.h>

#include "alarm_types.h"

/* 2400 Hz sat in the 2.8" speaker's loudest band. This speaker's band is unmeasured: the bench
 * plan sweeps it, and only this constant moves if it differs. */
#define BEEP_HZ 2400

/* Repeat period of every repeating alarm: the old repeat timer fired every 3000 ms. */
#define ALARM_PERIOD_MS 3000

#define N(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))

/* Old ALARM_TONE_BEEP_3, the default of both urgent tiers. */
static const audio_step_t s_beep3[] = {
    {BEEP_HZ, 200}, {0, 100}, {BEEP_HZ, 200}, {0, 100}, {BEEP_HZ, 200},
};

/* Old ALARM_TONE_CHIME, the default of both warning tiers, played legato. */
static const audio_step_t s_chime[] = {
    {600, 150}, {700, 150}, {800, 150},
};

/* Old ALARM_TONE_ASCENDING, the data-gap default (chosen to differ from every threshold tier). */
static const audio_step_t s_ascending[] = {
    {523, 150}, {587, 150}, {659, 150}, {698, 150}, {784, 150}, {880, 150}, {988, 150}, {1047, 150},
};

static const audio_step_t s_boot[] = {
    {523, 100}, {784, 100},
};

static const audio_step_t s_success[] = {
    {523, 100}, {659, 100}, {784, 100}, {1047, 200},
};

static const audio_step_t s_low_battery[] = {
    {800, 100}, {0, 250}, {800, 100}, {0, 250}, {800, 100},
};

static const audio_step_t s_shutdown[] = {
    {400, 500},
};

/* Square for every warning and alarm: at the same peak, so with no clipping, a square carries
 * 3 dB more power than a sine and its fundamental alone is 2.1 dB higher (4/pi), and the old
 * piezo path was a square wave too. Sine for the two cues that are meant to be gentle.
 * Urgent low keeps the old guard: full volume whatever the tier or master volume says.
 * Data gap plays once per activation, as the old one-shot did; predicted low repeats, because the
 * old firmware raised it with the low-warning tier's settings, which always repeat. */
static const audio_pattern_t s_alarms[] = {
    [CYGM_ALARM_URGENT_LOW]    = {"urgent_low",    s_beep3,     N(s_beep3),     ALARM_PERIOD_MS, 100, AUDIO_WAVE_SQUARE, true},
    [CYGM_ALARM_LOW]           = {"low",           s_chime,     N(s_chime),     ALARM_PERIOD_MS, 60,  AUDIO_WAVE_SQUARE, false},
    [CYGM_ALARM_HIGH]          = {"high",          s_chime,     N(s_chime),     ALARM_PERIOD_MS, 60,  AUDIO_WAVE_SQUARE, false},
    [CYGM_ALARM_URGENT_HIGH]   = {"urgent_high",   s_beep3,     N(s_beep3),     ALARM_PERIOD_MS, 80,  AUDIO_WAVE_SQUARE, false},
    [CYGM_ALARM_PREDICTED_LOW] = {"predicted_low", s_chime,     N(s_chime),     ALARM_PERIOD_MS, 60,  AUDIO_WAVE_SQUARE, false},
    [CYGM_ALARM_DATA_GAP]      = {"data_gap",      s_ascending, N(s_ascending), 0,               70,  AUDIO_WAVE_SQUARE, false},
};

static const audio_pattern_t s_cues[] = {
    [AUDIO_CUE_BOOT]        = {"boot",        s_boot,        N(s_boot),        0, 80, AUDIO_WAVE_SINE,   false},
    [AUDIO_CUE_SUCCESS]     = {"success",     s_success,     N(s_success),     0, 85, AUDIO_WAVE_SINE,   false},
    [AUDIO_CUE_LOW_BATTERY] = {"low_battery", s_low_battery, N(s_low_battery), 0, 90, AUDIO_WAVE_SQUARE, false},
    [AUDIO_CUE_SHUTDOWN]    = {"shutdown",    s_shutdown,    N(s_shutdown),    0, 95, AUDIO_WAVE_SQUARE, false},
};

/* ---- The engine's tone set: hardware/buzzer.c play_alarm_tone(), one repetition each ------- */

static const audio_step_t s_beep1[] = {{BEEP_HZ, 200}};
static const audio_step_t s_beep2[] = {{BEEP_HZ, 200}, {0, 100}, {BEEP_HZ, 200}};
static const audio_step_t s_twinkle[] = {
    {523, 300}, {523, 300}, {784, 300}, {784, 300}, {880, 300}, {880, 300}, {784, 600},
};
static const audio_step_t s_fur_elise[] = {
    {659, 200}, {622, 200}, {659, 200}, {622, 200}, {659, 200}, {494, 200}, {587, 200}, {523, 200}, {440, 400},
};
static const audio_step_t s_dixie_horn[] = {
    {554, 300}, {494, 300}, {440, 180}, {440, 180}, {440, 300}, {494, 200},
    {554, 200}, {587, 180}, {659, 180}, {659, 180}, {659, 200}, {554, 500},
};
static const audio_step_t s_saints[] = {
    {523, 300}, {659, 300}, {698, 300}, {784, 600}, {523, 300}, {659, 300}, {698, 300}, {784, 600},
};
static const audio_step_t s_siren[] = {
    {2600, 150}, {2200, 150}, {2600, 150}, {2200, 150}, {2600, 150}, {2200, 150}, {2600, 150}, {2200, 150},
};
static const audio_step_t s_doorbell[] = {{988, 400}, {784, 600}};
static const audio_step_t s_big_ben[] = {
    {330, 500}, {0, 50}, {415, 500}, {0, 50}, {370, 500}, {0, 50}, {247, 750},
};
static const audio_step_t s_heartbeat[] = {
    {160, 100}, {0, 50}, {210, 80}, {0, 350},
    {160, 100}, {0, 50}, {210, 80}, {0, 350},
    {160, 100}, {0, 50}, {210, 80}, {0, 150},
};
static const audio_step_t s_marimba[] = {
    {784, 80}, {0, 20}, {659, 80}, {0, 20}, {523, 80}, {0, 20},
    {659, 80}, {0, 20}, {784, 80}, {0, 20}, {1047, 220},
};
static const audio_step_t s_harp[] = {
    {523, 70}, {659, 70}, {784, 70}, {1047, 70}, {1319, 70}, {1568, 70}, {2093, 300},
};
static const audio_step_t s_sonar[] = {
    {1568, 70}, {1319, 50}, {0, 700},
    {1568, 70}, {1319, 50}, {0, 700},
    {1568, 70}, {1319, 50}, {0, 200},
};
static const audio_step_t s_cuckoo[] = {
    {784, 220}, {659, 300}, {0, 250},
    {784, 220}, {659, 300}, {0, 250},
    {784, 220}, {659, 380},
};
static const audio_step_t s_trill[] = {
    {880, 60}, {1047, 60}, {880, 60}, {1047, 60}, {880, 60}, {1047, 60},
    {880, 60}, {1047, 60}, {880, 60}, {1047, 60}, {880, 60}, {1047, 60}, {880, 300},
};
static const audio_step_t s_sos[] = {
    {900, 100}, {0, 100}, {900, 100}, {0, 100}, {900, 100}, {0, 250},
    {900, 300}, {0, 100}, {900, 300}, {0, 100}, {900, 300}, {0, 250},
    {900, 100}, {0, 100}, {900, 100}, {0, 100}, {900, 100},
};
static const audio_step_t s_train[] = {
    {233, 40}, {175, 40}, {233, 40}, {175, 40}, {233, 40}, {175, 40},
    {233, 40}, {175, 40}, {233, 40}, {175, 40}, {233, 40}, {175, 40},
    {0, 200},
    {233, 40}, {175, 40}, {233, 40}, {175, 40}, {233, 40}, {175, 40},
    {233, 40}, {175, 40}, {233, 40}, {175, 40}, {233, 40}, {175, 40},
    {233, 40}, {175, 40}, {233, 40}, {175, 40},
};
static const audio_step_t s_pager[] = {
    {2400, 80}, {0, 60}, {2800, 80}, {0, 300},
    {2400, 80}, {0, 60}, {2800, 80}, {0, 300},
    {2400, 80}, {0, 60}, {2800, 80}, {0, 300},
    {2400, 80}, {0, 60}, {2800, 80}, {0, 150},
};
#define SWEEP_RUN {1100, 50}, {1300, 50}, {1550, 50}, {1850, 50}, {2200, 50}, {2600, 50}, \
                  {2800, 50}, {2600, 50}, {2200, 50}, {1850, 50}, {1550, 50}, {1300, 50}
static const audio_step_t s_sweep[] = {SWEEP_RUN, SWEEP_RUN, SWEEP_RUN};
#define KLAXON_HONK {2800, 40}, {2100, 40}, {2800, 40}, {2100, 40}, {2800, 40}, {2100, 40}, \
                    {2800, 40}, {2100, 40}, {2800, 40}, {2100, 40}, {2800, 40}, {2100, 40}, {0, 180}
static const audio_step_t s_klaxon[] = {KLAXON_HONK, KLAXON_HONK, KLAXON_HONK};
#define PULSE {2600, 60}, {0, 60}
static const audio_step_t s_rapid_pulse[] = {PULSE, PULSE, PULSE, PULSE, PULSE, PULSE,
                                            PULSE, PULSE, PULSE, PULSE, PULSE, PULSE};
static const audio_step_t s_church_bell[] = {
    {330, 40}, {247, 40}, {330, 40}, {247, 40},
    {247, 200}, {0, 60}, {247, 120}, {0, 100}, {247, 60}, {0, 300},
    {330, 40}, {247, 40}, {330, 40}, {247, 40},
    {247, 200}, {0, 60}, {247, 120}, {0, 100}, {247, 60}, {0, 300},
    {330, 40}, {247, 40}, {330, 40}, {247, 40},
    {247, 240}, {0, 60}, {247, 140}, {0, 100}, {247, 80},
};
static const audio_step_t s_xylophone[] = {
    {1047, 90}, {0, 30}, {1175, 90}, {0, 30}, {1319, 90}, {0, 30},
    {1568, 90}, {0, 30}, {2093, 260}, {0, 180},
    {1047, 90}, {0, 30}, {1175, 90}, {0, 30}, {1319, 90}, {0, 30},
    {1568, 90}, {0, 30}, {2093, 320},
};
static const audio_step_t s_alert_triple[] = {
    {2500, 70}, {0, 50}, {2500, 70}, {0, 50}, {2500, 70}, {0, 50}, {2700, 90}, {0, 250},
    {2500, 70}, {0, 50}, {2500, 70}, {0, 50}, {2500, 70}, {0, 50}, {2700, 90}, {0, 250},
    {2500, 70}, {0, 50}, {2500, 70}, {0, 50}, {2500, 70}, {0, 50}, {2700, 200},
};

#define TONE(name, steps) {name, steps, N(steps), 0, 0, AUDIO_WAVE_SQUARE, false}
static const audio_pattern_t s_tones[ALARM_TONE_COUNT] = {
    [ALARM_TONE_BEEP_1]       = TONE("beep_1", s_beep1),
    [ALARM_TONE_BEEP_2]       = TONE("beep_2", s_beep2),
    [ALARM_TONE_BEEP_3]       = TONE("beep_3", s_beep3),
    [ALARM_TONE_CHIME]        = TONE("chime", s_chime),
    [ALARM_TONE_TWINKLE]      = TONE("twinkle", s_twinkle),
    [ALARM_TONE_FUR_ELISE]    = TONE("fur_elise", s_fur_elise),
    [ALARM_TONE_DIXIE_HORN]   = TONE("dixie_horn", s_dixie_horn),
    [ALARM_TONE_SAINTS]       = TONE("saints", s_saints),
    [ALARM_TONE_SIREN]        = TONE("siren", s_siren),
    [ALARM_TONE_ASCENDING]    = TONE("ascending", s_ascending),
    [ALARM_TONE_DOORBELL]     = TONE("doorbell", s_doorbell),
    [ALARM_TONE_BIG_BEN]      = TONE("big_ben", s_big_ben),
    [ALARM_TONE_HEARTBEAT]    = TONE("heartbeat", s_heartbeat),
    [ALARM_TONE_MARIMBA]      = TONE("marimba", s_marimba),
    [ALARM_TONE_HARP]         = TONE("harp", s_harp),
    [ALARM_TONE_SONAR]        = TONE("sonar", s_sonar),
    [ALARM_TONE_CUCKOO]       = TONE("cuckoo", s_cuckoo),
    [ALARM_TONE_TRILL]        = TONE("trill", s_trill),
    [ALARM_TONE_SOS]          = TONE("sos", s_sos),
    [ALARM_TONE_TRAIN]        = TONE("train", s_train),
    [ALARM_TONE_PAGER]        = TONE("pager", s_pager),
    [ALARM_TONE_SWEEP]        = TONE("sweep", s_sweep),
    [ALARM_TONE_KLAXON]       = TONE("klaxon", s_klaxon),
    [ALARM_TONE_RAPID_PULSE]  = TONE("rapid_pulse", s_rapid_pulse),
    [ALARM_TONE_RANDOM]       = {"random", NULL, 0, 0, 0, AUDIO_WAVE_SQUARE, false},
    [ALARM_TONE_CHURCH_BELL]  = TONE("church_bell", s_church_bell),
    [ALARM_TONE_XYLOPHONE]    = TONE("xylophone", s_xylophone),
    [ALARM_TONE_ALERT_TRIPLE] = TONE("alert_triple", s_alert_triple),
};

static uint32_t xorshift32(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *s = x;
}

/* The old randomised burst, same ranges: 6-10 steps of 1500-3000 Hz for 60-180 ms, about one in
 * three followed by 40-80 ms of silence. */
static const audio_pattern_t *random_tone(uint32_t seed, audio_random_t *scratch)
{
    uint32_t s = seed ? seed : 0x9E3779B9u;
    const unsigned steps = 6 + xorshift32(&s) % 5;
    uint8_t n = 0;
    for (unsigned i = 0; i < steps; i++) {
        const uint32_t r = xorshift32(&s);
        scratch->steps[n++] = (audio_step_t){ (uint16_t)(1500 + r % 1501), (uint16_t)(60 + ((r >> 11) % 13) * 10) };
        if (((r >> 24) % 3) == 0) {
            scratch->steps[n++] = (audio_step_t){ 0, (uint16_t)(40 + ((r >> 26) % 5) * 10) };
        }
    }
    scratch->pat = (audio_pattern_t){ "random", scratch->steps, n, 0, 0, AUDIO_WAVE_SQUARE, false };
    return &scratch->pat;
}

const audio_pattern_t *audio_tone_pattern(uint8_t tone, uint32_t seed, audio_random_t *scratch)
{
    if (tone == ALARM_TONE_RANDOM) {
        return random_tone(seed, scratch);
    }
    /* A corrupt index must not make an alarm quieter or silent: the most insistent short tone. */
    if (tone >= ALARM_TONE_COUNT) {
        return &s_tones[ALARM_TONE_BEEP_3];
    }
    return &s_tones[tone];
}

const audio_pattern_t *audio_alarm_pattern(cygm_alarm_kind_t kind)
{
    if ((int)kind <= (int)CYGM_ALARM_NONE || (int)kind > (int)CYGM_ALARM_DATA_GAP) {
        return NULL;
    }
    return &s_alarms[kind];
}

const audio_pattern_t *audio_cue_pattern(audio_cue_t cue)
{
    if ((int)cue < (int)AUDIO_CUE_BOOT || (int)cue >= (int)AUDIO_CUE_COUNT) {
        return NULL;
    }
    return &s_cues[cue];
}

uint32_t audio_pattern_sound_ms(const audio_pattern_t *p)
{
    uint32_t ms = 0;
    for (uint8_t i = 0; p && i < p->n_steps; i++) {
        if (p->steps[i].ms != AUDIO_HOLD_MS) {
            ms += p->steps[i].ms;
        }
    }
    return ms;
}

/* Moves to the first step at or after idx that has a length, handling the silent tail, the
 * restart and the end of a play-once pattern. */
static void settle(audio_runner_t *r)
{
    const audio_pattern_t *p = r->p;
    const uint32_t period = (uint32_t)p->period_ms * AUDIO_FRAMES_PER_MS;
    for (int restarts = 0; restarts < 2;) {
        if (r->idx < p->n_steps) {
            const uint16_t ms = p->steps[r->idx].ms;
            if (ms == AUDIO_HOLD_MS) {
                r->left = UINT32_MAX;
                return;
            }
            r->left = (uint32_t)ms * AUDIO_FRAMES_PER_MS;
            if (r->left) {
                return;
            }
            r->idx++;
            continue;
        }
        if (r->idx == p->n_steps && period > r->elapsed) {
            r->left = period - r->elapsed;
            return;
        }
        if (period == 0) {
            break;
        }
        r->idx = 0;
        r->elapsed = 0;
        restarts++;
    }
    /* Play-once finished, or a pattern with no sound and no period. */
    r->done = true;
    r->left = UINT32_MAX;
}

void audio_runner_start(audio_runner_t *r, const audio_pattern_t *p)
{
    *r = (audio_runner_t){ .p = p, .left = UINT32_MAX };
    if (p) {
        settle(r);
    }
}

uint16_t audio_runner_hz(const audio_runner_t *r)
{
    if (!r->p || r->done || r->idx >= r->p->n_steps) {
        return 0;
    }
    return r->p->steps[r->idx].hz;
}

uint32_t audio_runner_to_event(const audio_runner_t *r)
{
    return (!r->p || r->done) ? UINT32_MAX : r->left;
}

bool audio_runner_advance(audio_runner_t *r, uint32_t n)
{
    if (!r->p || r->done || r->left == UINT32_MAX) {
        return false;
    }
    if (n > r->left) {
        n = r->left;
    }
    r->left -= n;
    r->elapsed += n;
    if (r->left) {
        return false;
    }
    const uint16_t hz_before = audio_runner_hz(r);
    r->idx++;
    settle(r);
    return audio_runner_hz(r) != hz_before || r->done;
}
