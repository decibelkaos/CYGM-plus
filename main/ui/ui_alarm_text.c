#include "ui_alarm_text.h"

#include <stdio.h>
#include <string.h>

#define STR_(x) #x
#define STR(x) STR_(x)

static bool known(cygm_alarm_kind_t k)
{
    return k > CYGM_ALARM_NONE && k <= CYGM_ALARM_RATE_FALL;
}

cygm_alarm_kind_t ui_alarm_presented(cygm_alarm_kind_t kind, cygm_alarm_kind_t test_of)
{
    return kind == CYGM_ALARM_TEST ? test_of : kind;
}

bool ui_alarm_is_urgent_low(cygm_alarm_kind_t kind)
{
    return kind == CYGM_ALARM_URGENT_LOW || kind == CYGM_ALARM_DATA_LOST_LOW;
}

int ui_alarm_snooze_min(cygm_alarm_kind_t kind, int configured_min)
{
    int m = configured_min < 5 ? 5 : configured_min > 120 ? 120 : configured_min;
    if (ui_alarm_is_urgent_low(kind) && m > UI_ALARM_URGENT_SNOOZE_MAX) {
        m = UI_ALARM_URGENT_SNOOZE_MAX;
    }
    return m;
}

const char *ui_alarm_hold_label(cygm_alarm_kind_t kind)
{
    if (ui_alarm_is_urgent_low(kind)) {
        return "Hold to pause " STR(UI_ALARM_PAUSE_MIN) " min";
    }
    return kind == CYGM_ALARM_DATA_GAP ? "Hold to quiet " STR(UI_ALARM_GAP_QUIET_H) " h" : "Hold to dismiss";
}

bool ui_alarm_returns_home(cygm_alarm_kind_t kind)
{
    return kind != CYGM_ALARM_TEST;
}

ui_alarm_tier_t ui_alarm_tier(cygm_alarm_kind_t kind, cygm_alarm_kind_t test_of, int mgdl, const cygm_thresholds_t *t)
{
    switch (ui_alarm_presented(kind, test_of)) {
    case CYGM_ALARM_URGENT_LOW:
    case CYGM_ALARM_URGENT_HIGH:
    case CYGM_ALARM_DATA_LOST_LOW: return UI_ALARM_TIER_URGENT;
    case CYGM_ALARM_LOW:
    case CYGM_ALARM_PREDICTED_LOW:
    case CYGM_ALARM_RATE_FALL: return UI_ALARM_TIER_LOW;
    case CYGM_ALARM_HIGH:
    case CYGM_ALARM_RATE_RISE: return UI_ALARM_TIER_HIGH;
    case CYGM_ALARM_DATA_GAP: return UI_ALARM_TIER_INFO;
    default:
        /* An alarm this build does not know: still a takeover, coloured by the value. */
        if (t && mgdl > 0 && (mgdl <= t->urgent_low || mgdl >= t->urgent_high)) {
            return UI_ALARM_TIER_URGENT;
        }
        return t && mgdl > 0 && mgdl <= t->low ? UI_ALARM_TIER_LOW : UI_ALARM_TIER_HIGH;
    }
}

ui_alarm_shape_t ui_alarm_shape(cygm_alarm_kind_t kind, cygm_alarm_kind_t test_of, int mgdl, const cygm_thresholds_t *t)
{
    switch (ui_alarm_presented(kind, test_of)) {
    case CYGM_ALARM_URGENT_LOW:
    case CYGM_ALARM_LOW:
    case CYGM_ALARM_PREDICTED_LOW:
    case CYGM_ALARM_DATA_LOST_LOW:
    case CYGM_ALARM_RATE_FALL: return UI_ALARM_SHAPE_DOWN;
    case CYGM_ALARM_HIGH:
    case CYGM_ALARM_URGENT_HIGH:
    case CYGM_ALARM_RATE_RISE: return UI_ALARM_SHAPE_UP;
    case CYGM_ALARM_DATA_GAP: return UI_ALARM_SHAPE_SQUARE;
    default:
        if (t && mgdl > 0 && mgdl <= t->low) {
            return UI_ALARM_SHAPE_DOWN;
        }
        return t && mgdl >= t->high ? UI_ALARM_SHAPE_UP : UI_ALARM_SHAPE_NONE;
    }
}

const char *ui_alarm_state_word(cygm_alarm_kind_t kind, cygm_alarm_kind_t test_of)
{
    switch (ui_alarm_presented(kind, test_of)) {
    case CYGM_ALARM_URGENT_LOW:
    case CYGM_ALARM_DATA_LOST_LOW: return "URGENT LOW";
    case CYGM_ALARM_LOW: return "LOW";
    case CYGM_ALARM_HIGH: return "HIGH";
    case CYGM_ALARM_URGENT_HIGH: return "URGENT HIGH";
    case CYGM_ALARM_PREDICTED_LOW: return "LOW SOON";
    case CYGM_ALARM_DATA_GAP: return "NO DATA";
    case CYGM_ALARM_RATE_RISE: return "RISING";
    case CYGM_ALARM_RATE_FALL: return "FALLING";
    default: return "ALARM";
    }
}

const char *ui_alarm_kind_name(cygm_alarm_kind_t kind)
{
    switch (kind) {
    case CYGM_ALARM_URGENT_LOW: return "urgent low";
    case CYGM_ALARM_LOW: return "low";
    case CYGM_ALARM_HIGH: return "high";
    case CYGM_ALARM_URGENT_HIGH: return "urgent high";
    case CYGM_ALARM_PREDICTED_LOW: return "predicted low";
    case CYGM_ALARM_DATA_GAP: return "no data";
    case CYGM_ALARM_DATA_LOST_LOW: return "data lost while low";
    case CYGM_ALARM_TEST: return "test";
    case CYGM_ALARM_RATE_RISE: return "rising fast";
    case CYGM_ALARM_RATE_FALL: return "falling fast";
    default: return "alarm";
    }
}

const char *ui_alarm_cause(uint32_t faults, cygm_data_state_t state, bool wifi_connected)
{
    static const struct { uint32_t bit; const char *text; } order[] = {
        {CYGM_FAULT_WIFI_DOWN, "Wi-Fi is down."},
        {CYGM_FAULT_NO_INTERNET, "No internet connection."},
        {CYGM_FAULT_MEM_SKIP, "Low memory. Restart the display if this lasts."},
        {CYGM_FAULT_SERVICE_UNREACHABLE, "Can't reach the glucose service."},
        {CYGM_FAULT_AUTH, "Not signed in to the glucose service."},
        {CYGM_FAULT_NO_NEW_DATA, "The glucose service has no new data. Check the phone app."},
    };
    for (size_t i = 0; i < sizeof order / sizeof order[0]; i++) {
        if (faults & order[i].bit) {
            return order[i].text;
        }
    }
    switch (state) {
    case CYGM_DATA_ERROR: return wifi_connected ? "Can't reach the glucose service." : "Wi-Fi is down.";
    case CYGM_DATA_AUTH: return "Not signed in to the glucose service.";
    case CYGM_DATA_NOT_CONFIGURED: return "No glucose service set up.";
    default: return "";
    }
}

static const char *trend_words(cygm_trend_t t)
{
    switch (t) {
    case CYGM_TREND_DOUBLE_UP: return "rising fast";
    case CYGM_TREND_SINGLE_UP: return "rising";
    case CYGM_TREND_FORTY_FIVE_UP: return "rising slowly";
    case CYGM_TREND_FLAT: return "steady";
    case CYGM_TREND_FORTY_FIVE_DOWN: return "falling slowly";
    case CYGM_TREND_SINGLE_DOWN: return "falling";
    case CYGM_TREND_DOUBLE_DOWN: return "falling fast";
    default: return NULL;
    }
}

static void age_text(int age_s, char *buf, size_t n)
{
    const int min = age_s < 0 ? 0 : age_s / 60;
    if (min < 60) {
        snprintf(buf, n, "%d min", min);
    } else if (min % 60 == 0) {
        snprintf(buf, n, "%d h", min / 60);
    } else {
        snprintf(buf, n, "%d h %d min", min / 60, min % 60);
    }
}

static size_t clip(int len, size_t n)
{
    return len < 0 ? 0 : (size_t)len >= n ? n - 1 : (size_t)len;
}

/* "Low. 72 mg/dL, steady. Reading 2 min old." */
static size_t value_sentence(const ui_alarm_text_in_t *in, const char *lead, char *out, size_t n)
{
    const char *tw = trend_words(in->trend);
    char age[48] = "";
    if (in->have_reading && in->age_s >= 60) {
        char a[32];
        age_text(in->age_s, a, sizeof a);
        snprintf(age, sizeof age, " Reading %s old.", a);
    }
    return clip(snprintf(out, n, "%s %s%s%s.%s", lead, in->value, tw ? ", " : "", tw ? tw : "", age), n);
}

size_t ui_alarm_sentence(const ui_alarm_text_in_t *in, char *out, size_t n)
{
    if (!out || n == 0) {
        return 0;
    }
    char age[32];
    age_text(in->age_s, age, sizeof age);
    int len;
    switch (in->kind) {
    case CYGM_ALARM_URGENT_LOW: return value_sentence(in, "Urgent low.", out, n);
    case CYGM_ALARM_LOW: return value_sentence(in, "Low.", out, n);
    case CYGM_ALARM_HIGH: return value_sentence(in, "High.", out, n);
    case CYGM_ALARM_URGENT_HIGH: return value_sentence(in, "Urgent high.", out, n);
    case CYGM_ALARM_RATE_RISE: return value_sentence(in, "Rising fast.", out, n);
    case CYGM_ALARM_RATE_FALL: return value_sentence(in, "Falling fast.", out, n);
    case CYGM_ALARM_PREDICTED_LOW: {
        /* What the engine checks: the projection reaches the urgent-low threshold somewhere within
         * the look-ahead, so the crossing may come sooner than the horizon. */
        const int horizon = in->predict_min > 0 ? in->predict_min : UI_ALARM_PREDICT_DEFAULT_MIN;
        if (in->urgent_low) {
            len = snprintf(out, n, "May reach urgent low (%s) within %d min. This is an estimate.", in->urgent_low,
                           horizon);
        } else {
            len = snprintf(out, n, "May reach urgent low within %d min. This is an estimate.", horizon);
        }
        break;
    }
    case CYGM_ALARM_DATA_LOST_LOW:
        len = snprintf(out, n, "Last reading LOW (%s). No new data for %s.", in->value, age);
        break;
    case CYGM_ALARM_DATA_GAP: {
        const char *cause = ui_alarm_cause(in->faults, in->state, in->wifi_connected);
        if (in->have_reading || in->ever_reading) {
            len = snprintf(out, n, "No new data for %s.%s%s", age, cause[0] ? " " : "", cause);
        } else {
            len = snprintf(out, n, "No data received yet.%s%s", cause[0] ? " " : "", cause);
        }
        break;
    }
    case CYGM_ALARM_TEST:
        len = snprintf(out, n, "TEST: %s sound.", known(in->test_of) && in->test_of != CYGM_ALARM_TEST
                                                     ? ui_alarm_kind_name(in->test_of) : "alarm");
        break;
    default: return value_sentence(in, "Alarm.", out, n);
    }
    return clip(len, n);
}
