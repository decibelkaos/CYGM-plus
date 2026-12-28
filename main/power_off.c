/* The board's part of power off: see power_off.h. */
#include "power_off.h"

#include <stdbool.h>
#include <stddef.h>

#include "alarm_output.h"
#include "audio.h"
#include "backlight.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "panel.h"

static const char *TAG = "POWEROFF";

/* AXS15231B display off and sleep in; nothing may follow sleep in for 120 ms. */
#define CMD_DISPOFF   0x28
#define CMD_SLPIN     0x10
#define SLPIN_WAIT_MS 120
#define LOCK_WAIT_MS  500

void power_off_board_quiet(void)
{
    backlight_write(0);

    /* audio.h has no call that closes the I2S channel, and the amplifier is always powered (its CTRL
     * pin is tied high), so the speaker goes quiet by stopping every source; deep sleep stops the
     * clock. audio_stop() never ends an engine alarm, hence alarm_output_silence() as well. */
    audio_stop();
    audio_preview_stop();
    alarm_output_silence();

    const bool locked = lvgl_port_lock(LOCK_WAIT_MS);
    if (!locked) {
        ESP_LOGW(TAG, "LVGL lock not free in %d ms; the panel goes to sleep without it", LOCK_WAIT_MS);
    }
    const esp_err_t off = panel_send_cmd(CMD_DISPOFF, NULL, 0);
    const esp_err_t slp = panel_send_cmd(CMD_SLPIN, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(SLPIN_WAIT_MS));
    if (locked) {
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "Backlight 0, sound stopped, panel off: %s, asleep: %s", esp_err_to_name(off), esp_err_to_name(slp));
}
