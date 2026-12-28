#include "button.h"

#include <stdio.h>

#include "cygm_model.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "button_rules.h"
#include "ui_alarm.h"

#define BUTTON_GPIO          0        /* BOOT: 10 k pull-up (R2), the key pulls it to GND */
#define BUTTON_DEBOUNCE_US   (30 * 1000)
#define BUTTON_RETRY_US      1000     /* between snapshot tries of a real press */

static const char *TAG = "button";

static esp_timer_handle_t s_settle;
static esp_timer_handle_t s_retry;     /* a real press's next snapshot try, on the esp_timer task */
static uint32_t           s_retry_ms;
static int                s_retry_attempt;
static volatile uint32_t  s_edges;
static bool               s_down;      /* esp_timer task only */
static int64_t            s_down_us;
static uint32_t           s_presses, s_snoozes, s_activity, s_holds, s_last_ms;

static void IRAM_ATTR edge_isr(void *arg)
{
    (void)arg;
    s_edges++;
    if (esp_timer_restart(s_settle, BUTTON_DEBOUNCE_US) != ESP_OK) {
        esp_timer_start_once(s_settle, BUTTON_DEBOUNCE_US);
    }
}

/* 30 ms after the last edge: the level is the key's. */
static void settle_cb(void *arg)
{
    (void)arg;
    const bool down = gpio_get_level(BUTTON_GPIO) == 0;
    if (down == s_down) {
        return;
    }
    s_down = down;
    const int64_t now = esp_timer_get_time();
    if (down) {
        s_down_us = now;
        return;
    }
    button_press((uint32_t)((now - s_down_us) / 1000), false);
}

/* One try of a press, decided by button_action(). A real press retries an unread snapshot through
 * s_retry on the esp_timer task, never by sleeping there: a sleep would hold up every other
 * esp_timer callback (the backlight policy, this key's own debounce). */
static void press_try(uint32_t ms, bool simulated, int attempt)
{
    const char *how = simulated ? " (simulated)" : "";
    cygm_snapshot_t s = {0};
    const bool got = ms < BUTTON_SHORT_MS && cygm_get_snapshot(&s);
    /* alarm_active alone, as the takeover: an urgent low breaking through a live snooze reads
     * alarm_snoozed too, and must still be snoozable from the key. */
    switch (button_action(ms, got, got && s.alarm_active, attempt)) {
    case BUTTON_HOLD:
        s_holds++;
        printf("BUTTON hold %u ms%s: no action (hold actions are W2)\n", (unsigned)ms, how);
        return;
    case BUTTON_RETRY:
        if (simulated) {
            vTaskDelay(1);   // the console task may sleep
            press_try(ms, true, attempt + 1);
        } else if (s_retry != NULL && esp_timer_start_once(s_retry, BUTTON_RETRY_US) == ESP_OK) {
            s_retry_ms = ms;
            s_retry_attempt = attempt + 1;
        } else {
            press_try(ms, false, BUTTON_SNAPSHOT_TRIES);   // no retry possible: the last try now
        }
        return;
    case BUTTON_SNOOZE: {
        const uint32_t secs = ui_alarm_snooze_s(&s);
        cygm_alarm_snooze(secs);
        s_snoozes++;
        printf("BUTTON short %u ms%s: snooze %u min (alarm kind %d)\n", (unsigned)ms, how, (unsigned)(secs / 60),
               (int)s.alarm_kind);
        return;
    }
    case BUTTON_ACTIVITY:
        /* A snooze sent with no alarm standing would pre-snooze the next one, so an unreadable
         * snapshot only counts as activity; a second press tries again. */
        cygm_note_user_activity();
        s_activity++;
        printf("BUTTON short %u ms%s: activity noted%s\n", (unsigned)ms, how,
               got ? "" : " (snapshot busy, alarm state unknown)");
        return;
    }
}

static void retry_cb(void *arg)
{
    (void)arg;
    press_try(s_retry_ms, false, s_retry_attempt);
}

void button_press(uint32_t ms, bool simulated)
{
    s_presses++;
    s_last_ms = ms;
    press_try(ms, simulated, 0);
}

void button_start(void)
{
    if (s_settle) {
        return;
    }
    const esp_timer_create_args_t args = {
        .callback = settle_cb,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "button",
    };
    if (esp_timer_create(&args, &s_settle) != ESP_OK) {
        ESP_LOGE(TAG, "debounce timer not created: BOOT key off");
        return;
    }
    const esp_timer_create_args_t retry_args = {
        .callback = retry_cb,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "button_retry",
    };
    if (esp_timer_create(&retry_args, &s_retry) != ESP_OK) {
        s_retry = NULL;   // a press then gets a single snapshot try
    }
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    esp_err_t err = gpio_config(&io);
    if (err == ESP_OK) {
        s_down = gpio_get_level(BUTTON_GPIO) == 0;
        /* The panel's TE interrupt installs the ISR service first; install it only if it did not. */
        err = gpio_isr_handler_add(BUTTON_GPIO, edge_isr, NULL);
        if (err == ESP_ERR_INVALID_STATE && gpio_install_isr_service(0) == ESP_OK) {
            err = gpio_isr_handler_add(BUTTON_GPIO, edge_isr, NULL);
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "BOOT key not armed: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "BOOT key on GPIO%d: short press (< %d ms) snoozes a standing alarm, else wakes", BUTTON_GPIO,
             BUTTON_SHORT_MS);
}

void button_print(void)
{
    printf("BUTTON gpio=%d level=%d down=%d edges=%lu presses=%lu snoozes=%lu activity=%lu holds=%lu last_ms=%lu\n",
           BUTTON_GPIO, gpio_get_level(BUTTON_GPIO), s_down ? 1 : 0, (unsigned long)s_edges,
           (unsigned long)s_presses, (unsigned long)s_snoozes, (unsigned long)s_activity, (unsigned long)s_holds,
           (unsigned long)s_last_ms);
}
