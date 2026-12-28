#include "backlight.h"

#include "backlight_policy.h"
#include "board_config.h"
#include "core_battery.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_rom_sys.h"

static const char *TAG = "bl";

#define BL_TIMER    LEDC_TIMER_1
#define BL_CHANNEL  LEDC_CHANNEL_1
#define BL_RES      LEDC_TIMER_10_BIT
#define BL_MAX_DUTY ((1u << 10) - 1)

static volatile int s_percent;

static int clamp_pct(int percent)
{
    return percent < 0 ? 0 : percent > 100 ? 100 : percent;
}

static uint32_t duty_for(int percent)
{
    return (BL_MAX_DUTY * (uint32_t)percent + 50) / 100;
}

esp_err_t backlight_init(void)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = BL_RES,
        .timer_num = BL_TIMER,
        .freq_hz = BL_PWM_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&timer);
    if (err != ESP_OK) {
        return err;
    }
    const ledc_channel_config_t ch = {
        .gpio_num = PIN_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = BL_CHANNEL,
        .timer_sel = BL_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    err = ledc_channel_config(&ch);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "LEDC GPIO%d at %u Hz (read back %lu Hz), 10-bit, duty 0", PIN_LCD_BL,
                 (unsigned)BL_PWM_HZ, (unsigned long)ledc_get_freq(LEDC_LOW_SPEED_MODE, BL_TIMER));
        backlight_policy_start();
    }
    return err;
}

void backlight_write(int percent)
{
    percent = clamp_pct(percent);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL, duty_for(percent));
    ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL);
    s_percent = percent;
    /* The cell's voltage steps with the backlight's current, and the battery's outside-power trend
     * must not read that step as charging or discharging. */
    static int s_load_pct = -1;
    if (s_load_pct < 0 || percent - s_load_pct >= 10 || s_load_pct - percent >= 10) {
        s_load_pct = percent;
        core_battery_load_changed();
    }
}

void backlight_set(int percent)
{
    percent = clamp_pct(percent);
    const int shown = backlight_policy_explicit(percent);
    /* The duty register latches at the next PWM period (40 us at 25 kHz). */
    esp_rom_delay_us(100);
    if (shown == percent) {
        ESP_LOGI(TAG, "backlight %d%% (duty %lu/%u, read back %lu)", percent, (unsigned long)duty_for(percent),
                 (unsigned)BL_MAX_DUTY, (unsigned long)ledc_get_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL));
    } else {
        ESP_LOGI(TAG, "backlight %d%% stored as the day level; %d%% shown (%s; read back duty %lu)", percent, shown,
                 backlight_policy_reason(), (unsigned long)ledc_get_duty(LEDC_LOW_SPEED_MODE, BL_CHANNEL));
    }
}

int backlight_get(void)
{
    return s_percent;
}
