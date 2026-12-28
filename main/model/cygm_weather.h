/*
 * Weather detail, the home-screen layout choice and the spoken-weather request.
 *
 * A second pull interface beside cygm_model.h, with the same rules: pure C data, no LVGL, no
 * callbacks, temperatures always in Fahrenheit (convert for display with wx_f_to_c from
 * core/wx_codes.h), requests only post and return.
 *
 * Today it is built from the snapshot's weather fields plus the shared WMO helpers. Fields the
 * data core does not supply yet (sunrise, sunset, updated) read as 0 and the UI must treat them as
 * optional. The location is the settings service's place name.
 */
#pragma once

#include <stdbool.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool   valid;          /* a forecast has been received */
    int    temp_f;
    int    high_f;
    int    low_f;
    int    wmo_code;       /* Open-Meteo WMO 4677 code */
    int    condition;      /* WX_* from core/wx_codes.h, derived from wmo_code */
    bool   celsius;        /* display preference */
    time_t sunrise;        /* UTC epoch, 0 until the core supplies it */
    time_t sunset;         /* UTC epoch, 0 until the core supplies it */
    char   location[64];   /* the chosen place's name (setting place.name, 63 characters at most); "" if none */
    time_t updated;        /* UTC epoch of the forecast, 0 unknown */
    bool   tmrw_valid;     /* tomorrow's high and low below are known */
    int    tmrw_high_f;
    int    tmrw_low_f;     /* the spoken weather's "tonight's low" */
} cygm_weather_t;

/* Copy the current weather. Never blocks longer than 2 ms. Returns false on lock failure and leaves
 * *out untouched. */
bool cygm_get_weather(cygm_weather_t *out);

/* The two home-screen arrangements. CHART is the glucose card over the trend chart. WEATHER is the
 * dual-card arrangement: the glucose card beside a weather card. The choice survives a reboot. */
typedef enum {
    CYGM_HOME_CHART = 0,
    CYGM_HOME_WEATHER = 1,
} cygm_home_layout_t;

cygm_home_layout_t cygm_get_home_layout(void);
void               cygm_set_home_layout(cygm_home_layout_t layout);   /* persists; returns at once */

/* Ask for the current weather to be spoken in a soft voice. Returns at once. Does nothing when no
 * voice is built in (CONFIG_CYGM_VOICE=n) and never interrupts or delays an alarm. */
void cygm_speak_weather(void);

/* True when a voice is built in and its bank loaded, so the UI can hide the speaker affordance. */
bool cygm_voice_available(void);

/* Test hook, not for production paths: while set, cygm_get_weather() returns a copy of *w (its
 * condition recomputed from wmo_code) instead of the core's weather. NULL clears it. Callable from
 * any task. */
void cygm_weather_debug_override(const cygm_weather_t *w);

#ifdef __cplusplus
}
#endif
