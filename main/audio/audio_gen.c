#include "audio_gen.h"

#include <math.h>

#include "audio_sine.h"

#define AMP_SHIFT   8
#define SINE_BITS   10

uint16_t audio_volume_to_amp(uint8_t pct)
{
    if (pct == 0) {
        return 0;
    }
    if (pct > 100) {
        pct = 100;
    }
    const float x = (float)pct / 100.0f;
    return (uint16_t)((float)AUDIO_FULL_SCALE * x * sqrtf(x) + 0.5f);
}

uint8_t audio_volume_scale(uint8_t pct, uint8_t master_pct)
{
    if (pct > 100) {
        pct = 100;
    }
    if (master_pct > 100) {
        master_pct = 100;
    }
    return (uint8_t)(((unsigned)pct * master_pct + 50) / 100);
}

static uint32_t hz_to_inc(uint32_t hz)
{
    if (hz > AUDIO_MAX_HZ) {
        hz = AUDIO_MAX_HZ;
    }
    return (uint32_t)(((uint64_t)hz << 32) / AUDIO_RATE_HZ);
}

static void retarget(audio_gen_t *g, int32_t target)
{
    g->target = target;
    int32_t d = target - g->amp;
    if (d < 0) {
        d = -d;
    }
    g->step = (d + AUDIO_FADE_FRAMES - 1) / AUDIO_FADE_FRAMES;
    if (g->step == 0) {
        g->step = 1;
    }
}

void audio_gen_init(audio_gen_t *g)
{
    *g = (audio_gen_t){ .step = 1 };
}

void audio_gen_set(audio_gen_t *g, uint32_t hz, uint16_t amp, audio_wave_t wave)
{
    if (amp > AUDIO_FULL_SCALE) {
        amp = AUDIO_FULL_SCALE;
    }
    if (wave != AUDIO_WAVE_SINE) {
        wave = AUDIO_WAVE_SQUARE;
    }
    const int32_t target = (hz == 0) ? 0 : ((int32_t)amp << AMP_SHIFT);
    g->pending = false;
    if (target == 0) {
        retarget(g, 0);
        return;
    }
    if (g->amp > 0 && (uint8_t)wave != g->wave) {
        g->pending = true;
        g->next_inc = hz_to_inc(hz);
        g->next_target = target;
        g->next_wave = (uint8_t)wave;
        retarget(g, 0);
        return;
    }
    if (g->amp == 0) {
        g->phase = 0;
    }
    g->inc = hz_to_inc(hz);
    g->wave = (uint8_t)wave;
    retarget(g, target);
}

void audio_gen_fill(audio_gen_t *g, int16_t *out, uint32_t frames)
{
    for (uint32_t i = 0; i < frames; i++) {
        if (g->amp != g->target) {
            if (g->amp < g->target) {
                g->amp += g->step;
                if (g->amp > g->target) {
                    g->amp = g->target;
                }
            } else {
                g->amp -= g->step;
                if (g->amp < g->target) {
                    g->amp = g->target;
                }
            }
            if (g->amp == 0 && g->pending) {
                g->pending = false;
                g->phase = 0;
                g->inc = g->next_inc;
                g->wave = g->next_wave;
                retarget(g, g->next_target);
            }
        }
        int16_t s = 0;
        if (g->amp != 0) {
            const int32_t w = (g->wave == AUDIO_WAVE_SINE)
                                  ? s_sine[g->phase >> (32 - SINE_BITS)]
                                  : ((g->phase & 0x80000000u) ? -AUDIO_FULL_SCALE : AUDIO_FULL_SCALE);
            /* |w| and amp are both at most 32767, so the product fits in int32. Division truncates
             * toward zero, which keeps positive and negative half-cycles the same size. */
            s = (int16_t)((w * (g->amp >> AMP_SHIFT)) / 32768);
            g->phase += g->inc;
        }
        out[2 * i] = s;
        out[2 * i + 1] = s;
    }
}

bool audio_gen_silent(const audio_gen_t *g)
{
    return g->amp == 0 && g->target == 0 && !g->pending;
}
