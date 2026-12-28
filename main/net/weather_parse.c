/* Forecast reply parser: see weather_parse.h. */
#include "weather_parse.h"

#include <math.h>
#include <stdlib.h>

#include "json_scan.h"

enum { P_TEMP, P_CODE, P_MAX0, P_MIN0, P_MAX1, P_MIN1, P_COUNT };

static const char *const PATHS[P_COUNT] = {
    "current.temperature_2m",      "current.weather_code",
    "daily.temperature_2m_max[0]", "daily.temperature_2m_min[0]",
    "daily.temperature_2m_max[1]", "daily.temperature_2m_min[1]",
};

static bool number(const json_pick_t *p, double *v)
{
    if (p->type != JSON_SCAN_NUMBER || p->truncated) return false;
    char *end = NULL;
    *v = strtod(p->out, &end);
    return end != p->out && *end == '\0' && fabs(*v) < 1000;
}

bool weather_parse(const char *body, size_t len, weather_now_t *out)
{
    if (body == NULL || out == NULL) return false;
    char text[P_COUNT][24];
    json_pick_t picks[P_COUNT];
    for (int i = 0; i < P_COUNT; i++) {
        picks[i] = (json_pick_t){ .path = PATHS[i], .out = text[i], .out_size = sizeof text[i] };
    }
    json_scan_t scan;
    json_scan_init(&scan, picks, P_COUNT);
    json_scan_feed(&scan, body, len);
    if (!json_scan_complete(&scan)) return false;

    double v[P_COUNT];
    bool ok[P_COUNT];
    for (int i = 0; i < P_COUNT; i++) ok[i] = number(&picks[i], &v[i]);
    if (!ok[P_TEMP] || !ok[P_CODE] || !ok[P_MAX0] || !ok[P_MIN0]) return false;

    out->temp_f = (int)lround(v[P_TEMP]);
    out->high_f = (int)lround(v[P_MAX0]);
    out->low_f = (int)lround(v[P_MIN0]);
    out->wmo_code = (int)v[P_CODE];
    out->tmrw_valid = ok[P_MAX1] && ok[P_MIN1];
    out->tmrw_high_f = out->tmrw_valid ? (int)lround(v[P_MAX1]) : 0;
    out->tmrw_low_f = out->tmrw_valid ? (int)lround(v[P_MIN1]) : 0;
    return true;
}
