/*
 * The glucose home screen at 480x320, driven only by cygm_model.h. A 4 Hz LVGL timer compares
 * cygm_snapshot_seq() with the last value drawn and, when it moved, copies a snapshot and sets
 * only the widgets whose rendered text or colour changed.
 *
 * Two arrangements (cygm_get_home_layout()); a swipe left or right switches between them, as the
 * 240x320 firmware's swipe expanded and collapsed its glucose card. Both share the status row and
 * the band, and the glucose widgets are the same objects, moved by place().
 *
 *   y   0- 29  clock and date | weather (chart arrangement only), Wi-Fi, battery
 *   y  30- 39  zone band, full width
 *   CYGM_HOME_CHART
 *   y  42-217  glucose card: 184 px numeral at the left | trend arrow, age under it;
 *              info row: delta and unit | banner
 *   y 220-317  trend chart card (a tap opens the history page, scr_history.c)
 *   CYGM_HOME_WEATHER
 *   x   2-161  weather card (ui_wxcard.c), y 42-266: icon (tap speaks), temperature, condition,
 *              high/low, place
 *   x 164-477  glucose card, y 42-266: 120 px numeral at the left, trend arrow to its right; one row
 *              under them: unit under the numeral with the delta beside it, age under the arrow; banner
 *   y 269-317  trend chart card, full width, half the chart arrangement's height (a tap opens the history page)
 * In both the arrow is drawn 75 % as tall as the numeral font's tallest digit (geo_for()).
 *   Night (display.night, either arrangement kept as stored): the status row dimmed (the weather in it
 *   in both, without its icon), no band, glucose card, chart or weather card, no chips. The 184 px
 *   numeral and its arrow as one block centred in the width, y 89-221; one row under it at y 230 (unit
 *   and delta under the numeral, age under the arrow); an alarm or warning banner at y 287, centred.
 *   Swipes do nothing.
 *
 * Entry points and notices: a 48 px settings gear at the top right, the bulb left of it (by day the
 * brightness card, kit_bright.c; at night it ends night mode), the Wi-Fi icon in the states of
 * NETUI's status function (a badge per state; a tap opens the Wi-Fi status page), a tap on the date
 * for the date order, and chips in the banner's place (ui_notice.c order): "Alarms can't sound", the
 * alarms chip (alarms off or not sounding: a quarter smaller than the others and centred on the glucose
 * card), "Finish setup", "Update" (a firmware update on offer). The banner slot holds one thing: an alarm's banner
 * first, then the speaker-fault chips (nothing else on screen says no alarm can sound), then a data
 * warning or a snooze, then the other chips, then the blue information banners. A banner says its
 * whole state in its title ("URGENT LOW, snoozed 30 min") and steps down to 14 px, then 12 px, to fit.
 */
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "backlight_policy.h"
#include "board_config.h"
#include "cygm_fonts.h"
#include "cygm_model.h"
#include "cygm_ops.h"
#include "cygm_settings.h"
#include "cygm_weather.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "panel.h"
#include "sdkconfig.h"
#include "scr_history.h"
#include "scr_settings.h"
#include "scr_update.h"
#include "testcard.h"
#include "ui_age.h"
#include "ui_alarm.h"
#include "ui_alarm_text.h"
#include "ui_bulb.h"
#include "ui_chart.h"
#include "ui_dlcard.h"
#include "ui_kit.h"
#include "ui_night_rules.h"
#include "ui_notice.h"
#include "ui_orient.h"
#include "scr_wifi.h"
#include "scr_wifi_rules.h"
#include "ui_screens.h"
#include "ui_splash.h"
#include "ui_theme.h"
#include "ui_trend.h"
#include "ui_whatsnew.h"
#include "ui_wxcard.h"
#include "ui_wxicon.h"
#include "wx_codes.h"

#if CONFIG_CYGM_MODEL_FAKE
void cygm_fake_scenario(int id);   /* model_fake.c, not part of the contract */
#endif

#define POLL_MS        250
/* Past this the number itself becomes "---": a stale value read across a room is a wrong value
 * (240x320 firmware, main.c update_glucose_display). */
#define HIDE_AFTER_S   (15 * 60)

#define CLOCK_X        8
#define CLOCK_Y        0
#define BASE_Y         (CLOCK_Y + 25)   /* text baseline of the status row (28 px digits) */
#define GEAR_X         (UI_W - UI_HIT_MIN)   /* the settings target, 48 x 48 in the top right corner */
#define BULB_X         (GEAR_X - UI_HIT_MIN) /* the bulb's target, 48 x 48, ending where the gear's begins */
#define BULB_SZ        22
#define STATUS_RIGHT   (BULB_X - 4)
#define CHIP_MAX       3         /* chips drawn in the banner slot at once */
#define CHIP_GAP       6
#define CHIP_PAD       10        /* text inset each side */
/* The alarms chip (Carl, 2026-11-06: "25% smaller and centered on the bottom of the card"): 12 px words
 * (16 x 0.75), insets 8 (10 x 0.75 = 7.5) and 20 px tall (27 x 0.75 = 20.25). */
#define ACHIP_PAD      8
#define ACHIP_H        20
#define WX_ICON        22
#define BAND_Y         30
#define BAND_H         10
#define CARD_X         2
#define CARD_W         476
#define GCARD_Y        42
#define GCARD_H        176
#define INFO_Y         188
#define INFO_H         27
#define BANNER_X       176
#define BANNER_W       (CARD_X + CARD_W - 6 - BANNER_X)
#define CHART_Y        220
#define CHART_H        98
#define GALLERY_ARROW  80        /* "ui arrows" test page */

/* Night mode (W16 NIGHT): the reading alone on the black field, the numeral and the arrow as one block
 * centred in the width and between the status row and the bottom, less one row under it (delta, unit and
 * age, as the dual-card arrangement has them); an alarm or warning banner at the bottom, centred. Dim
 * colours: ui_night_rules.h, at these percents of the day colour. */
#define NIGHT_CLOCK_PCT 45       /* clock digits and colon */
#define NIGHT_ROW_PCT   50       /* the rest of the status row, the bulb included */
#define NIGHT_INFO_PCT  60       /* delta, unit, age, and the red "---" */
#define NIGHT_BANNER_Y  (UI_H - 6 - INFO_H)

/* Glucose card, both arrangements (Carl, 2026-11-04): the numeral at the card's left edge, the trend
 * arrow drawn ARROW_PCT as tall as the font's tallest digit, the age centred directly under the
 * arrow. */
#define ARROW_PCT      75
#define NUM_INSET      6         /* numeral from the card's left edge */
#define EDGE_INSET     5         /* arrow, numeral box and banner end this far inside the right edge */

/* Chart arrangement: numeral and arrow side by side. 184 px is the largest numeral whose widest
 * value (mmol/L "20.x", 355 px at the tight spacing) fits beside its own 75 % arrow; the 200 px
 * numeral of Stage 2 needs 387 px plus a 118 px arrow, which is wider than the card. */
#define C_NUM_Y        44
#define C_NUM_LS       (-7)      /* the 200 px font's -8 and -12, scaled by 184/200 */
#define C_NUM_LS_TIGHT (-11)
#define C_ARROW_Y      46
#define C_DELTA_X      12        /* delta right-aligned in this width, unit after it: the info row's left */
#define C_DELTA_W      52

/* Dual-card arrangement (Carl, 2026-11-05): the arrow to the right of the numeral, the unit under the
 * numeral and the age under the arrow. 120 px is the largest numeral whose widest value (mmol/L
 * "20.0", 229 px at the tight spacing) fits beside its own 75 % arrow in this 314 px card. The
 * numeral, the arrow and the row under them are centred as one block between the card's top and
 * the banner. */
#define WCARD_X        2
#define WCARD_W        160
#define DCARD_X        164
#define DCARD_W        314
#define DCARD_H        225       /* y 42-266, 2 px above the half-height chart */
#define D_CHART_Y      269
#define D_CHART_H      49        /* half of CHART_H; still a 48 px touch target */
#define D_NUM_LS       (-5)      /* the 200 px font's -8 and -12, scaled by 120/200 */
#define D_NUM_LS_TIGHT (-7)
#define D_ROW_GAP      8         /* numeral's foot to the unit / age row */
#define D_BLOCK_BIAS   0         /* block sits this far above the centre of the space it has */
#define D_DELTA_COL    100       /* delta's left edge, from the numeral's: clear of "mmol/L" */
#define D_AGE_COL      160       /* the age never runs left of this, from the numeral's left edge */
#define D_BANNER_X     170
#define D_BANNER_Y     233

/* Where the shared glucose widgets go in one arrangement; geo_for() fills it. */
typedef struct {
    lv_coord_t card_x, card_y, card_w, card_h;
    const lv_font_t *num_font;
    lv_coord_t num_x, num_y, num_w, num_ls, num_ls_tight;
    lv_coord_t digit_h, arrow_ink;                      /* tallest digit, arrow height drawn */
    lv_coord_t arrow_x, arrow_y, arrow_sz;
    lv_coord_t age_cx, age_y, age_min_x, age_max_x;     /* centred on age_cx, kept inside these */
    const lv_font_t *delta_font;
    lv_coord_t delta_x, delta_y, delta_w;
    lv_text_align_t delta_align;
    const lv_font_t *unit_font;
    lv_coord_t unit_x, unit_y;
    lv_coord_t hit_x, hit_y, hit_w, hit_h;
    lv_coord_t banner_x, banner_y, banner_w;
    lv_coord_t chip_hit_y;                              /* 48 px chip targets end above the chart */
    lv_coord_t achip_min_x;                             /* the alarms chip, alone, starts no further left */
} geo_t;

/* What holds the banner slot (see the file comment). */
typedef enum { SLOT_NONE = 0, SLOT_BANNER, SLOT_CHIPS } slot_t;
typedef enum { BK_ALARM = 0, BK_WARN, BK_STATE, BK_INFO } banner_kind_t;

typedef struct {
    char num[8];
    uint32_t num_rgb;
    bool strike;
    cygm_trend_t trend;
    char delta[12];
    char age[32];
    uint32_t age_rgb;
    uint32_t band_rgb;
    bool banner;
    bool banner_solid;
    bool banner_small;       /* a reason sentence, in the smaller font */
    uint8_t banner_kind;     /* banner_kind_t */
    uint32_t banner_rgb;
    char banner_txt[96];
    char banner_right[40];
    uint8_t slot;            /* slot_t */
    uint8_t nchips;
    uint8_t chips[UI_CHIP_KINDS];
} view_t;

static struct {
    lv_obj_t *scr;
    lv_obj_t *hh, *colon, *mm, *ampm, *date, *clock_hit, *date_hit;
    lv_obj_t *wx_icon, *wx_temp, *wx_cond, *wifi, *wifi_badge, *wifi_hit, *batt, *batt_pct, *gear, *gear_hit;
    lv_obj_t *bulb, *bulb_hit;
    lv_obj_t *band, *card;
    lv_obj_t *num, *arrow, *delta, *unit, *unit_hit, *age;
    lv_obj_t *banner, *banner_txt, *banner_right;
    lv_obj_t *chip[CHIP_MAX], *chip_txt[CHIP_MAX], *chip_hit[CHIP_MAX];
} H;

/* The network status as last pulled, and the saved count it came from. cygm_wifi_saved() also
 * answers 0 on a lock miss, so a 0 counts only when two reads in a row give it. */
static netui_status_t s_net;

/* What each drawn chip is: a ui_chip_t. */
static uint8_t s_chip_kind[CHIP_MAX];

/* Chip inputs that are settings, not snapshot fields; read on every pull. The alarms chip's words are
 * the settings root's (scr_alarms_chip()): the long form, and the short one for a crowded slot. The
 * update chip follows the update service, which the snapshot does not carry (update_chip_moved()). */
static struct {
    bool setup;
    bool alarms;
    bool update;
    char alarm_long[64], alarm_short[40];
} s_chip_in;

/* "ui faults": forced fault bits, reason and link for screenshots of every icon state. */
static struct {
    bool on;
    uint32_t faults;
    uint16_t reason;
    int wifi;                /* -1 as the snapshot says, else 0 or 1 */
} s_fault_ovr = {.wifi = -1};
static bool s_boot_checked;

static struct {
    uint32_t polls, pulls, pull_fail, applies, chart_redraws;
    uint32_t apply_us_last, apply_us_max, chart_us_last, chart_us_max;
} S;

static lv_timer_t *s_timer;
static lv_obj_t *s_gallery;
static cygm_snapshot_t s_cur;
static view_t s_view;
static bool s_have;
static bool s_force;
static int s_state_override = -1;   /* cygm_data_state_t forced from the console, -1 = off */
static uint32_t s_ticks;
static int s_clock_layout = -1;     /* hour24 the clock row was laid out for */
static cygm_home_layout_t s_layout = CYGM_HOME_CHART;   /* what the widgets are placed for */
static geo_t s_g;                   /* the arrangement's geometry, filled by place() */
static const geo_t *s_geo = &s_g;
static cygm_weather_t s_wx;         /* as of the last pull */
static int s_voice = -1;            /* speaker glyph forced from the console, -1 = cygm_voice_available() */
static volatile bool s_benching;    /* "ui bench" switches arrangements itself; the poll must not follow */
/* Night mode (W16): display.night and display.night_color as last read. s_layout stays the stored
 * arrangement, so leaving night returns to it. */
static bool s_night;
static bool s_dl;   /* an update is downloading: its card stands in the chart's place */
static int s_night_color;
static uint32_t s_night_seq;        /* cygm_settings_seq() when they were last read from the poll */

static void place(cygm_home_layout_t layout);
static void dl_follow(void);

/* A colour of the status row or the info row: the day colour, or at night that colour dimmed to pct. */
static uint32_t ink(uint32_t day_rgb, int pct)
{
    return s_night ? night_dim_rgb(day_rgb, pct) : day_rgb;
}

/* ---- lock ---- */

bool ui_lock(int budget_ms)
{
    const int64_t end = esp_timer_get_time() + (int64_t)budget_ms * 1000;
    for (;;) {
        if (lvgl_port_lock(1)) {
            return true;
        }
        if (esp_timer_get_time() > end) {
            return false;
        }
        vTaskDelay(1);
    }
}

void ui_unlock(void)
{
    lvgl_port_unlock();
}

/* ---- formatting ---- */

static const char *layout_name(cygm_home_layout_t l)
{
    return l == CYGM_HOME_WEATHER ? "weather" : "chart";
}

static bool speaker_shown(void)
{
    return s_voice >= 0 ? s_voice != 0 : cygm_voice_available();
}

/* The takeover's state word; a test is the imitated kind's word, marked as a test. */
static void alarm_name(const cygm_snapshot_t *s, char *buf, size_t n)
{
    const char *w = ui_alarm_state_word(s->alarm_kind, s->alarm_test_of);
    snprintf(buf, n, s->alarm_kind == CYGM_ALARM_TEST ? "TEST %s" : "%s", w);
}

/* A test is coloured as the kind it imitates. */
static uint32_t alarm_rgb(const cygm_snapshot_t *s)
{
    switch (ui_alarm_presented(s->alarm_kind, s->alarm_test_of)) {
    case CYGM_ALARM_URGENT_LOW:
    case CYGM_ALARM_URGENT_HIGH:
    case CYGM_ALARM_DATA_LOST_LOW: return COLOR_RED;
    case CYGM_ALARM_LOW:
    case CYGM_ALARM_PREDICTED_LOW:
    case CYGM_ALARM_RATE_FALL: return COLOR_YELLOW;
    default: return COLOR_ORANGE;
    }
}

static const char *state_name(cygm_data_state_t s)
{
    switch (s) {
    case CYGM_DATA_NONE: return "none";
    case CYGM_DATA_OK: return "ok";
    case CYGM_DATA_STALE: return "stale";
    case CYGM_DATA_ERROR: return "error";
    case CYGM_DATA_AUTH: return "auth";
    case CYGM_DATA_NOT_CONFIGURED: return "not_configured";
    default: return "?";
    }
}

/* The threshold a latched tier refers to, e.g. "limit 180". */
static void alarm_detail(const cygm_snapshot_t *s, char *buf, size_t n)
{
    int t = 0;
    switch (s->alarm_kind) {
    case CYGM_ALARM_URGENT_LOW: t = s->thresholds.urgent_low; break;
    case CYGM_ALARM_LOW: t = s->thresholds.low; break;
    case CYGM_ALARM_HIGH: t = s->thresholds.high; break;
    case CYGM_ALARM_URGENT_HIGH: t = s->thresholds.urgent_high; break;
    case CYGM_ALARM_PREDICTED_LOW: snprintf(buf, n, "predicted"); return;
    case CYGM_ALARM_DATA_LOST_LOW: snprintf(buf, n, "no new data"); return;
    default: buf[0] = 0; return;   /* no data, rate alerts, a test: no threshold to name */
    }
    char v[8];
    ui_fmt_glucose(t, s->mmol, v, sizeof(v));
    snprintf(buf, n, "limit %s", v);
}

/* ---- snapshot -> what to draw ---- */

static void banner_set(view_t *v, banner_kind_t kind, bool solid, uint32_t rgb, const char *txt, const char *right)
{
    v->banner = true;
    v->banner_kind = (uint8_t)kind;
    v->banner_solid = solid;
    v->banner_rgb = rgb;
    snprintf(v->banner_txt, sizeof(v->banner_txt), "%s", txt);
    snprintf(v->banner_right, sizeof(v->banner_right), "%s", right);
}

/* The cause line: the first sentence of the core's reason for the last failure, so a refused
 * certificate reads as such rather than as a generic "can't reach". False with no reason. */
static bool cause_line(const cygm_snapshot_t *s, char *buf, size_t n)
{
    if (s->last_reason == CYGM_R_NONE) {
        return false;
    }
    const char *t = cygm_reason_text(s->last_reason);
    const char *end = strstr(t, ". ");
    const size_t len = end ? (size_t)(end - t) + 1 : strlen(t);
    snprintf(buf, n, "%.*s", (int)len, t);
    return buf[0] != '\0';
}

static uint32_t level_rgb(uint8_t level)
{
    return level == UI_LEVEL_ALERT ? COLOR_RED : level == UI_LEVEL_WARN ? COLOR_ORANGE : COLOR_ACCENT_BLUE;
}

static void compute_view(const cygm_snapshot_t *s, view_t *v)
{
    memset(v, 0, sizeof(*v));
    const bool have = s->have_reading && s->state != CYGM_DATA_NONE && s->state != CYGM_DATA_NOT_CONFIGURED;
    const bool hidden = !have || s->age_s > HIDE_AFTER_S;
    const bool old = have && !hidden && (s->state != CYGM_DATA_OK || s->age_s >= s->stale_after_s);
    const bool fresh = have && !hidden && !old;
    char val[8];
    ui_fmt_glucose(s->mgdl, s->mmol, val, sizeof(val));

    if (hidden) {
        snprintf(v->num, sizeof(v->num), "---");
        v->num_rgb = have ? ink(COLOR_RED, NIGHT_INFO_PCT) : COLOR_TEXT_DIM;
    } else {
        snprintf(v->num, sizeof(v->num), "%s", val);
        if (old) {
            v->num_rgb = COLOR_TEXT_DIM;
            v->strike = true;
        } else {
            const uint32_t z = ui_zone_rgb(s->mgdl, &s->thresholds);
            v->num_rgb = s_night ? night_ink_rgb(s_night_color, z) : z == COLOR_GREEN ? COLOR_TEXT_WHITE : z;
        }
    }
    v->trend = fresh ? s->trend : CYGM_TREND_NONE;
    if (fresh && s->delta_mgdl != INT16_MIN) {
        char mag[8];
        ui_fmt_glucose(abs(s->delta_mgdl), s->mmol, mag, sizeof(mag));
        snprintf(v->delta, sizeof(v->delta), "%c%s", s->delta_mgdl < 0 ? '-' : '+', mag);
    }
    if (have) {
        ui_fmt_ago(s->age_s, true, v->age, sizeof(v->age));
    } else {
        snprintf(v->age, sizeof(v->age), "--");
    }
    v->age_rgb = hidden && have ? COLOR_TEXT_RED : (s->age_s >= s->stale_after_s && have) ? COLOR_ORANGE : COLOR_TEXT_GRAY;
    v->band_rgb = fresh ? ui_zone_rgb(s->mgdl, &s->thresholds) : COLOR_TEXT_DIM;

    /* One banner, most urgent first. A sounding alarm outranks everything; a data problem
     * outranks a latched or snoozed alarm, because it means the number cannot be trusted. */
    char buf[40], cause[96], name[24];
    alarm_name(s, name, sizeof(name));
    if (s->alarm_active && s->alarm_kind != CYGM_ALARM_NONE) {
        banner_set(v, BK_ALARM, true, alarm_rgb(s), name, "ALARM");
    } else if (s->state == CYGM_DATA_AUTH) {
        v->banner_small = cause_line(s, cause, sizeof(cause));
        banner_set(v, BK_WARN, false, COLOR_RED, v->banner_small ? cause : "Glucose sign-in rejected", "");
    } else if (s->state == CYGM_DATA_NOT_CONFIGURED) {
        banner_set(v, BK_INFO, false, COLOR_ACCENT_BLUE, "No glucose service set up", "");
    } else if (s->state == CYGM_DATA_ERROR) {
        v->banner_small = cause_line(s, cause, sizeof(cause));
        banner_set(v, BK_WARN, false, COLOR_ORANGE,
                   v->banner_small ? cause : s->wifi_connected ? "Can't reach the glucose service" : "No Wi-Fi connection",
                   "");
    } else if (have && hidden) {
        snprintf(buf, sizeof(buf), "last %s", val);
        banner_set(v, BK_WARN, false, COLOR_RED, "No recent reading", buf);
    } else if (old) {
        banner_set(v, BK_WARN, false, COLOR_ORANGE, "No new reading", "");
    } else if (!have) {
        banner_set(v, BK_INFO, false, COLOR_ACCENT_BLUE, "Waiting for a reading", "");
    } else if (s->alarm_snoozed && s->alarm_kind != CYGM_ALARM_NONE) {
        /* The state is part of the title: a countdown on the right gave way to a long name. The
         * urgent low's silence is a pause (its hold's word), the others' a snooze. */
        const bool pause = ui_alarm_is_urgent_low(ui_alarm_presented(s->alarm_kind, s->alarm_test_of));
        snprintf(cause, sizeof(cause), "%s, %s %d min", name, pause ? "paused" : "snoozed", (s->snooze_left_s + 59) / 60);
        banner_set(v, BK_STATE, false, alarm_rgb(s), cause, "");
    } else if (s->alarm_kind != CYGM_ALARM_NONE) {
        alarm_detail(s, buf, sizeof(buf));
        if (buf[0]) {
            snprintf(cause, sizeof(cause), "%s, %s", name, buf);
        } else {
            snprintf(cause, sizeof(cause), "%s", name);
        }
        banner_set(v, BK_STATE, false, alarm_rgb(s), cause, "");
    }

    /* At night the slot keeps what says the number cannot be trusted; state, information and chips go. */
    if (s_night) {
        v->slot = v->banner && (v->banner_kind == BK_ALARM || v->banner_kind == BK_WARN) ? SLOT_BANNER : SLOT_NONE;
        return;
    }
    const ui_chip_in_t in = {
        .speaker_fault = ui_notice_speaker_fault(s), .setup_unfinished = s_chip_in.setup, .alarms = s_chip_in.alarms,
        .update = s_chip_in.update,
    };
    v->nchips = (uint8_t)ui_notice_chips(&in, v->chips, UI_CHIP_KINDS);
    if (v->banner && v->banner_kind == BK_ALARM) {
        v->slot = SLOT_BANNER;
    } else if (in.speaker_fault) {
        v->slot = SLOT_CHIPS;
    } else if (v->banner && v->banner_kind != BK_INFO) {
        v->slot = SLOT_BANNER;
    } else if (v->nchips) {
        v->slot = SLOT_CHIPS;
    } else {
        v->slot = v->banner ? SLOT_BANNER : SLOT_NONE;
    }
}

/* ---- widgets ---- */

static void layout_clock(bool h24)
{
    const lv_font_t *f = &lv_font_montserrat_28;
    const lv_coord_t hw = lv_txt_get_width("00", 2, f, 0, LV_TEXT_FLAG_NONE) + 2;
    const lv_coord_t cw = lv_txt_get_width(":", 1, f, 0, LV_TEXT_FLAG_NONE) + 4;
    lv_obj_set_pos(H.hh, CLOCK_X, CLOCK_Y);
    lv_obj_set_width(H.hh, hw);
    lv_obj_set_pos(H.colon, CLOCK_X + hw, CLOCK_Y);
    lv_obj_set_width(H.colon, cw);
    lv_obj_set_pos(H.mm, CLOCK_X + hw + cw, CLOCK_Y);
    lv_obj_set_width(H.mm, hw);
    const lv_coord_t xe = CLOCK_X + 2 * hw + cw;
    /* Baselines line up: 28 px digits sit at +25, 14 px at +13, 16 px at +15. */
    lv_obj_set_pos(H.ampm, xe + 4, CLOCK_Y + 12);
    const lv_coord_t aw = lv_txt_get_width("PM", 2, &lv_font_montserrat_14, 0, LV_TEXT_FLAG_NONE);
    const lv_coord_t dx = h24 ? xe + 12 : xe + 4 + aw + 12;
    lv_obj_set_pos(H.date, dx, CLOCK_Y + 10);
    /* The clock's target ends where the date's begins; together they cover what the one clock
     * target covered before the date became its own tap. */
    lv_obj_set_pos(H.clock_hit, 0, 0);
    lv_obj_set_size(H.clock_hit, dx - 4, UI_HIT_MIN);
    lv_obj_set_pos(H.date_hit, dx - 4, 0);
    lv_obj_set_size(H.date_hit, 104, UI_HIT_MIN);
    ui_set_hidden(H.ampm, h24);
    s_clock_layout = h24;
}

static void apply_clock(const cygm_snapshot_t *s)
{
    static const char *const WD[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const MO[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                       "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (s_clock_layout != (int)s->hour24) {
        layout_clock(s->hour24);
    }
    char hh[4] = "--", mm[4] = "--", date[24] = "";
    bool pm = false;
    if (s->time_valid) {
        const time_t local = s->now + s->utc_offset_s;
        struct tm tm;
        gmtime_r(&local, &tm);
        if (s->hour24) {
            snprintf(hh, sizeof(hh), "%02d", tm.tm_hour);
        } else {
            snprintf(hh, sizeof(hh), "%d", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12);
        }
        snprintf(mm, sizeof(mm), "%02d", tm.tm_min);
        pm = tm.tm_hour >= 12;
        if (s->date_dmy) {
            snprintf(date, sizeof(date), "%s %d %s", WD[tm.tm_wday], tm.tm_mday, MO[tm.tm_mon]);
        } else {
            snprintf(date, sizeof(date), "%s, %s %d", WD[tm.tm_wday], MO[tm.tm_mon], tm.tm_mday);
        }
    }
    const uint32_t digits = ink(COLOR_TEXT_WHITE, NIGHT_CLOCK_PCT), grey = ink(COLOR_TEXT_GRAY, NIGHT_ROW_PCT);
    ui_set_text_color(H.hh, digits);
    ui_set_text_color(H.colon, digits);
    ui_set_text_color(H.mm, digits);
    ui_set_text_color(H.ampm, grey);
    ui_set_text_color(H.date, grey);
    ui_set_text(H.hh, hh);
    ui_set_text(H.mm, mm);
    ui_set_text(H.ampm, pm ? "PM" : "AM");
    ui_set_hidden(H.ampm, s->hour24 || !s->time_valid);
    ui_set_text(H.date, date);
    if (!s->time_valid) {
        ui_set_hidden(H.colon, false);
    }
}

static lv_coord_t text_w(lv_obj_t *label)
{
    const char *t = lv_label_get_text(label);
    return lv_txt_get_width(t, strlen(t), lv_obj_get_style_text_font(label, 0), 0, LV_TEXT_FLAG_NONE);
}

static void set_pos(lv_obj_t *o, lv_coord_t x, lv_coord_t y)
{
    if (lv_obj_get_style_x(o, 0) != x || lv_obj_get_style_y(o, 0) != y) {
        lv_obj_set_pos(o, x, y);
    }
}

static lv_coord_t str_w(const char *t, const lv_font_t *f)
{
    return lv_txt_get_width(t, strlen(t), f, 0, LV_TEXT_FLAG_NONE);
}

/* Shortens buf (ASCII) with "..." until it is at most w px wide in font f. */
static void fit_text(char *buf, const lv_font_t *f, lv_coord_t w)
{
    size_t len = strlen(buf);
    if (str_w(buf, f) <= w) {
        return;
    }
    while (len > 0) {
        buf[--len] = '\0';
        while (len > 0 && buf[len - 1] == ' ') {
            buf[--len] = '\0';
        }
        char tmp[112];
        snprintf(tmp, sizeof(tmp), "%s...", buf);
        if (str_w(tmp, f) <= w) {
            snprintf(buf + len, 4, "...");
            return;
        }
    }
}

/* The alarms chip is the other chips' size less a quarter: 12 px words, 8 px insets, 20 px tall. */
static const lv_font_t *chip_font(uint8_t kind)
{
    return kind == UI_CHIP_ALARMS ? &lv_font_montserrat_12 : &lv_font_montserrat_16;
}

static lv_coord_t chip_w(uint8_t kind, const char *t)
{
    return str_w(t, chip_font(kind)) + 2 * (kind == UI_CHIP_ALARMS ? ACHIP_PAD : CHIP_PAD);
}

/* A chip's words; the alarms chip has a short form for a crowded slot. */
static const char *chip_text(uint8_t kind, bool narrow)
{
    if (kind == UI_CHIP_ALARMS) {
        return narrow ? s_chip_in.alarm_short : s_chip_in.alarm_long;
    }
    return ui_notice_chip_text((ui_chip_t)kind);
}

static lv_coord_t chips_w(const uint8_t *kind, int n, bool narrow)
{
    lv_coord_t total = 0;
    for (int i = 0; i < n; i++) {
        total += chip_w(kind[i], chip_text(kind[i], narrow)) + (i ? CHIP_GAP : 0);
    }
    return total;
}

/* The chips in the banner slot. When they do not all fit, the alarms chip takes its short words, then
 * the lowest-priority chips give way. The others run left to right from the slot's start; the alarms
 * chip is centred on the glucose card at its foot, moved right only as far as it must to clear them (or,
 * alone, the unit's tap target). */
static void apply_chips(const view_t *v)
{
    const geo_t *g = s_geo;
    uint8_t kind[UI_CHIP_KINDS];
    int n = 0;
    bool narrow = false;
    if (v->slot == SLOT_CHIPS) {
        for (int i = 0; i < v->nchips; i++) {
            kind[n++] = v->chips[i];
        }
        while (n > 0) {
            if (n <= CHIP_MAX && chips_w(kind, n, false) <= g->banner_w) {
                break;
            }
            if (n <= CHIP_MAX && chips_w(kind, n, true) <= g->banner_w) {
                narrow = true;
                break;
            }
            n--;
        }
        /* Alone, the alarms chip takes its short words rather than leave the card's centre. */
        if (n == 1 && kind[0] == UI_CHIP_ALARMS && !narrow) {
            const lv_coord_t cx = g->card_x + g->card_w / 2;
            const lv_coord_t room = 2 * LV_MIN(cx - g->achip_min_x, g->banner_x + g->banner_w - cx);
            narrow = chip_w(kind[0], s_chip_in.alarm_long) > room && chip_w(kind[0], s_chip_in.alarm_short) <= room;
        }
    }
    lv_coord_t px[UI_CHIP_KINDS] = {0}, pw[UI_CHIP_KINDS] = {0};
    lv_coord_t x = g->banner_x;
    int alarms = -1;
    for (int i = 0; i < n; i++) {
        pw[i] = chip_w(kind[i], chip_text(kind[i], narrow));
        if (kind[i] == UI_CHIP_ALARMS) {
            alarms = i;
        } else {
            px[i] = x;
            x += pw[i] + CHIP_GAP;
        }
    }
    if (alarms >= 0) {
        const lv_coord_t lo = x > g->banner_x ? x : g->achip_min_x;
        const lv_coord_t hi = g->banner_x + g->banner_w - pw[alarms];
        lv_coord_t ax = g->card_x + g->card_w / 2 - pw[alarms] / 2;
        ax = ax < lo ? lo : ax;
        px[alarms] = ax > hi ? hi : ax;
    }
    for (int i = 0; i < CHIP_MAX; i++) {
        const bool on = i < n;
        ui_set_hidden(H.chip[i], !on);
        if (!on) {
            ui_set_hidden(H.chip_hit[i], true);
            continue;
        }
        const ui_chip_t c = (ui_chip_t)kind[i];
        const char *t = chip_text(kind[i], narrow);
        const lv_coord_t w = pw[i];
        const lv_coord_t h = c == UI_CHIP_ALARMS ? ACHIP_H : INFO_H;
        const uint32_t rgb = level_rgb(ui_notice_chip_level(c));
        s_chip_kind[i] = kind[i];
        if (lv_obj_get_style_text_font(H.chip_txt[i], 0) != chip_font(kind[i])) {
            lv_obj_set_style_text_font(H.chip_txt[i], chip_font(kind[i]), 0);
        }
        ui_set_text(H.chip_txt[i], t);
        ui_set_bg(H.chip[i], rgb, 70);
        const lv_color_t edge = lv_color_hex(rgb);
        if (lv_obj_get_style_border_color(H.chip[i], 0).full != edge.full) {
            lv_obj_set_style_border_color(H.chip[i], edge, 0);
        }
        set_pos(H.chip[i], px[i], g->banner_y + (INFO_H - h) / 2);
        if (lv_obj_get_style_width(H.chip[i], 0) != w || lv_obj_get_style_height(H.chip[i], 0) != h) {
            lv_obj_set_size(H.chip[i], w, h);
        }
        ui_set_hidden(H.chip_hit[i], false);
        const lv_coord_t hw = LV_MAX(UI_HIT_MIN, w);
        set_pos(H.chip_hit[i], px[i] + w / 2 - hw / 2, g->chip_hit_y);
        if (lv_obj_get_style_width(H.chip_hit[i], 0) != hw) {
            lv_obj_set_size(H.chip_hit[i], hw, UI_HIT_MIN);
        }
    }
}

static void apply_status(const cygm_snapshot_t *s)
{
    char buf[24];
    /* The weather card carries the weather in the other arrangement; at night the card is hidden, so
     * the row carries it in both, without the icon (a coloured picture has no dim form). What of it is
     * shown is decided once, by the fit check below: toggling it here as well invalidated it on every
     * snapshot. */
    const bool wx_row = (s_layout == CYGM_HOME_CHART || s_night) && s_wx.valid;
    if (!wx_row) {
        ui_set_hidden(H.wx_temp, true);
        ui_set_hidden(H.wx_icon, true);
        ui_set_hidden(H.wx_cond, true);
    }
    if (wx_row) {
        snprintf(buf, sizeof(buf), "%d\xC2\xB0%c", s_wx.celsius ? wx_f_to_c(s_wx.temp_f) : s_wx.temp_f,
                 s_wx.celsius ? 'C' : 'F');
        ui_set_text(H.wx_temp, buf);
        ui_set_text(H.wx_cond, wx_condition_text(s_wx.condition));
        ui_set_text_color(H.wx_temp, ink(COLOR_TEXT_WHITE, NIGHT_ROW_PCT));
        ui_set_text_color(H.wx_cond, ink(COLOR_TEXT_GRAY, NIGHT_ROW_PCT));
        ui_wxicon_set(H.wx_icon, s_wx.condition, ui_wx_night(&s_wx, s));
    }
    ui_set_text_color(H.gear, ink(COLOR_TEXT_GRAY, NIGHT_ROW_PCT));
    ui_bulb_set(H.bulb, !s_night, ink(COLOR_TEXT_GRAY, NIGHT_ROW_PCT));
    /* The Wi-Fi glyph keeps its colours (red while down, amber when weak); a badge beside it names
     * what is wrong, in the state of the one status function the Wi-Fi status page uses. */
    const netui_state_t ns = s_net.state;
    uint32_t wifi_rgb = !s->wifi_connected ? COLOR_RED : s->wifi_rssi < -80 ? COLOR_ORANGE : COLOR_GREEN;
    const char *badge = "";
    const uint8_t lvl = netui_state_level(ns);
    const uint32_t badge_rgb = lvl == NETUI_LEVEL_ALERT ? COLOR_RED : lvl == NETUI_LEVEL_WARN ? COLOR_ORANGE
                                                                                             : COLOR_TEXT_GRAY;
    switch (ns) {
    case NETUI_ST_CONNECTING: badge = LV_SYMBOL_REFRESH; wifi_rgb = COLOR_RED; break;
    case NETUI_ST_NO_NETWORK: badge = LV_SYMBOL_PLUS; wifi_rgb = COLOR_RED; break;
    case NETUI_ST_WRONG_PASSWORD: badge = LV_SYMBOL_CLOSE; wifi_rgb = COLOR_RED; break;
    case NETUI_ST_NOT_FOUND: badge = "?"; wifi_rgb = COLOR_RED; break;
    case NETUI_ST_NO_INTERNET: badge = LV_SYMBOL_WARNING; wifi_rgb = COLOR_ORANGE; break;
    case NETUI_ST_LOW_MEMORY: badge = LV_SYMBOL_WARNING; break;
    case NETUI_ST_UNREACHABLE: badge = LV_SYMBOL_DOWNLOAD; break;
    case NETUI_ST_ACCOUNT: badge = LV_SYMBOL_CLOSE; break;
    default: break;
    }
    ui_set_text(H.wifi, LV_SYMBOL_WIFI);
    ui_set_text_color(H.wifi, ink(wifi_rgb, NIGHT_ROW_PCT));
    ui_set_text(H.wifi_badge, badge);
    ui_set_text_color(H.wifi_badge, ink(badge_rgb, NIGHT_ROW_PCT));
    ui_set_hidden(H.wifi_badge, !badge[0]);

    const int p = s->battery_pct;
    if (!s->battery_present) {
        ui_set_text(H.batt, LV_SYMBOL_USB);
        ui_set_text_color(H.batt, ink(COLOR_TEXT_GRAY, NIGHT_ROW_PCT));
        ui_set_hidden(H.batt_pct, true);
    } else {
        const char *sym = p < 0 ? LV_SYMBOL_BATTERY_EMPTY : p >= 90 ? LV_SYMBOL_BATTERY_FULL
                          : p >= 65 ? LV_SYMBOL_BATTERY_3 : p >= 40 ? LV_SYMBOL_BATTERY_2
                          : p >= 15 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
        snprintf(buf, sizeof(buf), "%s%s", s->charging ? LV_SYMBOL_CHARGE " " : "", sym);
        ui_set_text(H.batt, buf);
        const uint32_t rgb =
            ink(p < 0 ? COLOR_TEXT_GRAY : p <= 20 ? COLOR_RED : p <= 40 ? COLOR_ORANGE : COLOR_GREEN, NIGHT_ROW_PCT);
        ui_set_text_color(H.batt, rgb);
        ui_set_hidden(H.batt_pct, p < 0);
        if (p >= 0) {
            snprintf(buf, sizeof(buf), "%d%%", p);
            ui_set_text(H.batt_pct, buf);
            ui_set_text_color(H.batt_pct, rgb);
        }
    }

    /* Right to left on the clock's baseline. When the row would reach the date the weather gives way:
     * the condition first, then the icon, then the temperature. */
    lv_coord_t x = STATUS_RIGHT;
    if (!lv_obj_has_flag(H.batt_pct, LV_OBJ_FLAG_HIDDEN)) {
        x -= text_w(H.batt_pct);
        set_pos(H.batt_pct, x, BASE_Y - 13);
        x -= 4;
    }
    x -= text_w(H.batt);
    set_pos(H.batt, x, BASE_Y - 18);
    const lv_coord_t wifi_end = x - 10;
    x = wifi_end;
    if (badge[0]) {
        x -= text_w(H.wifi_badge);
        set_pos(H.wifi_badge, x, BASE_Y - 16);
        x -= 2;
    }
    x -= text_w(H.wifi);
    set_pos(H.wifi, x, BASE_Y - 18);
    /* 48 px square at least, centred on the glyph and its badge. */
    const lv_coord_t hw = LV_MAX(UI_HIT_MIN, wifi_end - x + 8);
    set_pos(H.wifi_hit, (x + wifi_end) / 2 - hw / 2, 0);
    if (lv_obj_get_style_width(H.wifi_hit, 0) != hw) {
        lv_obj_set_size(H.wifi_hit, hw, UI_HIT_MIN);
    }
    if (wx_row) {
        /* 8 px clear of the date and of the Wi-Fi glyph: the bulb took 48 px of this row. */
        const lv_coord_t limit = lv_obj_get_style_x(H.date, 0) + text_w(H.date) + 8;
        const lv_coord_t right = x - 8;
        const lv_coord_t tw = text_w(H.wx_temp), cw = text_w(H.wx_cond), iw = s_night ? 0 : 4 + WX_ICON;
        const bool cond_fits = right - cw - 6 - tw - iw >= limit;
        const lv_coord_t tx = cond_fits ? right - cw - 6 - tw : right - tw;
        const bool icon_fits = !s_night && tx - 4 - WX_ICON >= limit;
        ui_set_hidden(H.wx_cond, !cond_fits);
        ui_set_hidden(H.wx_icon, !icon_fits);
        ui_set_hidden(H.wx_temp, tx < limit);
        if (cond_fits) {
            set_pos(H.wx_cond, right - cw, BASE_Y - 13);
        }
        set_pos(H.wx_temp, tx, BASE_Y - 18);
        set_pos(H.wx_icon, tx - 4 - WX_ICON, BASE_Y - WX_ICON + 2);
    }
}

/* Night: the horizontal places, for a numeral num_w px wide. The arrow's box follows the numeral (its own
 * empty margin is the gap) and the two are centred as one block; the row under them is the dual-card one:
 * the unit under the numeral, the delta beside it, the age centred under the arrow. */
static void night_x(geo_t *g, lv_coord_t num_w)
{
    g->num_x = (UI_W - num_w - g->arrow_sz) / 2;
    g->arrow_x = g->num_x + num_w;
    g->delta_x = g->num_x + D_DELTA_COL;
    g->unit_x = g->num_x + 4;
    g->hit_x = g->num_x - 6;
    g->age_cx = g->arrow_x + g->arrow_sz / 2;
    g->age_min_x = g->num_x + D_AGE_COL;
}

static void apply_view(const view_t *v, bool mmol)
{
    ui_set_text(H.num, v->num);
    ui_set_text_color(H.num, v->num_rgb);
    const lv_text_decor_t decor = v->strike ? LV_TEXT_DECOR_STRIKETHROUGH : LV_TEXT_DECOR_NONE;
    if (lv_obj_get_style_text_decor(H.num, 0) != decor) {
        lv_obj_set_style_text_decor(H.num, decor, 0);
    }
    const geo_t *g = s_geo;
    const lv_coord_t w = lv_txt_get_width(v->num, strlen(v->num), g->num_font, g->num_ls, LV_TEXT_FLAG_NONE);
    const lv_coord_t ls = w > g->num_w ? g->num_ls_tight : g->num_ls;
    if (lv_obj_get_style_text_letter_space(H.num, 0) != ls) {
        lv_obj_set_style_text_letter_space(H.num, ls, 0);
    }
    if (s_night) {
        /* The block is centred on this numeral's own width, so it moves with the value. */
        night_x(&s_g, lv_txt_get_width(v->num, strlen(v->num), g->num_font, ls, LV_TEXT_FLAG_NONE));
        set_pos(H.num, g->num_x, g->num_y);
        set_pos(H.arrow, g->arrow_x, g->arrow_y);
        set_pos(H.delta, g->delta_x, g->delta_y);
        set_pos(H.unit, g->unit_x, g->unit_y);
        set_pos(H.unit_hit, g->hit_x, g->hit_y);
    }

    ui_trend_set(H.arrow, v->trend);
    ui_trend_set_ink(H.arrow, s_night ? v->num_rgb : 0);
    ui_set_text(H.delta, v->delta);
    ui_set_text_color(H.delta, ink(COLOR_TEXT_GRAY, NIGHT_INFO_PCT));
    ui_set_text(H.unit, mmol ? "mmol/L" : "mg/dL");
    ui_set_text_color(H.unit, ink(COLOR_TEXT_GRAY, NIGHT_INFO_PCT));
    ui_set_text(H.age, v->age);
    ui_set_text_color(H.age, ink(v->age_rgb, NIGHT_INFO_PCT));
    /* Centred under the arrow; a long age ("12 h 59 min ago", only ever beside "---") is kept
     * inside the card instead. */
    const lv_coord_t aw = text_w(H.age);
    lv_coord_t ax = g->age_cx - aw / 2;
    if (ax + aw > g->age_max_x) {
        ax = g->age_max_x - aw;
    }
    if (ax < g->age_min_x) {
        ax = g->age_min_x;
    }
    set_pos(H.age, ax, g->age_y);
    ui_set_bg(H.band, v->band_rgb, LV_OPA_COVER);

    const bool banner = v->slot == SLOT_BANNER;
    ui_set_hidden(H.banner, !banner);
    if (banner) {
        /* A solid red banner carries white text, which needs the darker red. */
        const uint32_t bg = v->banner_solid && v->banner_rgb == COLOR_RED ? COLOR_BTN_RED : v->banner_rgb;
        ui_set_bg(H.banner, bg, v->banner_solid ? LV_OPA_COVER : 70);
        const lv_color_t edge = lv_color_hex(bg);
        if (lv_obj_get_style_border_color(H.banner, 0).full != edge.full) {
            lv_obj_set_style_border_color(H.banner, edge, 0);
        }
        const uint32_t ink = !v->banner_solid || bg == COLOR_BTN_RED ? COLOR_TEXT_WHITE : 0x000000;
        /* The title in the largest font that holds it whole: 20 px (a reason sentence starts at
         * 14 px), then 14, then 12, cut with "..." past that. A solid alarm banner keeps 20 px. */
        const lv_coord_t inner = g->banner_w - 2 * 10;
        const lv_font_t *bf = &lv_font_montserrat_20;
        if (!v->banner_solid && (v->banner_small || str_w(v->banner_txt, bf) > inner)) {
            bf = str_w(v->banner_txt, &lv_font_montserrat_14) <= inner ? &lv_font_montserrat_14 : &lv_font_montserrat_12;
        }
        if (lv_obj_get_style_text_font(H.banner_txt, 0) != bf) {
            lv_obj_set_style_text_font(H.banner_txt, bf, 0);
        }
        char txt[sizeof(v->banner_txt) + 4];
        snprintf(txt, sizeof(txt), "%s", v->banner_txt);
        fit_text(txt, bf, inner);
        ui_set_text(H.banner_txt, txt);
        ui_set_text_color(H.banner_txt, ink);
        ui_set_text(H.banner_right, v->banner_right);
        ui_set_text_color(H.banner_right, ink);
        /* The detail on the right gives way rather than run into the main text. */
        const lv_coord_t room = g->banner_w - 2 * 10 - 12;
        ui_set_hidden(H.banner_right, text_w(H.banner_txt) + text_w(H.banner_right) > room);
    }
    apply_chips(v);
}

static void apply(const cygm_snapshot_t *s)
{
    if (!H.scr) {
        return;   /* a test card deleted the home screen; "home" rebuilds it */
    }
    const int64_t t0 = esp_timer_get_time();
    compute_view(s, &s_view);
    apply_clock(s);
    apply_status(s);
    apply_view(&s_view, s->mmol);
    ui_wxcard_update(&s_wx, s, speaker_shown());
    s_cur = *s;
    s_have = true;
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    S.applies++;
    S.apply_us_last = us;
    if (us > S.apply_us_max) {
        S.apply_us_max = us;
    }
}

static void chart_tick(bool force)
{
    if (!s_have) {
        return;
    }
    const int64_t t0 = esp_timer_get_time();
    if (ui_chart_update(&s_cur, force)) {
        const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
        S.chart_redraws++;
        S.chart_us_last = us;
        if (us > S.chart_us_max) {
            S.chart_us_max = us;
        }
    }
}

/* Reads display.night and display.night_color; true when either changed. A change of night moves the
 * widgets to the other geometry (the caller re-applies the snapshot). A cache miss keeps what was read,
 * and clears *read when read is given. */
static bool night_follow(bool *read)
{
    int32_t v;
    bool moved = false;
    const bool got_color = cygm_setting_get_i(CYGM_SETTING_DISPLAY_NIGHT_COLOR, &v);
    if (got_color && (int)v != s_night_color) {
        s_night_color = (int)v;
        moved = true;
    }
    const bool got_night = cygm_setting_get_i(CYGM_SETTING_DISPLAY_NIGHT, &v);
    if (read) {
        *read = got_color && got_night;
    }
    if (got_night && (v != 0) != s_night) {
        s_night = v != 0;
        printf("UI night %s\n", s_night ? "on" : "off");
        if (H.scr) {
            place(s_layout);   /* else build() places for it */
        }
        s_force = true;        /* the chart, shown again, redraws on the next tick */
        moved = true;
    }
    return moved;
}

/* What the home screen shows besides the snapshot: night mode, the alarms that will not sound, an
 * unfinished first run, a firmware update on offer, and the network state (with the saved count it
 * needs). A cache miss keeps what was read last. */
static void read_settings(const cygm_snapshot_t *snap)
{
    int32_t v;
    cygm_update_status_t u;
    night_follow(NULL);
    s_net = netui_net_status(snap, scr_saved_count());
    s_chip_in.alarms = scr_alarms_chip(s_chip_in.alarm_long, sizeof(s_chip_in.alarm_long), s_chip_in.alarm_short,
                                       sizeof(s_chip_in.alarm_short));
    if (cygm_setting_get_i(CYGM_SETTING_SYSTEM_SETUP_STEP, &v)) {
        s_chip_in.setup = scr_setup_chip_step() != 0;
    }
    if (scr_update_read(&u)) {
        s_chip_in.update = u.state == CYGM_UPD_AVAILABLE;
    }
}

/* The update chip should appear or go: an offer comes and goes without moving the snapshot's seq. */
static bool update_chip_moved(void)
{
    cygm_update_status_t u;
    return scr_update_read(&u) && (u.state == CYGM_UPD_AVAILABLE) != s_chip_in.update;
}

/* Returns true when the glucose value or the reading changed, i.e. a large repaint is pending. */
static bool pull(bool force)
{
    if (!force && s_have && cygm_snapshot_seq() == s_cur.seq && !update_chip_moved()) {
        return false;
    }
    cygm_snapshot_t snap;
    S.pulls++;
    if (!cygm_get_snapshot(&snap)) {
        S.pull_fail++;   /* keep drawing the previous snapshot; the next tick retries */
        return false;
    }
    /* Read on every pull rather than taken from the snapshot, so a test override is seen too. A
     * lock miss keeps the previous weather. */
    cygm_weather_t wx;
    if (cygm_get_weather(&wx)) {
        s_wx = wx;
    }
    if (s_state_override >= 0) {
        /* Console test hook ("ui state"): the fake model has no AUTH or NOT_CONFIGURED scenario. */
        snap.state = (cygm_data_state_t)s_state_override;
        if (snap.state == CYGM_DATA_NONE || snap.state == CYGM_DATA_NOT_CONFIGURED) {
            snap.have_reading = false;
        }
    }
    if (s_fault_ovr.on) {
        snap.faults = s_fault_ovr.faults;
        snap.last_reason = s_fault_ovr.reason;
        if (s_fault_ovr.wifi >= 0) {
            snap.wifi_connected = s_fault_ovr.wifi != 0;
            snap.wifi_rssi = snap.wifi_connected ? snap.wifi_rssi : 0;
        }
    }
    read_settings(&snap);
    const bool big = !s_have || snap.mgdl != s_cur.mgdl || snap.reading_time != s_cur.reading_time ||
                     snap.state != s_cur.state || snap.mmol != s_cur.mmol;
    apply(&snap);
    return big;
}

/* Height of the font's tallest digit: what the arrow is sized against. */
static lv_coord_t digit_height(const lv_font_t *f)
{
    lv_coord_t h = 0;
    for (uint32_t c = '0'; c <= '9'; c++) {
        lv_font_glyph_dsc_t d;
        if (lv_font_get_glyph_dsc(f, &d, c, 0) && (lv_coord_t)d.box_h > h) {
            h = (lv_coord_t)d.box_h;
        }
    }
    return h;
}

/* Night: the field under the status row (no card is drawn). The x places depend on the numeral's width
 * and are set by night_x() on every apply; these are for the widest numeral. */
static void geo_night(geo_t *g)
{
    g->card_x = 0;
    g->card_y = BAND_Y;
    g->card_w = UI_W;
    g->card_h = UI_H - BAND_Y;
    g->num_ls = C_NUM_LS;
    g->num_ls_tight = C_NUM_LS_TIGHT;
    g->num_w = UI_W - 2 * EDGE_INSET - g->arrow_sz;
    g->delta_font = &lv_font_montserrat_28;
    g->unit_font = &lv_font_montserrat_20;
    const lv_font_t *age_font = &lv_font_montserrat_20;   /* as created in build() */
    const lv_coord_t row_h = D_ROW_GAP + g->delta_font->line_height;
    g->num_y = BAND_Y + (UI_H - row_h - BAND_Y - g->num_font->line_height) / 2;
    g->arrow_y = g->num_y + (g->digit_h - g->arrow_sz) / 2;   /* centred on the digits */
    const lv_coord_t row_y = g->num_y + g->num_font->line_height + D_ROW_GAP;
    const lv_coord_t base = row_y + g->delta_font->line_height - g->delta_font->base_line;
    g->delta_y = row_y;
    g->delta_w = 80;
    g->delta_align = LV_TEXT_ALIGN_LEFT;
    g->unit_y = base - (g->unit_font->line_height - g->unit_font->base_line);
    g->hit_w = D_DELTA_COL - 4;
    g->hit_h = UI_HIT_MIN;
    g->hit_y = g->unit_y + g->unit_font->line_height / 2 - g->hit_h / 2;
    g->age_y = base - (age_font->line_height - age_font->base_line);
    g->age_max_x = UI_W - EDGE_INSET;
    g->banner_w = BANNER_W;
    g->banner_x = (UI_W - BANNER_W) / 2;
    g->banner_y = NIGHT_BANNER_Y;
    g->chip_hit_y = g->banner_y;   /* no chips at night */
    g->achip_min_x = g->banner_x;
    night_x(g, g->num_w);
}

static void geo_for(cygm_home_layout_t layout, bool night, geo_t *g)
{
    memset(g, 0, sizeof(*g));
    const bool dual = layout == CYGM_HOME_WEATHER && !night;
    g->card_x = dual ? DCARD_X : CARD_X;
    g->card_y = GCARD_Y;
    g->card_w = dual ? DCARD_W : CARD_W;
    g->card_h = dual ? DCARD_H : GCARD_H;
    const lv_coord_t right = g->card_x + g->card_w - EDGE_INSET;   /* one past the last usable column */
    g->num_font = dual ? &font_glucose_120 : &font_glucose_184;
    g->num_x = g->card_x + NUM_INSET;
    g->digit_h = digit_height(g->num_font);
    g->arrow_ink = (lv_coord_t)((ARROW_PCT * g->digit_h + 50) / 100);
    g->arrow_sz = (lv_coord_t)ui_trend_size_for_height(g->arrow_ink);
    if (night) {
        geo_night(g);
        return;
    }
    if (!dual) {
        g->unit_font = &lv_font_montserrat_16;
        g->num_y = C_NUM_Y;
        g->num_ls = C_NUM_LS;
        g->num_ls_tight = C_NUM_LS_TIGHT;
        g->arrow_x = right - g->arrow_sz;
        g->arrow_y = C_ARROW_Y;
        g->num_w = g->arrow_x - g->num_x;   /* the arrow's own empty margin is the gap */
        g->delta_font = &lv_font_montserrat_20;
        g->delta_x = C_DELTA_X;
        g->delta_y = INFO_Y + 3;
        g->delta_w = C_DELTA_W;
        g->delta_align = LV_TEXT_ALIGN_RIGHT;
        g->unit_x = C_DELTA_X + C_DELTA_W + 6;
        g->unit_y = INFO_Y + 6;   /* on the delta's baseline */
        /* 48 px tall, so it reaches 6 px up over the foot of the numeral; it must stop short of
         * the chart card at y 220. It covers the delta and the widest unit, and ends there so the
         * alarms chip, centred on the card in the same row, has room beside it. */
        g->hit_x = CARD_X;
        g->hit_y = CHART_Y - UI_HIT_MIN;
        g->hit_w = g->unit_x + str_w("mmol/L", g->unit_font) + 6 - CARD_X;
        g->hit_h = UI_HIT_MIN;
        g->banner_x = BANNER_X;
        g->banner_y = INFO_Y;
        g->banner_w = BANNER_W;
        g->achip_min_x = g->hit_x + g->hit_w + CHIP_GAP;
        g->age_y = g->arrow_y + g->arrow_sz + 2;   /* directly under the arrow */
        g->age_min_x = g->num_x;
    } else {
        g->delta_font = &lv_font_montserrat_28;
        g->unit_font = &lv_font_montserrat_20;
        const lv_font_t *age_font = &lv_font_montserrat_20;   /* as created in build() */
        /* Numeral, then one row (delta, unit and age share a baseline), centred between the card's
         * top and the banner. */
        const lv_coord_t block_h = g->num_font->line_height + D_ROW_GAP + g->delta_font->line_height;
        g->num_y = GCARD_Y + (D_BANNER_Y - GCARD_Y - block_h) / 2 - D_BLOCK_BIAS;
        g->num_ls = D_NUM_LS;
        g->num_ls_tight = D_NUM_LS_TIGHT;
        g->arrow_x = right - g->arrow_sz;
        g->num_w = g->arrow_x - g->num_x;
        g->arrow_y = g->num_y + (g->digit_h - g->arrow_sz) / 2;   /* centred on the digits */
        const lv_coord_t row_y = g->num_y + g->num_font->line_height + D_ROW_GAP;
        const lv_coord_t base = row_y + g->delta_font->line_height - g->delta_font->base_line;
        g->delta_x = g->num_x + D_DELTA_COL;
        g->delta_y = row_y;
        g->delta_w = 80;
        g->delta_align = LV_TEXT_ALIGN_LEFT;
        g->unit_x = g->num_x + 4;
        g->unit_y = base - (g->unit_font->line_height - g->unit_font->base_line);
        g->hit_x = g->num_x - 6;
        g->hit_w = D_DELTA_COL - 4;
        g->hit_h = UI_HIT_MIN;
        g->hit_y = g->unit_y + g->unit_font->line_height / 2 - g->hit_h / 2;
        g->banner_x = D_BANNER_X;
        g->banner_y = D_BANNER_Y;
        g->banner_w = right - D_BANNER_X;
        g->achip_min_x = D_BANNER_X;   /* the unit's target is in the row above */
        g->age_y = base - (age_font->line_height - age_font->base_line);
        g->age_min_x = g->num_x + D_AGE_COL;
    }
    g->age_cx = g->arrow_x + g->arrow_sz / 2;
    g->age_max_x = right;
    g->chip_hit_y = (dual ? D_CHART_Y : CHART_Y) - UI_HIT_MIN;
}

/* Moves the shared glucose widgets and shows the chart or the weather card, or at night neither (nor
 * the band or the glucose card). The caller re-applies the snapshot. */
static void place(cygm_home_layout_t layout)
{
    s_layout = layout == CYGM_HOME_WEATHER ? CYGM_HOME_WEATHER : CYGM_HOME_CHART;
    geo_for(s_layout, s_night, &s_g);
    const geo_t *g = &s_g;
    ui_set_hidden(H.card, s_night);
    ui_set_hidden(H.band, s_night);
    lv_obj_set_pos(H.card, g->card_x, g->card_y);
    lv_obj_set_size(H.card, g->card_w, g->card_h);
    lv_obj_set_style_text_font(H.num, g->num_font, 0);
    lv_obj_align(H.num, LV_ALIGN_TOP_LEFT, g->num_x, g->num_y);
    lv_obj_set_pos(H.arrow, g->arrow_x, g->arrow_y);
    lv_obj_set_size(H.arrow, g->arrow_sz, g->arrow_sz);
    lv_obj_set_style_text_font(H.delta, g->delta_font, 0);
    lv_obj_set_pos(H.delta, g->delta_x, g->delta_y);
    lv_obj_set_width(H.delta, g->delta_w);
    lv_obj_set_style_text_align(H.delta, g->delta_align, 0);
    lv_obj_set_style_text_font(H.unit, g->unit_font, 0);
    lv_obj_set_pos(H.unit, g->unit_x, g->unit_y);
    lv_obj_set_pos(H.unit_hit, g->hit_x, g->hit_y);
    lv_obj_set_size(H.unit_hit, g->hit_w, g->hit_h);
    lv_obj_set_pos(H.age, g->age_min_x, g->age_y);   /* apply_view() centres it under the arrow */
    lv_obj_set_pos(H.banner, g->banner_x, g->banner_y);
    lv_obj_set_size(H.banner, g->banner_w, INFO_H);
    ui_chart_set_hidden(s_night || s_dl);
    ui_dlcard_set_hidden(s_night || !s_dl);
    if (!s_night) {
        const int cy = s_layout == CYGM_HOME_WEATHER ? D_CHART_Y : CHART_Y;
        const int ch = s_layout == CYGM_HOME_WEATHER ? D_CHART_H : CHART_H;
        ui_chart_place(CARD_X, cy, CARD_W, ch);
        ui_dlcard_place(CARD_X, cy, CARD_W, ch);
    }
    ui_wxcard_set_hidden(s_night || s_layout != CYGM_HOME_WEATHER);
}

static void set_layout(cygm_home_layout_t layout)
{
    place(layout);
    s_force = true;   /* the chart, when shown again, redraws on the next tick */
    pull(true);
}

/* The 240x320 firmware's directions: left gives the glucose card the width (here the chart
 * arrangement), right brings the weather card back in from the left. */
static void swipe(lv_dir_t dir)
{
    const cygm_home_layout_t want = dir == LV_DIR_LEFT ? CYGM_HOME_CHART : CYGM_HOME_WEATHER;
    if (s_night) {
        printf("UI swipe ignored: night mode\n");
        return;
    }
    if (want == s_layout) {
        printf("UI swipe %s: %s already shown\n", dir == LV_DIR_LEFT ? "left" : "right", layout_name(want));
        return;
    }
    set_layout(want);
    const int64_t t0 = esp_timer_get_time();
    cygm_set_home_layout(want);
    printf("UI swipe %s: layout %s, persist_us=%ld\n", dir == LV_DIR_LEFT ? "left" : "right", layout_name(want),
           (long)(esp_timer_get_time() - t0));
}

static void gesture_cb(lv_event_t *e)
{
    lv_indev_t *indev = lv_event_get_indev(e);
    const lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir != LV_DIR_LEFT && dir != LV_DIR_RIGHT) {
        return;
    }
    /* A swipe is never a tap. Without this the release still sends CLICKED to the object the
     * finger started on: the chart would open the history page, the weather icon would speak. */
    lv_indev_wait_release(indev);
    swipe(dir);
}

static void poll_cb(lv_timer_t *t)
{
    (void)t;
    /* Every tick, before the return below: a page over home must be reported too (it gets the day level). */
    backlight_policy_home_shown(ui_home_active());
    if (!H.scr || lv_scr_act() != H.scr) {
        return;
    }
    S.polls++;
    /* The first-run wizard starts from here at boot (D.5), once the core has loaded the settings
     * and the source status; until then this asks again on every poll. */
    if (!s_boot_checked) {
        s_boot_checked = scr_setup_boot_check();
        if (!ui_home_active()) {
            return;
        }
    }
    /* Follows the stored choice: it may load late (NVS comes up after the screen) or be set from
     * the console. */
    const cygm_home_layout_t want = cygm_get_home_layout();
    if (want != s_layout && !s_benching) {
        set_layout(want);
        return;
    }
    /* Night follows its settings within a tick, whether or not the snapshot moved with them. */
    const uint32_t sseq = cygm_settings_seq();
    if (sseq != s_night_seq) {
        bool read = false;
        const bool moved = night_follow(&read);
        if (read) {
            s_night_seq = sseq;   /* a lock miss asks again on the next tick */
        }
        if (moved) {
            pull(true);
            return;
        }
    }
    dl_follow();
    /* The What's new card: a boot hands over from the splash without ui_show_home(), so the poll asks too. */
    ui_whatsnew_check();
    ui_wxcard_tick();
    /* Heartbeat: the colon blinks at 1 Hz while the clock is set, so a frozen screen shows. */
    if (++s_ticks % 4 == 0 && s_have && s_cur.time_valid) {
        ui_set_hidden(H.colon, (s_ticks / 4) % 2 == 1);
    }
    /* A new value repaints the numeral this frame; the chart follows on the next tick, 250 ms
     * later, so neither frame carries both. */
    if (!pull(s_force)) {
        chart_tick(s_force);
        s_force = false;
    }
}

/* While an update downloads, writes the voice bank or restarts, its card replaces the chart (by day;
 * night shows neither). */
static void dl_follow(void)
{
    cygm_update_status_t u;
    if (!scr_update_read(&u)) {
        return;
    }
    const bool want = ui_dlcard_wanted(&u);
    if (want) {
        ui_dlcard_update(&u);
    }
    if (want != s_dl) {
        s_dl = want;
        printf("UI dlcard %s (update state %u)\n", want ? "shown in the chart's place" : "gone, chart back",
               (unsigned)u.state);
        place(s_layout);
        s_force = true;   /* the chart, shown again, redraws on the next tick */
    }
}

static void clock_tap_cb(lv_event_t *e)
{
    (void)e;
    if (s_have) {
        cygm_set_hour24(!s_cur.hour24);
    }
}

static void unit_tap_cb(lv_event_t *e)
{
    (void)e;
    if (s_have) {
        cygm_set_mmol(!s_cur.mmol);
    }
}

static void date_tap_cb(lv_event_t *e)
{
    (void)e;
    if (s_have) {
        const cygm_set_err_t err = cygm_setting_set_i(CYGM_SETTING_DISPLAY_DATE_DMY, !s_cur.date_dmy);
        printf("UI date tap: day first %d%s\n", !s_cur.date_dmy, err == CYGM_SET_OK ? "" : " refused");
    }
}

static void gear_tap_cb(lv_event_t *e)
{
    (void)e;
    printf("UI gear tap: settings\n");
    scr_settings_open(NULL);
}

/* By day the brightness card; at night the bulb only ends night mode, and the poll follows the setting. */
static void bulb_tap_cb(lv_event_t *e)
{
    (void)e;
    if (s_night) {
        const cygm_set_err_t err = cygm_setting_set_i(CYGM_SETTING_DISPLAY_NIGHT, 0);
        printf("UI bulb: night off%s\n", err == CYGM_SET_OK ? "" : " refused");
    } else {
        printf("UI bulb: brightness card\n");
        kit_brightness_card();
    }
}

static void wifi_tap_cb(lv_event_t *e)
{
    (void)e;
    printf("UI Wi-Fi icon tap: %s\n", netui_state_title(s_net.state));
    scr_wifi_status_open(NULL);
}

static void chip_tap_cb(lv_event_t *e)
{
    const int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= CHIP_MAX) {
        return;
    }
    const uint8_t k = s_chip_kind[i];
    printf("UI chip %d tap: %s\n", i, lv_label_get_text(H.chip_txt[i]));
    if (k == UI_CHIP_SETUP) {
        scr_setup_resume();
    } else if (k == UI_CHIP_ALARMS) {
        scr_alarms_open(NULL);
    } else if (k == UI_CHIP_SPEAKER) {
        kit_info_card(ui_notice_speaker_help_title, ui_notice_speaker_help);
    } else if (k == UI_CHIP_UPDATE) {
        /* The settings stack the page is reached by, so Back walks System and the root. */
        scr_settings_open(NULL);
        scr_system_open(NULL);
        scr_update_open(NULL);
    }
}

static void home_delete_cb(lv_event_t *e)
{
    (void)e;
    memset(&H, 0, sizeof(H));
    ui_chart_forget();
    ui_dlcard_forget();
    ui_wxcard_forget();
    s_have = false;
    s_clock_layout = -1;
}

/* Runs after the label class, which adds line_height / 4 (36 px at 200 px) on every side for
 * glyphs that overhang their advance. These digits never do (box_w + ofs_x < adv_w for every
 * glyph in the font), and the extra area made each new value repaint the band, the arrow and
 * the top of the chart. */
static void no_ext_draw_cb(lv_event_t *e)
{
    *(lv_coord_t *)lv_event_get_param(e) = 0;
}

static lv_obj_t *hit_box(lv_obj_t *parent, int x, int y, int w, int h, lv_event_cb_t cb)
{
    lv_obj_t *o = ui_plain(parent);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, NULL);
    return o;
}

static void build(void)
{
    H.scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(H.scr);
    lv_obj_set_style_bg_color(H.scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(H.scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(H.scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(H.scr, home_delete_cb, LV_EVENT_DELETE, NULL);
    /* Swipes. Every child bubbles its gestures up to here. PRESS_LOCK keeps a swipe that starts
     * on the bare screen from being handed to a touch target it crosses, which would reset the
     * gesture and click that target on release. */
    lv_obj_add_event_cb(H.scr, gesture_cb, LV_EVENT_GESTURE, NULL);
    lv_obj_add_flag(H.scr, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_t *scr = H.scr;

    /* Status row. Hours right-aligned and minutes left-aligned in fixed widths around the colon,
     * because Montserrat digits are proportional and a blinking colon must not move them. */
    H.hh = ui_label(scr, &lv_font_montserrat_28, COLOR_TEXT_WHITE, "--");
    lv_obj_set_style_text_align(H.hh, LV_TEXT_ALIGN_RIGHT, 0);
    H.colon = ui_label(scr, &lv_font_montserrat_28, COLOR_TEXT_WHITE, ":");
    lv_obj_set_style_text_align(H.colon, LV_TEXT_ALIGN_CENTER, 0);
    H.mm = ui_label(scr, &lv_font_montserrat_28, COLOR_TEXT_WHITE, "--");
    H.ampm = ui_label(scr, &lv_font_montserrat_14, COLOR_TEXT_GRAY, "AM");
    H.date = ui_label(scr, &lv_font_montserrat_16, COLOR_TEXT_GRAY, "");
    H.clock_hit = hit_box(scr, 0, 0, 200, UI_HIT_MIN, clock_tap_cb);
    H.date_hit = hit_box(scr, 200, 0, 104, UI_HIT_MIN, date_tap_cb);

    /* Placed by apply_status(). */
    H.wx_icon = ui_wxicon_create(scr, WX_ICON, lv_color_hex(COLOR_BG));
    H.wx_temp = ui_label(scr, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "");
    H.wx_cond = ui_label(scr, &lv_font_montserrat_14, COLOR_TEXT_GRAY, "");
    H.wifi = ui_label(scr, &lv_font_montserrat_20, COLOR_GREEN, LV_SYMBOL_WIFI);
    H.wifi_badge = ui_label(scr, &lv_font_montserrat_14, COLOR_TEXT_GRAY, "");
    lv_obj_add_flag(H.wifi_badge, LV_OBJ_FLAG_HIDDEN);
    H.batt = ui_label(scr, &lv_font_montserrat_20, COLOR_GREEN, LV_SYMBOL_BATTERY_FULL);
    H.batt_pct = ui_label(scr, &lv_font_montserrat_14, COLOR_GREEN, "");
    H.wifi_hit = hit_box(scr, 0, 0, UI_HIT_MIN, UI_HIT_MIN, wifi_tap_cb);
    H.gear = ui_label(scr, &lv_font_montserrat_20, COLOR_TEXT_GRAY, LV_SYMBOL_SETTINGS);
    lv_obj_set_pos(H.gear, GEAR_X + (UI_HIT_MIN - text_w(H.gear)) / 2, BASE_Y - 18);
    H.gear_hit = hit_box(scr, GEAR_X, 0, UI_HIT_MIN, UI_HIT_MIN, gear_tap_cb);
    H.bulb = ui_bulb_create(scr, BULB_SZ);
    lv_obj_set_pos(H.bulb, BULB_X + (UI_HIT_MIN - BULB_SZ) / 2, BASE_Y - BULB_SZ + 2);
    ui_bulb_set(H.bulb, true, COLOR_TEXT_GRAY);
    H.bulb_hit = hit_box(scr, BULB_X, 0, UI_HIT_MIN, UI_HIT_MIN, bulb_tap_cb);

    H.band = ui_plain(scr);
    lv_obj_set_pos(H.band, 0, BAND_Y);
    lv_obj_set_size(H.band, UI_W, BAND_H);
    lv_obj_set_style_bg_opa(H.band, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(H.band, lv_color_hex(COLOR_TEXT_DIM), 0);

    /* Glucose card. Every widget is a screen child at absolute coordinates over the card, placed
     * for the arrangement by place(). */
    H.card = ui_plain(scr);
    ui_glass_card(H.card);

    /* Sized to its text with its left edge pinned, so a new value dirties only the old and new
     * text extents. */
    H.num = ui_label(scr, &font_glucose_184, COLOR_TEXT_DIM, "---");
    lv_obj_add_event_cb(H.num, no_ext_draw_cb, LV_EVENT_REFR_EXT_DRAW_SIZE, NULL);

    H.arrow = ui_trend_create(scr, GALLERY_ARROW);
    H.delta = ui_label(scr, &lv_font_montserrat_28, COLOR_TEXT_GRAY, "");
    H.unit = ui_label(scr, &lv_font_montserrat_16, COLOR_TEXT_GRAY, "mg/dL");
    H.unit_hit = hit_box(scr, 0, 0, UI_HIT_MIN, UI_HIT_MIN, unit_tap_cb);

    H.age = ui_label(scr, &lv_font_montserrat_20, COLOR_TEXT_GRAY, "--");

    H.banner = ui_plain(scr);
    lv_obj_set_style_radius(H.banner, 6, 0);
    lv_obj_set_style_border_width(H.banner, 1, 0);
    lv_obj_set_style_bg_opa(H.banner, LV_OPA_COVER, 0);
    H.banner_txt = ui_label(H.banner, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "");
    lv_obj_align(H.banner_txt, LV_ALIGN_LEFT_MID, 10, 0);
    H.banner_right = ui_label(H.banner, &lv_font_montserrat_16, COLOR_TEXT_WHITE, "");
    lv_obj_align(H.banner_right, LV_ALIGN_RIGHT_MID, -10, 0);
    lv_obj_add_flag(H.banner, LV_OBJ_FLAG_HIDDEN);

    /* Chips share the banner's slot and look; a tappable chip has its own 48 px target. */
    for (int i = 0; i < CHIP_MAX; i++) {
        H.chip[i] = ui_plain(scr);
        lv_obj_set_style_radius(H.chip[i], 6, 0);
        lv_obj_set_style_border_width(H.chip[i], 1, 0);
        lv_obj_set_style_bg_opa(H.chip[i], LV_OPA_COVER, 0);
        lv_obj_set_size(H.chip[i], UI_HIT_MIN, INFO_H);
        H.chip_txt[i] = ui_label(H.chip[i], &lv_font_montserrat_16, COLOR_TEXT_WHITE, "");
        lv_obj_center(H.chip_txt[i]);
        lv_obj_add_flag(H.chip[i], LV_OBJ_FLAG_HIDDEN);
        H.chip_hit[i] = ui_plain(scr);
        lv_obj_set_size(H.chip_hit[i], UI_HIT_MIN, UI_HIT_MIN);
        lv_obj_add_flag(H.chip_hit[i], LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(H.chip_hit[i], chip_tap_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    ui_chart_create(scr, CARD_X, CHART_Y, CARD_W, CHART_H);
    ui_dlcard_create(scr, CARD_X, CHART_Y, CARD_W, CHART_H);
    ui_wxcard_create(scr, WCARD_X, GCARD_Y, WCARD_W, DCARD_H);
    s_clock_layout = -1;
    place(cygm_get_home_layout());
}

bool ui_home_active(void)
{
    return H.scr && lv_scr_act() == H.scr;
}

void ui_home_refresh(void)
{
    s_force = true;
}

void ui_show_home(void)
{
    testcard_markers_show(false);
    if (!H.scr) {
        build();
    }
    lv_obj_t *old = lv_scr_act();
    if (old != H.scr) {
        if (ui_splash_active()) {
            ui_splash_finish(H.scr);   /* the splash loads home and deletes itself */
            return;
        }
        lv_scr_load(H.scr);
        if (old) {
            if (old == s_gallery) {
                s_gallery = NULL;
            }
            lv_obj_del(old);
        }
    }
    pull(true);
    chart_tick(true);
    ui_whatsnew_check();
}

void ui_start(void)
{
    if (!ui_lock(2000)) {
        printf("UI start: LVGL lock not obtained, home screen not built\n");
        return;
    }
    ui_show_home();
    if (!s_timer) {
        s_timer = lv_timer_create(poll_cb, POLL_MS, NULL);
    }
    ui_alarm_start();
    ui_orient_start();
    ui_unlock();
    printf("UI home screen up\n");
}

/* ---- console ---- */

static void show_gallery(void)
{
    static const cygm_trend_t all[10] = {
        CYGM_TREND_DOUBLE_UP, CYGM_TREND_SINGLE_UP, CYGM_TREND_FORTY_FIVE_UP, CYGM_TREND_FLAT,
        CYGM_TREND_FORTY_FIVE_DOWN, CYGM_TREND_SINGLE_DOWN, CYGM_TREND_DOUBLE_DOWN, CYGM_TREND_NOT_COMPUTABLE,
        CYGM_TREND_RATE_OUT_OF_RANGE, CYGM_TREND_NONE,
    };
    lv_obj_t *g = lv_obj_create(NULL);
    lv_obj_remove_style_all(g);
    lv_obj_set_style_bg_color(g, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(g, LV_OPA_COVER, 0);
    lv_obj_clear_flag(g, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *card = ui_plain(g);
    lv_obj_set_pos(card, CARD_X, 4);
    lv_obj_set_size(card, CARD_W, UI_H - 8);
    ui_glass_card(card);
    lv_obj_t *t = ui_label(g, &lv_font_montserrat_14, COLOR_TEXT_GRAY, "Trend arrows at 80 px, every trend value");
    lv_obj_set_pos(t, 12, 10);
    for (int i = 0; i < 10; i++) {
        const int col = i % 5, row = i / 5;
        const int x = 16 + col * 92, y = 40 + row * 138;
        lv_obj_t *a = ui_trend_create(g, GALLERY_ARROW);
        lv_obj_set_pos(a, x, y);
        ui_trend_set(a, all[i]);
        lv_obj_t *l = ui_label(g, &lv_font_montserrat_14, COLOR_TEXT_WHITE, ui_trend_name(all[i]));
        lv_obj_set_width(l, 92);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(l, x - 6, y + GALLERY_ARROW + 6);
    }
    testcard_markers_show(false);
    lv_obj_t *old = lv_scr_act();
    lv_scr_load(g);
    if (old && old != H.scr) {
        lv_obj_del(old);
    }
    s_gallery = g;
}

static void print_hit(const char *name, lv_obj_t *o)
{
    if (!o) {
        return;
    }
    lv_area_t a;
    lv_obj_get_click_area(o, &a);
    /* The same search a press runs: centre and the four corners 2 px in must land on `o`. */
    const lv_point_t pts[5] = {
        {(lv_coord_t)((a.x1 + a.x2) / 2), (lv_coord_t)((a.y1 + a.y2) / 2)},
        {(lv_coord_t)(a.x1 + 2), (lv_coord_t)(a.y1 + 2)}, {(lv_coord_t)(a.x2 - 2), (lv_coord_t)(a.y1 + 2)},
        {(lv_coord_t)(a.x1 + 2), (lv_coord_t)(a.y2 - 2)}, {(lv_coord_t)(a.x2 - 2), (lv_coord_t)(a.y2 - 2)},
    };
    int self = 0;
    for (int i = 0; i < 5; i++) {
        lv_point_t p = pts[i];
        self += lv_indev_search_obj(lv_scr_act(), &p) == o;
    }
    printf("UIHIT %s x=%d y=%d w=%d h=%d clickable=%d probes_on_target=%d/5\n", name, a.x1, a.y1,
           lv_area_get_width(&a), lv_area_get_height(&a), lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE) ? 1 : 0, self);
}

static void print_status(void)
{
    int pts = 0, slots = 0;
    ui_chart_counts(&pts, &slots);
    printf("UI screen=%s layout=%s stored=%s seq=%lu state=%s num=\"%s\" num_rgb=%06lX strike=%d trend=\"%s\" "
           "delta=\"%s\" age=\"%s\" band=%06lX banner=%d%s \"%s\" \"%s\" chart=%dh points=%d slots=%d\n",
           ui_home_active() ? "home" : (s_gallery && lv_scr_act() == s_gallery) ? "arrows" : "other",
           layout_name(s_layout), layout_name(cygm_get_home_layout()), (unsigned long)s_cur.seq,
           state_name(s_cur.state), s_view.num, (unsigned long)s_view.num_rgb, s_view.strike,
           ui_trend_name(s_view.trend), s_view.delta, s_view.age, (unsigned long)s_view.band_rgb, s_view.banner,
           s_view.banner_solid ? " solid" : "", s_view.banner_txt, s_view.banner_right, ui_chart_hours(), pts, slots);
    ui_dlcard_print();
    if (H.scr) {
        const geo_t *g = s_geo;
        printf("UI-GEO layout=%s%s digit_h=%d arrow_ink=%d (%d%%) arrow=%dx%d at (%d,%d) num_x=%d num_y=%d num_w=%d "
               "age_cx=%d age_y=%d age_x=%d\n",
               layout_name(s_layout), s_night ? " night" : "", g->digit_h, ui_trend_ink_height(g->arrow_sz), ARROW_PCT,
               g->arrow_sz, g->arrow_sz, g->arrow_x, g->arrow_y, g->num_x, g->num_y, g->num_w, g->age_cx, g->age_y,
               (int)lv_obj_get_style_x(H.age, 0));
        printf("UI-STATUS weather=%d wmo=%d cond=%d celsius=%d sunrise=%ld sunset=%ld night=%d temp=\"%s\" "
               "cond=\"%s\" row_shown=%d cond_shown=%d wifi=%d rssi=%d battery=%d pct=%d charging=%d voice=%d%s\n",
               s_wx.valid, s_wx.wmo_code, s_wx.condition, s_wx.celsius, (long)s_wx.sunrise, (long)s_wx.sunset,
               ui_wx_night(&s_wx, &s_cur), lv_label_get_text(H.wx_temp), lv_label_get_text(H.wx_cond),
               !lv_obj_has_flag(H.wx_temp, LV_OBJ_FLAG_HIDDEN), !lv_obj_has_flag(H.wx_cond, LV_OBJ_FLAG_HIDDEN),
               s_cur.wifi_connected, s_cur.wifi_rssi, s_cur.battery_present, s_cur.battery_pct, s_cur.charging,
               speaker_shown(), s_voice >= 0 ? " (forced)" : "");
        ui_wxcard_print();
        static const char *const slot[] = {"none", "banner", "chips"};
        const char *ct[CHIP_MAX];
        for (int i = 0; i < CHIP_MAX; i++) {
            ct[i] = lv_obj_has_flag(H.chip[i], LV_OBJ_FLAG_HIDDEN) ? "" : lv_label_get_text(H.chip_txt[i]);
        }
        printf("UI-NOTICE net=\"%s\" badge=%d slot=%s chips=\"%s\" \"%s\" \"%s\" faults=0x%03lx reason=%u speaker_ok=%d "
               "setup_chip_step=%d date_dmy=%d chart=%dh%s\n",
               netui_state_title(s_net.state), !lv_obj_has_flag(H.wifi_badge, LV_OBJ_FLAG_HIDDEN),
               slot[s_view.slot < 3 ? s_view.slot : 0], ct[0], ct[1], ct[2], (unsigned long)s_cur.faults,
               (unsigned)s_cur.last_reason, s_cur.speaker_ok, scr_setup_chip_step(), s_cur.date_dmy, ui_chart_hours(),
               s_fault_ovr.on ? " (faults forced)" : "");
    }
    printf("UI-STATS polls=%lu pulls=%lu pull_fail=%lu applies=%lu apply_us_last=%lu apply_us_max=%lu "
           "chart_redraws=%lu chart_us_last=%lu chart_us_max=%lu\n",
           (unsigned long)S.polls, (unsigned long)S.pulls, (unsigned long)S.pull_fail, (unsigned long)S.applies,
           (unsigned long)S.apply_us_last, (unsigned long)S.apply_us_max, (unsigned long)S.chart_redraws,
           (unsigned long)S.chart_us_last, (unsigned long)S.chart_us_max);
}

/* ---- render cost of single updates ---- */

static uint32_t dirty_px(int *areas)
{
    lv_disp_t *d = lv_disp_get_default();
    lv_obj_update_layout(lv_scr_act());
    uint32_t px = 0;
    for (int i = 0; i < d->inv_p; i++) {
        if (!d->inv_area_joined[i]) {
            px += lv_area_get_size(&d->inv_areas[i]);
        }
    }
    *areas = d->inv_p;
    return px;
}

typedef void (*bench_fn_t)(int arg);

static void b_clock(int a) { (void)a; s_cur.now += 60; apply_clock(&s_cur); }
static void b_colon(int a) { (void)a; ui_set_hidden(H.colon, !lv_obj_has_flag(H.colon, LV_OBJ_FLAG_HIDDEN)); }
static void b_age(int a)
{
    (void)a;
    s_cur.age_s += 60;
    compute_view(&s_cur, &s_view);
    apply_view(&s_view, s_cur.mmol);
}
static void b_reading(int a)
{
    (void)a;
    s_cur.mgdl += 1;
    s_cur.delta_mgdl = 1;
    s_cur.age_s = 5;
    s_cur.reading_time += 300;
    compute_view(&s_cur, &s_view);
    apply_view(&s_view, s_cur.mmol);
}
/* Both halves in one frame, as they would be without the one-tick deferral. */
static void b_reading_chart(int a)
{
    b_reading(a);
    ui_chart_update(&s_cur, true);
}
static void b_value(int a)
{
    (void)a;
    s_cur.mgdl += 1;
    compute_view(&s_cur, &s_view);
    apply_view(&s_view, s_cur.mmol);
}
static void b_chart(int a) { (void)a; ui_chart_update(&s_cur, true); }
static void b_full(int a) { (void)a; lv_obj_invalidate(lv_scr_act()); }
/* An arrangement switch as a swipe makes it, chart included, without storing the choice. */
static void b_layout(int a)
{
    const cygm_snapshot_t s = s_cur;
    place((cygm_home_layout_t)a);
    apply(&s);
    ui_chart_update(&s_cur, true);
}
/* A new forecast: the next condition and one degree more. The next pull restores the real one. */
static void b_wx(int a)
{
    (void)a;
    s_wx.temp_f += 1;
    s_wx.condition = (s_wx.condition + 1) % (WX_FREEZING_RAIN + 1);
    apply_status(&s_cur);
    ui_wxcard_update(&s_wx, &s_cur, speaker_shown());
}
static void b_speak(int a) { (void)a; ui_wxcard_flash(); }
static lv_area_t s_probe;
static void b_area(int a) { (void)a; lv_obj_invalidate_area(lv_scr_act(), &s_probe); }
#if CONFIG_CYGM_MODEL_FAKE
static void b_scenario(int a)
{
    cygm_fake_scenario(a);
    pull(true);
    chart_tick(true);
}
#endif

static void bench_one(const char *name, bench_fn_t fn, int arg)
{
    if (!ui_lock(1000)) {
        printf("UIBENCH %s lock not obtained\n", name);
        return;
    }
    if (!ui_home_active()) {
        ui_unlock();
        printf("UIBENCH %s skipped: home screen not active\n", name);
        return;
    }
    lv_refr_now(NULL);
    panel_stats_t st;
    panel_stats_take(&st, true);
    const int64_t t0 = esp_timer_get_time();
    fn(arg);
    const int64_t t1 = esp_timer_get_time();
    int areas = 0;
    const uint32_t px = dirty_px(&areas);
    lv_refr_now(NULL);
    const int64_t t2 = esp_timer_get_time();
    ui_unlock();
    panel_stats_take(&st, true);
    printf("UIBENCH %-12s update_us=%5ld dirty_px=%6lu areas=%2d render_us=%6lu refr_now_us=%6ld lv_wait_us=%5lu\n",
           name, (long)(t1 - t0), (unsigned long)px, areas, (unsigned long)st.render_max_us, (long)(t2 - t1),
           (unsigned long)st.lv_wait_max_us);
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(30));
}

static void run_bench(void)
{
    static const struct { const char *name; bench_fn_t fn; } plain[] = {
        {"colon", b_colon}, {"clock", b_clock}, {"age", b_age}, {"value", b_value}, {"reading", b_reading},
        {"chart", b_chart}, {"reading+chart", b_reading_chart}, {"wx", b_wx}, {"full", b_full},
    };
    const cygm_home_layout_t home = s_layout;
    const cygm_home_layout_t other = home == CYGM_HOME_WEATHER ? CYGM_HOME_CHART : CYGM_HOME_WEATHER;
    printf("UIBENCH layout=%s\n", layout_name(home));
    s_benching = true;
    for (int r = 0; r < 3; r++) {
        for (size_t i = 0; i < sizeof(plain) / sizeof(plain[0]); i++) {
            bench_one(plain[i].name, plain[i].fn, 0);
        }
        if (home == CYGM_HOME_WEATHER) {
            bench_one("speak_on", b_speak, 0);
        }
        /* Out and straight back, so every other row runs in the arrangement it names. */
        bench_one(home == CYGM_HOME_WEATHER ? "to_chart" : "to_weather", b_layout, other);
        bench_one(home == CYGM_HOME_WEATHER ? "to_weather" : "to_chart", b_layout, home);
    }
#if CONFIG_CYGM_MODEL_FAKE
    char name[16];
    for (int i = 1; i <= 10; i++) {
        snprintf(name, sizeof(name), "scenario->%d", i % 10);
        bench_one(name, b_scenario, i % 10);
    }
    printf("UIBENCH done; the fake model is left on scenario 0\n");
#endif
    if (ui_lock(1000)) {
        s_force = true;
        ui_unlock();
    }
    s_benching = false;
}

void ui_console(const char *args)
{
    while (*args == ' ') {
        args++;
    }
    char sub[12] = {0};
    int n = 0;
    while (args[n] && args[n] != ' ' && n < (int)sizeof(sub) - 1) {
        sub[n] = args[n];
        n++;
    }
    const char *rest = args + n;
    while (*rest == ' ') {
        rest++;
    }
    const int val = atoi(rest);

    if (!strcmp(sub, "mmol")) {
        cygm_set_mmol(val != 0);
        printf("UI mmol=%d requested\n", val != 0);
        return;
    }
    if (!strcmp(sub, "h24")) {
        cygm_set_hour24(val != 0);
        printf("UI hour24=%d requested\n", val != 0);
        return;
    }
    if (!strcmp(sub, "bench")) {
        run_bench();
        return;
    }
    if (!strcmp(sub, "inv")) {
        /* Render cost of one screen rectangle: "ui inv x y w h". */
        int x = 0, y = 0, w = UI_W, h = UI_H;
        sscanf(rest, "%d %d %d %d", &x, &y, &w, &h);
        s_probe = (lv_area_t){(lv_coord_t)x, (lv_coord_t)y, (lv_coord_t)(x + w - 1), (lv_coord_t)(y + h - 1)};
        bench_one("area", b_area, 0);
        return;
    }
    if (!ui_lock(1000)) {
        printf("UI LVGL lock not obtained\n");
        return;
    }
    if (!strcmp(sub, "home")) {
        ui_show_home();
    } else if (!strcmp(sub, "splash")) {
        /* The boot splash again, for a screenshot: it replaces the active screen; `ui home` ends it
         * after its dwell, through the hand-off, and home is rebuilt on the way. */
        ui_splash_show();
    } else if (!strcmp(sub, "arrows")) {
        show_gallery();
    } else if (!strcmp(sub, "tap")) {
        /* Runs a target's click handler, as a press there would (no finger, no indev). A hidden
         * target gets nothing, as a finger could not reach it. */
        lv_obj_t *o = !strcmp(rest, "clock") ? H.clock_hit : !strcmp(rest, "unit") ? H.unit_hit
                      : !strcmp(rest, "chart") ? ui_chart_card() : !strcmp(rest, "speak") ? ui_wxcard_hit()
                      : !strcmp(rest, "date") ? H.date_hit : !strcmp(rest, "gear") ? H.gear_hit
                      : !strcmp(rest, "wifi") ? H.wifi_hit : !strcmp(rest, "bulb") ? H.bulb_hit
                      : !strcmp(rest, "chip0") ? H.chip_hit[0]
                      : !strcmp(rest, "chip1") ? H.chip_hit[1] : !strcmp(rest, "chip2") ? H.chip_hit[2] : NULL;
        if (!o) {
            printf("usage: ui tap clock|date|unit|chart|speak|gear|wifi|bulb|chip0|chip1|chip2\n");
        } else if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
            printf("UI tap %s not sent: target hidden in this arrangement or state\n", rest);
        } else {
            lv_event_send(o, LV_EVENT_CLICKED, NULL);
            printf("UI tap %s sent\n", rest);
        }
    } else if (!strcmp(sub, "swipe")) {
        /* The gesture handler's action, without a finger. */
        if (!strcmp(rest, "left") || !strcmp(rest, "right")) {
            swipe(!strcmp(rest, "left") ? LV_DIR_LEFT : LV_DIR_RIGHT);
        } else {
            printf("usage: ui swipe left|right\n");
        }
    } else if (!strcmp(sub, "voice")) {
        /* Shows or hides the speaker glyph whatever cygm_voice_available() says ("auto" undoes). */
        s_voice = !strcmp(rest, "auto") ? -1 : (val != 0);
        s_force = true;
        pull(true);
    } else if (!strcmp(sub, "state")) {
        s_state_override = (*rest >= '0' && *rest <= '5') ? val : -1;
        printf("UI state override %s\n", s_state_override < 0 ? "off" : state_name((cygm_data_state_t)val));
        s_force = true;
        pull(true);
    } else if (!strcmp(sub, "range")) {
        ui_chart_set_range(val);
        chart_tick(false);
    } else if (!strcmp(sub, "history")) {
        /* "ui history [1|3|6|12|24]" opens the history page (at the chart's range when no hours are given) or
         * shows that range on it when it is open; "ui history close" closes it. "ui history days" opens it in day
         * mode at today, "ui history day <YYYYMMDD>" at that day, "ui history live" returns to the range it had.
         * Each prints the page's status. */
        long day = 0;
        if (!strcmp(rest, "close")) {
            printf("UI history close: %s\n", scr_history_close() ? "closed" : "not open");
        } else if (!*rest) {
            if (!scr_history_hours()) {
                scr_history_open(ui_chart_hours());
            }
        } else if (!strcmp(rest, "days") || (sscanf(rest, "day %ld", &day) == 1 && day > 0)) {
            if (!scr_history_hours()) {
                scr_history_open(ui_chart_hours());
            }
            printf("UI history day %ld: %s\n", day, scr_history_day((int32_t)day) ? "shown" : "refused");
        } else if (!strcmp(rest, "live")) {
            printf("UI history live: %s\n", scr_history_live() ? "back to the range" : "not in day mode");
        } else if (val == 1 || val == 3 || val == 6 || val == 12 || val == 24) {
            scr_history_open(val);
        } else {
            printf("usage: ui history [1|3|6|12|24|close|days|day <YYYYMMDD>|live]\n");
        }
        scr_history_print();
    } else if (!strcmp(sub, "faults")) {
        /* "ui faults <hex> [reason] [wifi 0|1]" forces the notice inputs; "ui faults off" undoes. */
        if (!strcmp(rest, "off") || !*rest) {
            s_fault_ovr.on = false;
        } else {
            unsigned f = 0, r = 0;
            int w = -1;
            const int got = sscanf(rest, "%x %u %d", &f, &r, &w);
            s_fault_ovr.on = got >= 1;
            s_fault_ovr.faults = f;
            s_fault_ovr.reason = (uint16_t)r;
            s_fault_ovr.wifi = got >= 3 ? (w != 0) : -1;
        }
        printf("UI faults override %s faults=0x%03lx reason=%u wifi=%d\n", s_fault_ovr.on ? "on" : "off",
               (unsigned long)s_fault_ovr.faults, (unsigned)s_fault_ovr.reason, s_fault_ovr.wifi);
        s_force = true;
        pull(true);
    } else if (!strcmp(sub, "night")) {
        /* "ui night on|off" writes display.night (the poll follows it); "ui night" prints what is shown. */
        if (!strcmp(rest, "on") || !strcmp(rest, "off")) {
            const cygm_set_err_t err = cygm_setting_set_i(CYGM_SETTING_DISPLAY_NIGHT, !strcmp(rest, "on"));
            printf("UI night %s requested%s\n", rest, err == CYGM_SET_OK ? "" : " (refused)");
        } else if (*rest) {
            printf("usage: ui night [on|off]\n");
        } else if (H.scr) {
            const geo_t *g = s_geo;
            static const char *const col[NIGHT_COLOR_KINDS] = {"zone", "red", "amber", "green", "blue", "white"};
            printf("UI-NIGHT night=%d color=%d (%s) num_rgb=%06lX num=(%d,%d) num_w=%d arrow=%dx%d at (%d,%d) "
                   "delta=(%d,%d) unit=(%d,%d) unit_hit=(%d,%d %dx%d) age=(%d,%d) banner=(%d,%d %dx%d) shown=%d\n",
                   s_night, s_night_color, s_night_color >= 0 && s_night_color < NIGHT_COLOR_KINDS ? col[s_night_color] : "?",
                   (unsigned long)s_view.num_rgb, (int)lv_obj_get_style_x(H.num, 0), (int)lv_obj_get_style_y(H.num, 0),
                   (int)lv_obj_get_width(H.num), g->arrow_sz, g->arrow_sz, (int)lv_obj_get_style_x(H.arrow, 0),
                   (int)lv_obj_get_style_y(H.arrow, 0), (int)lv_obj_get_style_x(H.delta, 0),
                   (int)lv_obj_get_style_y(H.delta, 0), (int)lv_obj_get_style_x(H.unit, 0),
                   (int)lv_obj_get_style_y(H.unit, 0), (int)lv_obj_get_style_x(H.unit_hit, 0),
                   (int)lv_obj_get_style_y(H.unit_hit, 0), (int)lv_obj_get_style_width(H.unit_hit, 0),
                   (int)lv_obj_get_style_height(H.unit_hit, 0), (int)lv_obj_get_style_x(H.age, 0),
                   (int)lv_obj_get_style_y(H.age, 0), g->banner_x, g->banner_y, g->banner_w, INFO_H,
                   !lv_obj_has_flag(H.banner, LV_OBJ_FLAG_HIDDEN));
        }
    } else if (!strcmp(sub, "bulb")) {
        if (H.scr) {
            printf("UI-BULB lit=%d rgb=%06lX night=%d\n", ui_bulb_lit(H.bulb), (unsigned long)ui_bulb_rgb(H.bulb), s_night);
            print_hit("bulb_brightness", H.bulb_hit);
        }
    } else if (!strcmp(sub, "bright")) {
        kit_brightness_card();
    } else if (!strcmp(sub, "hits")) {
        print_hit("clock_toggle_12_24h", H.clock_hit);
        print_hit("date_order_toggle", H.date_hit);
        print_hit("unit_toggle_mgdl_mmol", H.unit_hit);
        if (!s_night) {
            print_hit("chart_open_history", ui_chart_card());
        }
        print_hit("settings_gear", H.gear_hit);
        print_hit("bulb_brightness", H.bulb_hit);
        print_hit("wifi_status", H.wifi_hit);
        if (s_layout == CYGM_HOME_WEATHER && !s_night) {
            print_hit("weather_speak", ui_wxcard_hit());
        }
        for (int i = 0; i < CHIP_MAX; i++) {
            if (H.chip_hit[i] && !lv_obj_has_flag(H.chip_hit[i], LV_OBJ_FLAG_HIDDEN)) {
                char name[16];
                snprintf(name, sizeof(name), "chip%d", i);
                print_hit(name, H.chip_hit[i]);
            }
        }
    } else if (!strcmp(sub, "reset")) {
        memset(&S, 0, sizeof(S));
    } else if (sub[0] && strcmp(sub, "stats")) {
        printf("usage: ui [stats|reset|home|arrows|range <0-3>|history [1|3|6|12|24|close|days|day <YYYYMMDD>|live]|hits|"
               "night [on|off]|bulb|bright|tap clock|date|unit|chart|speak|gear|wifi|bulb|chip<n>|"
               "swipe left|right|voice 0|1|auto|bench|inv x y w h|state <0-5>|off|faults <hex> [reason] [wifi]|off|"
               "mmol 0|1|h24 0|1]\n");
    }
    print_status();
    ui_unlock();
}
