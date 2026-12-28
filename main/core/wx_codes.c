/* Weather helpers, from the shipped firmware's features/weather_system.c. */
#include "wx_codes.h"

#include <math.h>
#include <stdio.h>

// WMO 4677 is not a contiguous scale: codes 80-82 (rain showers) sit between 71-77 (snow)
// and 85-86 (snow showers). Map by explicit sub-range, never by wide inclusive spans
// (MISTAKES 2026-09-04).
int wx_condition_from_wmo(int wmo_code)
{
    if (wmo_code == 0) return WX_CLEAR;                                      // Clear sky
    if (wmo_code == 1 || wmo_code == 2) return WX_PARTLY_CLOUDY;             // Mainly clear / partly cloudy
    if (wmo_code == 3) return WX_CLOUDY;                                     // Overcast
    if (wmo_code >= 45 && wmo_code <= 48) return WX_FOG;                     // Fog, rime fog
    if ((wmo_code >= 56 && wmo_code <= 57) || (wmo_code >= 66 && wmo_code <= 67)) {
        return WX_FREEZING_RAIN;                                             // Freezing drizzle / rain
    }
    if (wmo_code >= 51 && wmo_code <= 65) return WX_RAIN;                    // Drizzle and rain
    if (wmo_code >= 71 && wmo_code <= 77) return WX_SNOW;                    // Snow fall, snow grains
    if (wmo_code >= 80 && wmo_code <= 82) return WX_RAIN;                    // Rain showers (NOT snow)
    if (wmo_code >= 85 && wmo_code <= 86) return WX_SNOW;                    // Snow showers
    if (wmo_code >= 95 && wmo_code <= 99) return WX_THUNDERSTORM;            // Thunderstorm
    return WX_CLOUDY;                                                        // Unknown: cloudy
}

const char *wx_condition_text(int condition)
{
    switch (condition) {
    case WX_CLEAR:         return "Clear";
    case WX_PARTLY_CLOUDY: return "Partly Cloudy";
    case WX_CLOUDY:        return "Cloudy";
    case WX_RAIN:          return "Rain";
    case WX_SNOW:          return "Snow";
    case WX_THUNDERSTORM:  return "Thunderstorm";
    case WX_FOG:           return "Fog";
    case WX_FREEZING_RAIN: return "Freezing Rain";
    default:               return "Unknown";
    }
}

int wx_f_to_c(int temp_f)
{
    return (int)lroundf((temp_f - 32) * 5.0f / 9.0f);
}

// Always Fahrenheit: the stored temperatures are Fahrenheit and the display converts.
// Asking the service for the display unit made Celsius get converted twice
// (MISTAKES 2026-09-04). Two days: after 17:00 the spoken weather says tonight's low (tomorrow's
// minimum) and tomorrow's high. The reply is about 730 bytes against net/weather.c's 2048.
int wx_forecast_url(char *buf, size_t len, float lat, float lon)
{
    return snprintf(buf, len,
                    "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
                    "&current=temperature_2m,weather_code"
                    "&daily=temperature_2m_max,temperature_2m_min,sunrise,sunset"
                    "&temperature_unit=fahrenheit&timezone=auto&forecast_days=2",
                    (double)lat, (double)lon);
}
