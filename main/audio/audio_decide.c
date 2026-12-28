#include "audio_decide.h"

#include "audio_gen.h"
#include "audio_patterns.h"

uint8_t audio_alarm_volume(cygm_alarm_kind_t kind, int64_t sounding_ms, uint8_t master_pct)
{
    const audio_pattern_t *p = audio_alarm_pattern(kind);
    if (!p) {
        return 0;
    }
    if (p->fixed_volume) {
        return p->volume;
    }
    int v = p->volume;
    if (sounding_ms > 0) {
        v += AUDIO_ESCALATE_STEP_PCT * (int)(sounding_ms / AUDIO_ESCALATE_STEP_MS);
    }
    if (v > AUDIO_ESCALATE_MAX_PCT) {
        v = AUDIO_ESCALATE_MAX_PCT;
    }
    return audio_volume_scale((uint8_t)v, master_pct);
}

void audio_decider_init(audio_decider_t *d, int64_t now_ms)
{
    *d = (audio_decider_t){ .out = { .kind = CYGM_ALARM_NONE }, .last_good_ms = now_ms, .since_ms = now_ms };
}

audio_decision_t audio_decide(audio_decider_t *d, const cygm_snapshot_t *snap, int64_t now_ms,
                              uint8_t master_pct)
{
    cygm_alarm_kind_t kind;
    bool blind = false;
    if (snap) {
        d->last_good_ms = now_ms;
        if (snap->alarm_active && !snap->alarm_snoozed) {
            kind = audio_alarm_pattern(snap->alarm_kind) ? snap->alarm_kind : CYGM_ALARM_URGENT_LOW;
        } else {
            kind = CYGM_ALARM_NONE;
        }
    } else if (now_ms - d->last_good_ms <= AUDIO_BLIND_AFTER_MS) {
        kind = d->out.kind;
    } else {
        blind = true;
        kind = (d->out.kind != CYGM_ALARM_NONE) ? d->out.kind : CYGM_ALARM_DATA_GAP;
    }
    if (kind != d->out.kind) {
        d->since_ms = now_ms;
    }
    d->out.kind = kind;
    d->out.volume = audio_alarm_volume(kind, now_ms - d->since_ms, master_pct);
    d->out.blind = blind;
    return d->out;
}
