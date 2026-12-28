/* Placeholder alarm outputs: log only. The stage that owns the speaker and backlight supplies
 * strong definitions of these three functions, and must then DELETE this file (or force its own
 * object into the link with `-Wl,-u,<symbol>`): main is a static archive, and once these weak
 * definitions satisfy alarm_engine.c the linker never pulls in an object just to replace them. */
#include "alarm_output.h"
#include "esp_log.h"

static const char *TAG = "ALARM_OUT";

__attribute__((weak)) void alarm_output_play(uint8_t tone, uint8_t volume_pct)
{
    ESP_LOGI(TAG, "play tone=%u volume=%u%% (no speaker driver yet)", tone, volume_pct);
}

__attribute__((weak)) void alarm_output_silence(void)
{
    ESP_LOGI(TAG, "silence");
}

__attribute__((weak)) void alarm_output_visual(bool on, bool led)
{
    ESP_LOGI(TAG, "takeover %s%s", on ? "up" : "down", (on && led) ? " (LED flash)" : "");
}
