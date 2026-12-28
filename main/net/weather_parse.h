/*
 * The forecast reply (wx_forecast_url(), core/wx_codes.c), read with json_scan. Pure: no IDF, so
 * the host tests feed captured replies through the same code. net/weather.c owns the request.
 *
 *   {"current":{"temperature_2m":..,"weather_code":..},
 *    "daily":{"temperature_2m_max":[today, tomorrow],"temperature_2m_min":[today, tomorrow],..},..}
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int  temp_f;      /* always Fahrenheit (MISTAKES 2026-09-04) */
    int  high_f;      /* today's */
    int  low_f;
    int  wmo_code;    /* raw Open-Meteo WMO code; wx_condition_from_wmo() simplifies it */
    bool tmrw_valid;  /* tomorrow's high and low were in the reply; both 0 when not */
    int  tmrw_high_f;
    int  tmrw_low_f;
} weather_now_t;

/* True when the reply is one complete JSON document carrying the current temperature and code and
 * today's high and low, each a number under 1000 in magnitude; *out is written only then. Tomorrow's
 * pair is optional and sets tmrw_valid. */
bool weather_parse(const char *body, size_t len, weather_now_t *out);

#ifdef __cplusplus
}
#endif
