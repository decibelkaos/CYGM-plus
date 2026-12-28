#include "audio_player.h"

#include <stddef.h>

static audio_src_t select_src(const audio_player_t *p)
{
    if (p->alarm) {
        return AUDIO_SRC_ALARM;
    }
    if (p->manual) {
        return AUDIO_SRC_MANUAL;
    }
    if (p->speaking && !p->v_cancel) {
        return AUDIO_SRC_VOICE;
    }
    if (p->cue) {
        return AUDIO_SRC_CUE;
    }
    return AUDIO_SRC_NONE;
}

/* Moves to the next segment that has samples; speech ends when there is none. */
static void next_segment(audio_player_t *p)
{
    p->v_pos = 0;
    p->v_phase = 0;
    do {
        p->v_seg++;
    } while (p->v_seg < p->speech.count && p->speech.seg[p->v_seg].samples == 0);
    if (p->v_seg >= p->speech.count) {
        p->speaking = false;
    }
}

static void begin_speech_fade(audio_player_t *p)
{
    p->v_cancel = true;
    p->v_step = p->v_gain / AUDIO_FADE_FRAMES + 1;
}

/* Adds the speech to a block the tone generator has already written. */
static void voice_mix(audio_player_t *p, int16_t *out, uint32_t frames)
{
    const uint32_t fade_full = AUDIO_VOICE_FADE_MS * AUDIO_FRAMES_PER_MS;
    for (uint32_t i = 0; i < frames && p->speaking; i++) {
        const audio_seg_t *sg = &p->speech.seg[p->v_seg];
        int32_t v = 0;
        if (sg->pcm) {
            const int32_t a = sg->pcm[p->v_pos];
            const int32_t b = (p->v_pos + 1 < sg->samples) ? sg->pcm[p->v_pos + 1] : a;
            const int32_t s = a + ((b - a) * p->v_phase) / AUDIO_VOICE_UPSAMPLE;
            const uint32_t len = sg->samples * AUDIO_VOICE_UPSAMPLE, at = p->v_pos * AUDIO_VOICE_UPSAMPLE + p->v_phase;
            uint32_t fade = fade_full;
            if (len < 2 * fade) {
                fade = len / 2 ? len / 2 : 1;
            }
            const uint32_t edge = at < len - 1 - at ? at : len - 1 - at;
            const int32_t env = edge >= fade ? 32767 : (int32_t)(edge * 32767u / fade);
            /* The gain goes above 1.0 (Q15 > 32768), so the product needs 64 bits. */
            v = (int32_t)(((int64_t)((s * env) >> 15) * p->v_gain) >> 15);
            v = v > AUDIO_VOICE_PEAK_TARGET ? AUDIO_VOICE_PEAK_TARGET
                                            : (v < -AUDIO_VOICE_PEAK_TARGET ? -AUDIO_VOICE_PEAK_TARGET : v);
        }
        int32_t o = out[2 * i] + v;
        o = o > 32767 ? 32767 : (o < -32768 ? -32768 : o);
        out[2 * i] = (int16_t)o;
        out[2 * i + 1] = (int16_t)o;

        if (p->v_cancel) {
            p->v_gain -= p->v_step;
            if (p->v_gain <= 0) {
                p->v_gain = 0;
                p->speaking = false;
                break;
            }
        }
        if (++p->v_phase == AUDIO_VOICE_UPSAMPLE) {
            p->v_phase = 0;
            if (++p->v_pos >= sg->samples) {
                next_segment(p);
            }
        }
    }
}

static void apply_tone(audio_player_t *p)
{
    audio_gen_set(&p->gen, audio_runner_hz(&p->run), audio_volume_to_amp(p->cur_vol), p->cur_wave);
}

static void load(audio_player_t *p)
{
    p->playing = select_src(p);
    p->reload = false;
    const audio_pattern_t *pat = NULL;
    switch (p->playing) {
    case AUDIO_SRC_ALARM:
        pat = p->alarm;
        p->cur_vol = p->alarm_vol;
        p->cur_wave = pat->wave;
        break;
    case AUDIO_SRC_MANUAL:
        pat = p->manual;
        p->cur_vol = p->manual_vol;
        p->cur_wave = (p->manual_wave == AUDIO_WAVE_PATTERN) ? pat->wave : p->manual_wave;
        break;
    case AUDIO_SRC_CUE:
        pat = p->cue;
        p->cur_vol = p->cue_vol;
        p->cur_wave = pat->wave;
        break;
    default:
        break;
    }
    audio_runner_start(&p->run, pat);
    apply_tone(p);
}

void audio_player_init(audio_player_t *p)
{
    *p = (audio_player_t){ 0 };
    audio_gen_init(&p->gen);
    audio_runner_start(&p->run, NULL);
}

void audio_player_alarm(audio_player_t *p, const audio_pattern_t *pat, uint8_t vol)
{
    if (pat && pat == p->alarm) {
        if (vol != p->alarm_vol) {
            p->alarm_vol = vol;
            if (p->playing == AUDIO_SRC_ALARM) {
                p->cur_vol = vol;
                apply_tone(p);
            }
        }
        return;
    }
    p->alarm = pat;
    p->alarm_vol = vol;
    if (pat) {
        p->cue = NULL;
    }
    p->reload = true;
}

void audio_player_alarm_restart(audio_player_t *p, const audio_pattern_t *pat, uint8_t vol)
{
    p->alarm = pat;
    p->alarm_vol = vol;
    if (pat) {
        p->cue = NULL;
    }
    p->reload = true;
}

void audio_player_manual(audio_player_t *p, const audio_pattern_t *pat, uint8_t vol, audio_wave_t wave,
                         uint32_t frames)
{
    p->manual = pat;
    p->manual_vol = vol;
    p->manual_wave = wave;
    p->manual_left = frames ? frames : UINT32_MAX;
    p->preview = false;
    p->cue = NULL;
    p->reload = true;
}

void audio_player_preview(audio_player_t *p, const audio_pattern_t *pat, uint8_t vol)
{
    if (!pat) {
        audio_player_stop_preview(p);
        return;
    }
    if (p->alarm) {
        return;
    }
    audio_player_manual(p, pat, vol, AUDIO_WAVE_PATTERN, 0);
    p->preview = true;
}

void audio_player_stop_preview(audio_player_t *p)
{
    if (p->preview && p->manual) {
        p->manual = NULL;
        p->reload = true;
    }
    p->preview = false;
}

bool audio_player_previewing(const audio_player_t *p)
{
    return p->preview && p->manual;
}

void audio_player_tone(audio_player_t *p, uint32_t hz, uint8_t vol, audio_wave_t wave, uint32_t frames)
{
    if (hz == 0 || vol == 0) {
        audio_player_stop_manual(p);
        return;
    }
    if (hz > AUDIO_MAX_HZ) {
        hz = AUDIO_MAX_HZ;
    }
    p->tone_step = (audio_step_t){ .hz = (uint16_t)hz, .ms = AUDIO_HOLD_MS };
    p->tone_pat = (audio_pattern_t){
        .name = "tone", .steps = &p->tone_step, .n_steps = 1, .period_ms = 0, .volume = vol,
        .wave = (wave == AUDIO_WAVE_SINE) ? AUDIO_WAVE_SINE : AUDIO_WAVE_SQUARE,
    };
    audio_player_manual(p, &p->tone_pat, vol, AUDIO_WAVE_PATTERN, frames);
}

void audio_player_stop_manual(audio_player_t *p)
{
    if (p->manual || p->cue) {
        p->manual = NULL;
        p->cue = NULL;
        p->reload = true;
    }
    p->preview = false;
}

void audio_player_cue(audio_player_t *p, const audio_pattern_t *pat, uint8_t vol)
{
    if (!pat || p->alarm || p->manual || p->speaking) {
        return;
    }
    p->cue = pat;
    p->cue_vol = vol;
    p->reload = true;
}

/* 10^(-3k/20) in Q15 for k = 0..9 steps of 10 percent below 100 (host-checked against the dB). */
static const uint16_t VOICE_STEP_Q15[10] = {32768, 23198, 16423, 11627, 8231, 5827, 4125, 2920, 2068, 1464};
_Static_assert(AUDIO_VOICE_STEP_DB == 3, "VOICE_STEP_Q15 is tabulated for 3 dB per step");

int32_t audio_voice_gain_q15(uint8_t volume, int32_t bank_peak)
{
    int step = (volume + 5) / 10;   /* nearest 10 percent */
    step = step < AUDIO_VOICE_VOLUME_MIN / 10 ? AUDIO_VOICE_VOLUME_MIN / 10
           : step > AUDIO_VOICE_VOLUME_MAX / 10 ? AUDIO_VOICE_VOLUME_MAX / 10 : step;
    if (bank_peak <= 0) {
        bank_peak = AUDIO_VOICE_NOMINAL_PEAK;
    }
    const int64_t g = (int64_t)VOICE_STEP_Q15[10 - step] * AUDIO_VOICE_PEAK_TARGET / bank_peak;
    return g > AUDIO_VOICE_GAIN_MAX ? AUDIO_VOICE_GAIN_MAX : (int32_t)g;
}

uint8_t audio_voice_volume_pick(bool read_ok, int32_t value, uint8_t last_good)
{
    if (!read_ok) {
        return last_good;
    }
    return (uint8_t)(value < AUDIO_VOICE_VOLUME_MIN ? AUDIO_VOICE_VOLUME_MIN
                     : value > AUDIO_VOICE_VOLUME_MAX ? AUDIO_VOICE_VOLUME_MAX : value);
}

bool audio_player_speak(audio_player_t *p, const audio_speech_t *s)
{
    if (!s || s->count == 0 || p->alarm || p->manual || p->speaking) {
        return false;
    }
    p->speech = *s;
    if (p->speech.count > AUDIO_SPEECH_MAX) {
        p->speech.count = AUDIO_SPEECH_MAX;
    }
    p->speaking = true;
    p->v_cancel = false;
    p->v_gain = audio_voice_gain_q15(s->volume, s->bank_peak);
    p->cue = NULL;
    p->reload = true;
    p->v_seg = 0;
    p->v_pos = 0;
    p->v_phase = 0;
    if (p->speech.seg[0].samples == 0) {
        p->v_seg = 0;
        next_segment(p);   /* a segment of zero samples is never read */
    }
    return p->speaking;
}

void audio_player_stop_speech(audio_player_t *p)
{
    if (p->speaking && !p->v_cancel) {
        begin_speech_fade(p);
        p->reload = true;
    }
}

bool audio_player_speaking(const audio_player_t *p)
{
    return p->speaking;
}

void audio_player_render(audio_player_t *p, int16_t *out, uint32_t frames)
{
    int16_t *const block = out;
    const uint32_t block_frames = frames;
    if (p->preview && p->alarm) {
        audio_player_stop_preview(p);
    }
    if (p->speaking && !p->v_cancel && (p->alarm || p->manual)) {
        begin_speech_fade(p);
    }
    if (p->reload || select_src(p) != p->playing) {
        load(p);
    }
    while (frames) {
        uint32_t n = frames;
        const uint32_t ev = audio_runner_to_event(&p->run);
        if (ev < n) {
            n = ev;
        }
        const bool timed = p->playing == AUDIO_SRC_MANUAL && p->manual_left != UINT32_MAX;
        if (timed && p->manual_left < n) {
            n = p->manual_left;
        }
        audio_gen_fill(&p->gen, out, n);
        out += 2 * n;
        frames -= n;

        const bool changed = audio_runner_advance(&p->run, n);
        if (timed) {
            p->manual_left -= n;
            if (p->manual_left == 0) {
                p->manual = NULL;
            }
        }
        if (p->run.done) {
            if (p->playing == AUDIO_SRC_MANUAL) {
                p->manual = NULL;
            } else if (p->playing == AUDIO_SRC_CUE) {
                p->cue = NULL;
            }
        }
        if (select_src(p) != p->playing) {
            load(p);
        } else if (changed) {
            apply_tone(p);
        }
    }
    if (p->speaking) {
        voice_mix(p, block, block_frames);
        if (!p->speaking && select_src(p) != p->playing) {
            p->reload = true;
        }
    }
}

audio_src_t audio_player_source(const audio_player_t *p)
{
    return p->playing;
}

bool audio_player_idle(const audio_player_t *p)
{
    return select_src(p) == AUDIO_SRC_NONE && !p->speaking && audio_gen_silent(&p->gen);
}
