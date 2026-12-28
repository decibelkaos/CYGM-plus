#include "backlight_policy.h"

#include <stdint.h>
#include <stdio.h>

#include "alarm_output.h"
#include "backlight.h"
#include "bl_rules.h"
#include "cygm_settings.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define POLICY_PERIOD_US   (100 * 1000)
#define PREVIEW_HOLD_US    (1500 * 1000)   /* after the release, until the slider's setting lands */
#define DAY_MIN            5
#define DAY_MAX            100
#define NIGHT_DEFAULT      15              /* display.night_brightness's default, until the cache answers */

static const char *TAG = "bl";

/* core/alarm_output_log.c supplies a weak alarm_output_visual(), and main is a static archive: this
 * anchor, referenced with -u in main/CMakeLists.txt, loads this object so the strong definition
 * below replaces it. */
const int cygm_alarmout_link_anchor = 1;

static esp_timer_handle_t s_timer;
static SemaphoreHandle_t  s_lock;          /* one evaluation at a time: the timer and backlight_set() */

static volatile bool      s_alarm_visual;  /* alarm_output_visual() */
static volatile bool      s_takeover;      /* backlight_policy_takeover() */
static volatile int       s_preview = -1;  /* 5..100 while the slider is dragged */
static volatile bool      s_preview_ended;
static volatile uint32_t  s_end_seq;       /* cygm_settings_seq() at the release */
static volatile bool      s_home = true;   /* backlight_policy_home_shown(); home until the first call */

/* Under s_lock. */
static int      s_day;                     /* explicit level or display.brightness */
static bool     s_day_set;                 /* an explicit level has arrived; before it the panel stays dark */
static bool     s_night;                   /* display.night */
static int      s_night_level = NIGHT_DEFAULT;   /* display.night_brightness */
static bool     s_have_seq;
static uint32_t s_seen_seq;
static int      s_held = -1;               /* the released preview level, shown until the setting lands */
static int64_t  s_held_until_us;
static uint32_t s_held_seq;
static bool     s_boosting;
static bool     s_previewing;
static int      s_last_preview;
static int      s_applied;                 /* backlight_init() leaves the PWM at 0 */
static const char *s_reason = "day level";

static int clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* Reads one display row into *out. False when a served row missed its lock (read again on the next
 * tick); true when it was read or is not served by this settings build (the value kept stands). */
static bool read_row(cygm_setting_id_t id, int32_t *out, bool *got)
{
    *got = cygm_setting_get_i(id, out);
    return *got || cygm_setting_desc(id) == NULL;
}

/* Lock held. Re-reads the display rows after a settings change. */
static void read_settings(uint32_t seq)
{
    int32_t v;
    bool got, all = true;
    all &= read_row(CYGM_SETTING_DISPLAY_BRIGHTNESS, &v, &got);
    if (got) {
        const int day = clamp((int)v, DAY_MIN, DAY_MAX);
        if (day != s_day) {
            printf("BL day level %d (display.brightness)\n", day);
        }
        s_day = day;
    }
    all &= read_row(CYGM_SETTING_DISPLAY_NIGHT_BRIGHTNESS, &v, &got);
    if (got) {
        const int night = clamp((int)v, DAY_MIN, DAY_MAX);
        if (night != s_night_level) {
            printf("BL night level %d (display.night_brightness)\n", night);
        }
        s_night_level = night;
    }
    all &= read_row(CYGM_SETTING_DISPLAY_NIGHT, &v, &got);
    if (got && (v != 0) != s_night) {
        s_night = v != 0;
        printf("BL night %s\n", s_night ? "on" : "off");
    }
    if (all) {
        s_seen_seq = seq;
        s_have_seq = true;
    }
}

/* Lock held. Returns the percent on the panel. */
static int evaluate(void)
{
    const int64_t now = esp_timer_get_time();
    const uint32_t seq = cygm_settings_seq();
    if (s_day_set && (!s_have_seq || seq != s_seen_seq)) {
        read_settings(seq);
    }

    const int preview = s_preview;
    if (s_preview_ended) {
        s_preview_ended = false;
        if (preview < 0 && s_previewing) {
            s_held = s_last_preview;
            s_held_until_us = now + PREVIEW_HOLD_US;
            s_held_seq = s_end_seq;
        }
    }
    if (s_held >= 0 && (now >= s_held_until_us || seq != s_held_seq)) {
        s_held = -1;
    }

    const bool boost = s_alarm_visual || s_takeover;
    const bl_inputs_t in = {
        .boost = boost,
        .preview = preview,
        .held = s_held,
        .night = s_night,
        .night_level = s_night_level,
        .home = s_home,
        .day = s_day,
        .day_set = s_day_set,
    };
    const int target = bl_target(&in, &s_reason);

    if (preview >= 0 && !s_previewing) {
        printf("BL preview start %d\n", preview);
    } else if (preview < 0 && s_previewing) {
        printf("BL preview end at %d, held until the setting changes or %d ms\n", s_last_preview,
               (int)(PREVIEW_HOLD_US / 1000));
    }
    s_previewing = preview >= 0;
    if (preview >= 0) {
        s_last_preview = preview;
    }
    if (target != s_applied) {
        backlight_write(target);
        s_applied = target;
    }
    if (boost != s_boosting) {
        s_boosting = boost;
        if (boost) {
            printf("BL alarm boost 100 (engine=%d takeover=%d)\n", s_alarm_visual ? 1 : 0, s_takeover ? 1 : 0);
        } else {
            printf("BL alarm boost end, back to %d (%s)\n", target, s_reason);
        }
    }
    return s_applied;
}

static void tick_cb(void *arg)
{
    (void)arg;
    /* A backlight_set() in progress is evaluating already; never block the timer task on it. */
    if (xSemaphoreTake(s_lock, 0) == pdTRUE) {
        evaluate();
        xSemaphoreGive(s_lock);
    }
}

void backlight_policy_start(void)
{
    if (s_timer) {
        return;
    }
    s_lock = xSemaphoreCreateMutex();
    const esp_timer_create_args_t args = {
        .callback = tick_cb,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "bl_policy",
        .skip_unhandled_events = true,
    };
    if (!s_lock || esp_timer_create(&args, &s_timer) != ESP_OK ||
        esp_timer_start_periodic(s_timer, POLICY_PERIOD_US) != ESP_OK) {
        ESP_LOGE(TAG, "backlight policy timer not started: the alarm boost will not run");
        return;
    }
    ESP_LOGI(TAG, "policy every %d ms: alarm boost > preview > night level (home shown) > day level",
             POLICY_PERIOD_US / 1000);
}

int backlight_policy_explicit(int pct)
{
    if (!s_lock) {
        backlight_write(pct);
        return pct;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_day = clamp(pct, 0, 100);
    s_day_set = true;
    s_held = -1;
    const int shown = evaluate();
    xSemaphoreGive(s_lock);
    return shown;
}

const char *backlight_policy_reason(void)
{
    return s_reason;
}

void backlight_policy_preview(int pct)
{
    s_preview = clamp(pct, DAY_MIN, DAY_MAX);
}

void backlight_policy_preview_end(void)
{
    s_end_seq = cygm_settings_seq();
    s_preview = -1;
    s_preview_ended = true;
}

void backlight_policy_home_shown(bool shown)
{
    s_home = shown;
}

void backlight_policy_takeover(bool shown)
{
    s_takeover = shown;
}

void backlight_policy_print(void)
{
    if (!s_lock) {
        printf("BL policy not running\n");
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    printf("BL policy applied=%d reason=\"%s\" engine_visual=%d takeover=%d preview=%d held=%d day=%d day_set=%d "
           "night=%d night_level=%d home=%d pwm=%d\n", s_applied, s_reason, s_alarm_visual ? 1 : 0,
           s_takeover ? 1 : 0, s_preview, s_held, s_day, s_day_set ? 1 : 0, s_night ? 1 : 0, s_night_level,
           s_home ? 1 : 0, backlight_get());
    xSemaphoreGive(s_lock);
}

/* The engine's takeover flag (alarm_output.h). Called from the core's tick task with the engine
 * lock held: store and return; the timer applies it within 100 ms. No LED on this board. */
void alarm_output_visual(bool on, bool led)
{
    (void)led;
    s_alarm_visual = on;
}
