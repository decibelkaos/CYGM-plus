/*
 * cygm_weather.h on top of the snapshot. The layout choice is the setting display.home_layout
 * (cygm_settings.h; stored by the core under its old key "home_layout").
 */
#include <string.h>

#include "cygm_model.h"
#include "cygm_settings.h"
#include "cygm_weather.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"
#include "wx_codes.h"

static const char *TAG = "weather";

/* The last value the cache answered; before the core has loaded settings, the row's default. */
static volatile int8_t   s_layout = -1;
/* A choice set here and not yet applied: answered until the settings seq moves past s_set_seq, so
 * the screen does not flick back to the old arrangement for the tick the core takes to apply it. */
static volatile int8_t   s_pending = -1;
static volatile uint32_t s_set_seq;

static portMUX_TYPE   s_ovr_mux = portMUX_INITIALIZER_UNLOCKED;
static cygm_weather_t s_ovr;
static bool           s_ovr_on;
static char           s_place[sizeof((cygm_weather_t *)0)->location];   /* under s_ovr_mux */

void cygm_weather_debug_override(const cygm_weather_t *w)
{
    cygm_weather_t c = {0};
    if (w) {
        c = *w;
        c.condition = wx_condition_from_wmo(c.wmo_code);
        c.location[sizeof c.location - 1] = '\0';
    }
    taskENTER_CRITICAL(&s_ovr_mux);
    s_ovr = c;
    s_ovr_on = w != NULL;
    taskEXIT_CRITICAL(&s_ovr_mux);
    ESP_LOGI(TAG, "weather override %s", w ? "on" : "off");
}

bool cygm_get_weather(cygm_weather_t *out)
{
    taskENTER_CRITICAL(&s_ovr_mux);
    const bool ovr = s_ovr_on;
    if (ovr) *out = s_ovr;
    taskEXIT_CRITICAL(&s_ovr_mux);
    if (ovr) return true;

    cygm_snapshot_t s;
    if (!cygm_get_snapshot(&s)) return false;
    memset(out, 0, sizeof *out);
    out->valid = s.weather_valid;
    out->temp_f = s.temp_f;
    out->high_f = s.high_f;
    out->low_f = s.low_f;
    out->wmo_code = s.wmo_code;
    out->condition = wx_condition_from_wmo(s.wmo_code);
    out->celsius = s.temp_celsius;
    out->tmrw_valid = s.weather_valid && s.tmrw_valid;
    out->tmrw_high_f = s.tmrw_high_f;
    out->tmrw_low_f = s.tmrw_low_f;

    /* A missed 2 ms settings lock keeps the last name read, so the card's label does not blink. */
    char name[sizeof out->location];
    const bool read = cygm_setting_get_s(CYGM_SETTING_PLACE_NAME, name, sizeof name);
    taskENTER_CRITICAL(&s_ovr_mux);
    if (read) memcpy(s_place, name, sizeof s_place);
    memcpy(out->location, s_place, sizeof out->location);
    taskEXIT_CRITICAL(&s_ovr_mux);
    return true;
}

cygm_home_layout_t cygm_get_home_layout(void)
{
    const int8_t pending = s_pending;
    if (pending >= 0) {
        if (cygm_settings_seq() == s_set_seq) return (cygm_home_layout_t)pending;
        s_pending = -1;
    }
    int32_t v;
    if (cygm_setting_get_i(CYGM_SETTING_DISPLAY_HOME_LAYOUT, &v)) {
        s_layout = (int8_t)v;
    } else if (s_layout < 0) {
        const cygm_setting_desc_t *d = cygm_setting_desc(CYGM_SETTING_DISPLAY_HOME_LAYOUT);
        return d && d->def ? CYGM_HOME_WEATHER : CYGM_HOME_CHART;
    }
    return s_layout ? CYGM_HOME_WEATHER : CYGM_HOME_CHART;
}

void cygm_set_home_layout(cygm_home_layout_t layout)
{
    s_set_seq = cygm_settings_seq();
    const cygm_set_err_t err = cygm_setting_set_i(CYGM_SETTING_DISPLAY_HOME_LAYOUT, (int32_t)layout);
    if (err == CYGM_SET_OK) {
        s_pending = (int8_t)layout;
    } else {
        ESP_LOGW(TAG, "home layout not stored (settings error %d)", (int)err);
    }
}

#if !CONFIG_CYGM_VOICE
void cygm_speak_weather(void)
{
    ESP_LOGI(TAG, "speak weather requested; no voice built in (CONFIG_CYGM_VOICE=n)");
}

bool cygm_voice_available(void)
{
    return false;
}
#endif
