/* Weather helpers shared by the core and the UI (pure C). */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Simplified conditions, as the shipped firmware drew them. */
enum {
    WX_CLEAR = 0,
    WX_PARTLY_CLOUDY,
    WX_CLOUDY,
    WX_RAIN,
    WX_SNOW,
    WX_THUNDERSTORM,
    WX_FOG,
    WX_FREEZING_RAIN,
};

/* Open-Meteo WMO 4677 weather code to a WX_* condition, by explicit sub-range. */
int wx_condition_from_wmo(int wmo_code);

/* Display text for a WX_* condition. */
const char *wx_condition_text(int condition);

/* Temperatures are stored in Fahrenheit, always; this is the only conversion. */
int wx_f_to_c(int temp_f);

/* The forecast request. Always asks for Fahrenheit, whatever the display unit. Returns the
 * snprintf result. */
int wx_forecast_url(char *buf, size_t len, float lat, float lon);

#ifdef __cplusplus
}
#endif
