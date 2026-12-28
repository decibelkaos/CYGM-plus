#include "voice_compose.h"

#include <string.h>

#include "wx_codes.h"

#define VOICE_NAME(e, name, text) name,
static const char *const s_names[VOICE_CLIP_COUNT] = { VOICE_VOCAB(VOICE_NAME) };
#undef VOICE_NAME

_Static_assert(VOICE_SATURDAY - VOICE_SUNDAY == 6 && VOICE_DECEMBER - VOICE_JANUARY == 11 &&
                   VOICE_THIRTY_FIRST - VOICE_FIRST == 30 && VOICE_NINETEEN - VOICE_ZERO == 19 &&
                   VOICE_NINETY - VOICE_TWENTY == 7 && VOICE_FREEZING_RAIN - VOICE_CLEAR == WX_FREEZING_RAIN,
               "the composer indexes these runs of voice_vocab.h");

size_t voice_number(int n, uint8_t *ids)
{
    if (n < VOICE_TEMP_MIN || n > VOICE_TEMP_MAX) {
        return 0;
    }
    size_t k = 0;
    if (n < 0) {
        ids[k++] = VOICE_MINUS;
        n = -n;
    }
    if (n >= 100) {
        ids[k++] = VOICE_ONE;
        ids[k++] = VOICE_HUNDRED;
        n -= 100;
        if (n == 0) {
            return k;
        }
    }
    if (n < 20) {
        ids[k++] = (uint8_t)(VOICE_ZERO + n);
    } else {
        ids[k++] = (uint8_t)(VOICE_TWENTY + (n / 10 - 2));
        if (n % 10) {
            ids[k++] = (uint8_t)(VOICE_ZERO + n % 10);
        }
    }
    return k;
}

/* Days since 1970-01-01 to a proleptic Gregorian date (the inverse of tz_days_from_civil()). */
void voice_civil(int64_t local_s, voice_civil_t *out)
{
    int64_t days = local_s / 86400, sec = local_s % 86400;
    if (sec < 0) {
        sec += 86400;
        days--;
    }
    out->hour = (int)(sec / 3600);
    out->minute = (int)(sec % 3600 / 60);
    out->wday = (int)((days % 7 + 11) % 7);   /* 1970-01-01 was a Thursday */
    const int64_t z = days + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    out->mday = (int)(doy - (153 * mp + 2) / 5 + 1);
    out->month = (int)(mp < 10 ? mp + 3 : mp - 9);
    out->year = (int)(yoe + era * 400 + (out->month <= 2));
}

static bool in_range(int t)
{
    return t >= VOICE_TEMP_MIN && t <= VOICE_TEMP_MAX;
}

static int spoken_unit(const cygm_weather_t *w, int temp_f)
{
    return w->celsius ? wx_f_to_c(temp_f) : temp_f;
}

/* 1-59 minutes past the hour: "oh five", "ten", "forty two". */
static size_t minute_words(int m, uint8_t *seq)
{
    if (m < 10) {
        seq[0] = VOICE_OH;
        seq[1] = (uint8_t)(VOICE_ZERO + m);
        return 2;
    }
    return voice_number(m, seq);
}

static size_t clock_words(const voice_civil_t *c, bool hour24, uint8_t *seq)
{
    size_t k = 0;
    if (hour24) {
        if (c->hour == 0) {
            seq[k++] = VOICE_ZERO;
        } else if (c->hour < 10) {
            seq[k++] = VOICE_OH;
            seq[k++] = (uint8_t)(VOICE_ZERO + c->hour);
        } else {
            k += voice_number(c->hour, seq + k);
        }
        if (c->minute == 0) {
            seq[k++] = VOICE_HUNDRED;
        } else {
            k += minute_words(c->minute, seq + k);
        }
    } else {
        const int h = c->hour % 12;
        k += voice_number(h ? h : 12, seq + k);
        if (c->minute == 0) {
            seq[k++] = VOICE_OCLOCK;
        } else {
            k += minute_words(c->minute, seq + k);
        }
        seq[k++] = c->hour < 12 ? VOICE_A_M : VOICE_P_M;
    }
    return k;
}

/* " - today's high H, low L" or, in the evening, " - tonight's low L, tomorrow's high H"; nothing
 * when the values are missing or out of range. */
static size_t forecast_words(const cygm_weather_t *w, bool evening, uint8_t *seq)
{
    if (evening && !w->tmrw_valid) {
        return 0;
    }
    const int first = spoken_unit(w, evening ? w->tmrw_low_f : w->high_f);
    const int second = spoken_unit(w, evening ? w->tmrw_high_f : w->low_f);
    if (!in_range(first) || !in_range(second)) {
        return 0;
    }
    size_t k = 0;
    seq[k++] = VOICE_PAUSE_LONG;
    seq[k++] = evening ? VOICE_TONIGHTS_LOW : VOICE_TODAYS_HIGH;
    k += voice_number(first, seq + k);
    seq[k++] = VOICE_PAUSE_SHORT;
    seq[k++] = evening ? VOICE_TOMORROWS_HIGH : VOICE_LOW;
    k += voice_number(second, seq + k);
    return k;
}

size_t voice_compose(const voice_report_t *r, uint8_t *ids, size_t max)
{
    uint8_t seq[VOICE_SEQ_MAX];
    size_t k = 0;
    voice_civil_t c = {0};
    const bool timed = r != NULL && r->time_valid;
    if (timed) {
        voice_civil(r->local_s, &c);
        seq[k++] = VOICE_THE_TIME_IS_CURRENTLY;
        k += clock_words(&c, r->hour24, seq + k);
        seq[k++] = VOICE_ON;
        seq[k++] = (uint8_t)(VOICE_SUNDAY + c.wday);
        seq[k++] = VOICE_PAUSE_SHORT;
        seq[k++] = VOICE_THE;
        seq[k++] = (uint8_t)(VOICE_FIRST + c.mday - 1);
        seq[k++] = VOICE_OF;
        seq[k++] = (uint8_t)(VOICE_JANUARY + c.month - 1);
        seq[k++] = VOICE_PAUSE_LONG;
    }
    const cygm_weather_t *w = r != NULL ? &r->w : NULL;
    const int t = w != NULL ? spoken_unit(w, w->temp_f) : 0;
    if (w == NULL || !w->valid || !in_range(t)) {
        seq[k++] = VOICE_NOT_AVAILABLE;
    } else {
        seq[k++] = VOICE_THE_WEATHER_IS_CURRENTLY;
        k += voice_number(t, seq + k);
        seq[k++] = (t == 1 || t == -1) ? VOICE_DEGREE : VOICE_DEGREES;
        if (w->condition >= WX_CLEAR && w->condition <= WX_FREEZING_RAIN) {
            seq[k++] = VOICE_PAUSE_SHORT;
            seq[k++] = (uint8_t)(VOICE_CLEAR + w->condition);
        }
        k += forecast_words(w, timed && c.hour >= VOICE_EVENING_HOUR, seq + k);
    }
    if (k > max) {
        return 0;
    }
    memcpy(ids, seq, k);
    return k;
}

const char *voice_clip_name(uint8_t id)
{
    if (id < VOICE_CLIP_COUNT) {
        return s_names[id];
    }
    if (id == VOICE_PAUSE_SHORT) {
        return "pause";
    }
    if (id == VOICE_PAUSE_LONG) {
        return "pause_long";
    }
    return "?";
}

int voice_clip_from_name(const char *name)
{
    for (int i = 0; i < VOICE_CLIP_COUNT; i++) {
        if (!strcmp(name, s_names[i])) {
            return i;
        }
    }
    if (!strcmp(name, "pause")) {
        return VOICE_PAUSE_SHORT;
    }
    if (!strcmp(name, "pause_long")) {
        return VOICE_PAUSE_LONG;
    }
    return -1;
}
