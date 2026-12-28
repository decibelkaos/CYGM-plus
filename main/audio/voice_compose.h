/*
 * Spoken weather: the clip ids for one report. Pure C (host-tested in tests/audio).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_weather.h"
#include "voice_vocab.h"

#define VOICE_ENUM(e, name, text) VOICE_##e,
enum { VOICE_VOCAB(VOICE_ENUM) VOICE_CLIP_COUNT };
#undef VOICE_ENUM

/* Pauses are ids too, above every clip id. */
#define VOICE_PAUSE_SHORT    0xF0   /* a comma */
#define VOICE_PAUSE_LONG     0xF1   /* a dash between the report's three parts */
#define VOICE_PAUSE_SHORT_MS 200
#define VOICE_PAUSE_LONG_MS  350

_Static_assert(VOICE_CLIP_COUNT < VOICE_PAUSE_SHORT, "clip ids must stay below the pause ids");

/* Longest sequence voice_compose() can produce (33 ids), with room to spare. */
#define VOICE_SEQ_MAX        40

/* Temperatures outside this range, after the unit conversion, are not spoken. */
#define VOICE_TEMP_MIN       (-99)
#define VOICE_TEMP_MAX       199

/* From this local hour on, the forecast is tonight's low and tomorrow's high. */
#define VOICE_EVENING_HOUR   17

/* Everything one report is made from. */
typedef struct {
    bool           time_valid;   /* the clock is set; false leaves out the time and the date */
    int64_t        local_s;      /* local wall time, seconds since 1970-01-01 00:00 (UTC epoch + offset) */
    bool           hour24;       /* display.clock_24h */
    cygm_weather_t w;            /* Fahrenheit; w.celsius is the unit to speak */
} voice_report_t;

/* The calendar fields of a local time. */
typedef struct {
    int year;
    int month;     /* 1-12 */
    int mday;      /* 1-31 */
    int wday;      /* 0 Sunday - 6 Saturday */
    int hour;      /* 0-23 */
    int minute;
} voice_civil_t;

void voice_civil(int64_t local_s, voice_civil_t *out);

/* The owner's sentence, "The time is currently [time] on [day of week] [day] [month] - the weather
 * is currently [weather] [conditions] - [forecast]", as
 *   the_time_is_currently seven forty two p_m on saturday pause the seventh of november pause_long
 *   the_weather_is_currently fifty eight degrees pause clear pause_long
 *   tonights_low fifty two pause tomorrows_high sixty nine
 * (pause_long for each " - ", pause for each comma). A part whose data is missing is left out,
 * with its pause:
 *   time and date  only when time_valid. 12 h: "seven forty two p_m", "seven oh five a_m", "seven
 *                  oclock p_m", midnight "twelve oclock a_m". 24 h: "nineteen forty two",
 *                  "nineteen hundred", "oh seven oh five", midnight "zero hundred".
 *   weather        w.valid and the temperature in range; otherwise the "weather is not available"
 *                  clip in its place and no forecast. An unknown condition drops "pause <condition>".
 *   forecast       before VOICE_EVENING_HOUR, or with no time: "todays_high H pause low L" (today's).
 *                  From it: "tonights_low L pause tomorrows_high H" from tomorrow's low and high,
 *                  left out when w.tmrw_valid is false. Left out when a value is out of range.
 * Temperatures in Celsius when w.celsius, by wx_f_to_c(). Returns the number of ids written, or 0
 * if they would not fit in max. NULL gives "not_available". */
size_t voice_compose(const voice_report_t *r, uint8_t *ids, size_t max);

/* The words for n, VOICE_TEMP_MIN..VOICE_TEMP_MAX; returns the count (at most 4), 0 if out of range. */
size_t voice_number(int n, uint8_t *ids);

const char *voice_clip_name(uint8_t id);          /* "pause", "pause_long", or "?" */
int         voice_clip_from_name(const char *name); /* -1 if unknown; accepts the pause names */
