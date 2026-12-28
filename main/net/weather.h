/* Current conditions from Open-Meteo (no key). Call with the network lock held. */
#pragma once

#include "esp_err.h"
#include "weather_parse.h"   /* weather_now_t */

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t weather_fetch(float lat, float lon, weather_now_t *out);

#ifdef __cplusplus
}
#endif
