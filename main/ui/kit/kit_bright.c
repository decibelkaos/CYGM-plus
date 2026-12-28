/*
 * The brightness card (W16 NIGHT): a modal over the home screen, opened by the bulb in its status row. A
 * glass card 420 px wide, centred: the title, the day level as a slider across the card with its value at
 * the right (the panel follows the finger; display.brightness is written once, on release), the Night mode
 * row with its switch (display.night; the card closes and the home screen changes under it), and Close.
 *
 * Like a kit row it shows the settings cache, never its own idea: a refused value snaps back. The kit timer
 * runs only under a page, so the card has a 250 ms timer of its own, freed with the card.
 */
#include <stdio.h>
#include <string.h>

#include "backlight_policy.h"
#include "kit_internal.h"
#include "ui_kit.h"

#define CARD_W         420
#define CARD_PAD       16
#define CARD_GAP       10
#define VALUE_W        64                     /* "100%" in Montserrat 20, right-aligned */
#define SLIDER_W       (CARD_W - 2 * CARD_PAD - VALUE_W - 8)
#define SLIDER_TRACK_H 10                     /* the kit's slider look (kit_rows.c) */
#define SLIDER_KNOB    (SLIDER_TRACK_H + 4)
#define SLIDER_INSET   (SLIDER_KNOB / 2)
#define SWITCH_W       64
#define SWITCH_H       32
#define NIGHT_ROW_H    62
#define TICK_MS        250
#define DROP_HOLD_MS   1000                   /* the dropped value shows this long at most */

static struct {
    lv_obj_t *card, *band, *ind, *knob, *value, *sw;
    lv_timer_t *timer;
    uint32_t gen;                             /* the modal's generation, for kit_modal_close_later() */
    bool seen;
    uint32_t seen_seq;
    int32_t cur;                              /* display.brightness as last read */
    int32_t lo, hi, step;
    bool dragging, dropped, closing;
    int32_t drag_v;
    uint32_t drop_t, drop_seq;
} B;

static void show_level(int32_t v)
{
    const int32_t span = SLIDER_W - 2 * SLIDER_INSET;
    const int32_t range = B.hi - B.lo;
    int32_t px = range > 0 ? (v - B.lo) * span / range : 0;
    px = px < 0 ? 0 : px > span ? span : px;
    const lv_coord_t iw = (lv_coord_t)(px + SLIDER_INSET);
    if (lv_obj_get_width(B.ind) != iw) {
        lv_obj_set_width(B.ind, iw);
    }
    if (lv_obj_get_x(B.knob) != (lv_coord_t)px) {
        lv_obj_set_x(B.knob, (lv_coord_t)px);
    }
    char buf[12];   /* "100%"; any int fits */
    snprintf(buf, sizeof(buf), "%d%%", (int)v);
    ui_set_text(B.value, buf);
}

static void set_checked(lv_obj_t *o, bool on)
{
    if (lv_obj_has_state(o, LV_STATE_CHECKED) != on) {
        if (on) {
            lv_obj_add_state(o, LV_STATE_CHECKED);
        } else {
            lv_obj_clear_state(o, LV_STATE_CHECKED);
        }
    }
}

/* Re-reads both settings when the cache moved (or always when force is set). */
static void refresh(bool force)
{
    const uint32_t seq = cygm_settings_seq();
    if (!force && B.seen && seq == B.seen_seq && !B.dropped) {
        return;
    }
    int32_t v;
    if (cygm_setting_get_i(CYGM_SETTING_DISPLAY_NIGHT, &v)) {
        set_checked(B.sw, v != 0);
    }
    if (!cygm_setting_get_i(CYGM_SETTING_DISPLAY_BRIGHTNESS, &v)) {
        return;   /* lock miss: keep what is shown, the next tick retries */
    }
    B.seen = true;
    B.seen_seq = seq;
    B.cur = v;
    if (B.dragging) {
        return;   /* the finger's value shows until it is written */
    }
    if (B.dropped) {
        if (seq == B.drop_seq && lv_tick_elaps(B.drop_t) < DROP_HOLD_MS) {
            return;   /* the cache has not caught up with the release yet */
        }
        B.dropped = false;
    }
    show_level(v);
}

static void tick_cb(lv_timer_t *t)
{
    (void)t;
    if (B.card) {
        refresh(false);
    }
}

static int32_t level_at(lv_coord_t x)
{
    lv_area_t a;
    lv_obj_get_coords(B.band, &a);
    const int32_t span = SLIDER_W - 2 * SLIDER_INSET;
    int32_t rel = x - (a.x1 + SLIDER_INSET);
    rel = rel < 0 ? 0 : rel > span ? span : rel;
    int32_t v = B.lo + (rel * (B.hi - B.lo) + span / 2) / span;
    v = B.lo + ((v - B.lo + B.step / 2) / B.step) * B.step;
    return v > B.hi ? B.hi : v;
}

static void slider_cb(lv_event_t *e)
{
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
        lv_point_t p;
        lv_indev_get_point(lv_indev_get_act(), &p);
        const int32_t v = level_at(p.x);
        if (!B.dragging || v != B.drag_v) {
            B.dragging = true;
            B.drag_v = v;
            show_level(v);
            backlight_policy_preview((int)v);
        }
    } else if (code == LV_EVENT_RELEASED) {
        if (!B.dragging) {
            return;
        }
        B.dragging = false;
        const int32_t v = B.drag_v;
        backlight_policy_preview_end();
        B.dropped = true;
        B.drop_t = lv_tick_get();
        B.drop_seq = cygm_settings_seq();
        cygm_set_err_t err = CYGM_SET_OK;
        if (v != B.cur) {
            err = cygm_setting_set_i(CYGM_SETTING_DISPLAY_BRIGHTNESS, v);
        }
        printf("KIT brightness card: level %ld%s\n", (long)v, err == CYGM_SET_OK ? "" : " refused");
        if (err != CYGM_SET_OK || v == B.cur) {
            B.dropped = false;
            show_level(B.cur);
        }
    } else if (code == LV_EVENT_PRESS_LOST) {
        if (B.dragging) {
            B.dragging = false;
            backlight_policy_preview_end();
            show_level(B.cur);
        }
    }
    kit_touch_activity();
}

static void night_cb(lv_event_t *e)
{
    (void)e;
    if (B.closing) {
        return;
    }
    /* The card closes under the finger: the rest of this gesture must not reach the home screen. */
    lv_indev_t *in = lv_indev_get_act();
    if (in) {
        lv_indev_wait_release(in);
    }
    int32_t v = 0;
    cygm_setting_get_i(CYGM_SETTING_DISPLAY_NIGHT, &v);
    const int on = v ? 0 : 1;
    const cygm_set_err_t err = cygm_setting_set_i(CYGM_SETTING_DISPLAY_NIGHT, on);
    printf("KIT brightness card: night %d%s\n", on, err == CYGM_SET_OK ? "" : " refused");
    if (err == CYGM_SET_OK) {
        B.closing = true;
        kit_modal_close_later(B.gen);
    } else {
        refresh(true);
    }
}

static void close_cb(lv_event_t *e)
{
    (void)e;
    if (!B.closing) {
        B.closing = true;
        kit_modal_close_later(B.gen);
    }
}

static void card_delete_cb(lv_event_t *e)
{
    (void)e;
    if (B.dragging) {
        backlight_policy_preview_end();   /* closed mid-drag (idle return, an alarm): no level left held */
    }
    if (B.timer) {
        lv_timer_del(B.timer);
    }
    memset(&B, 0, sizeof(B));
    printf("KIT brightness card closed\n");
}

void kit_brightness_card(void)
{
    uint32_t gen = 0;
    lv_obj_t *bd = kit_modal_open(&gen);   /* closes any other card first, this one's old copy included */
    /* A drag on the card is never a swipe of the home screen behind it. */
    lv_obj_clear_flag(bd, LV_OBJ_FLAG_GESTURE_BUBBLE);
    memset(&B, 0, sizeof(B));
    B.gen = gen;
    const cygm_setting_desc_t *d = cygm_setting_desc(CYGM_SETTING_DISPLAY_BRIGHTNESS);
    B.lo = d ? d->min : 5;
    B.hi = d ? d->max : 100;
    B.step = d && d->step > 0 ? d->step : 5;

    lv_obj_t *card = ui_plain(bd);
    ui_glass_card(card);
    lv_obj_set_width(card, CARD_W);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, CARD_PAD, 0);
    lv_obj_set_style_pad_row(card, CARD_GAP, 0);
    lv_obj_set_layout(card, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_event_cb(card, card_delete_cb, LV_EVENT_DELETE, NULL);
    B.card = card;

    ui_label(card, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "Brightness");

    /* The day level: the slider in a 48 px touch band across the card, the value at the right. */
    lv_obj_t *lvl = ui_plain(card);
    lv_obj_set_size(lvl, LV_PCT(100), UI_HIT_MIN);
    lv_obj_t *s = ui_plain(lvl);
    lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);
    kit_no_focus(s);
    lv_obj_clear_flag(s, LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_set_pos(s, 0, 0);
    lv_obj_set_size(s, SLIDER_W, UI_HIT_MIN);
    const lv_coord_t ty = (UI_HIT_MIN - SLIDER_TRACK_H) / 2;
    lv_obj_t *track = ui_plain(s);
    lv_obj_set_pos(track, 0, ty);
    lv_obj_set_size(track, SLIDER_W, SLIDER_TRACK_H);
    lv_obj_set_style_radius(track, SLIDER_TRACK_H / 2, 0);
    lv_obj_set_style_bg_color(track, lv_color_hex(0x0D1520), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(track, lv_color_hex(0x1E2D3D), 0);
    lv_obj_set_style_border_width(track, 1, 0);
    lv_obj_set_style_border_opa(track, LV_OPA_COVER, 0);
    B.ind = ui_plain(s);
    lv_obj_set_pos(B.ind, 0, ty);
    lv_obj_set_size(B.ind, SLIDER_INSET, SLIDER_TRACK_H);
    lv_obj_set_style_radius(B.ind, SLIDER_TRACK_H / 2, 0);
    lv_obj_set_style_bg_color(B.ind, lv_color_hex(COLOR_ACCENT_BLUE), 0);
    lv_obj_set_style_bg_opa(B.ind, LV_OPA_COVER, 0);
    B.knob = ui_plain(s);
    lv_obj_set_pos(B.knob, 0, ty - (SLIDER_KNOB - SLIDER_TRACK_H) / 2);
    lv_obj_set_size(B.knob, SLIDER_KNOB, SLIDER_KNOB);
    lv_obj_set_style_radius(B.knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(B.knob, lv_color_hex(0xE6EAF0), 0);
    lv_obj_set_style_bg_opa(B.knob, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(B.knob, lv_color_hex(0x5A6475), 0);
    lv_obj_set_style_border_width(B.knob, 1, 0);
    lv_obj_set_style_border_opa(B.knob, LV_OPA_COVER, 0);
    B.band = s;
    lv_obj_add_event_cb(s, slider_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s, slider_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s, slider_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s, slider_cb, LV_EVENT_PRESS_LOST, NULL);
    B.value = ui_label(lvl, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "");
    lv_obj_set_width(B.value, VALUE_W);
    lv_obj_set_style_text_align(B.value, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(B.value, LV_ALIGN_RIGHT_MID, 0, 0);

    /* Night mode: the whole row is the target; the switch only shows the setting. */
    lv_obj_t *row = ui_plain(card);
    lv_obj_set_size(row, LV_PCT(100), NIGHT_ROW_H);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    kit_no_focus(row);
    lv_obj_add_event_cb(row, night_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *nt = ui_label(row, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "Night mode");
    lv_obj_set_pos(nt, 0, 4);
    lv_obj_t *ns = ui_label(row, &lv_font_montserrat_14, COLOR_TEXT_GRAY,
                            "Dims the screen to the night level and saves battery");
    lv_label_set_long_mode(ns, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(ns, CARD_W - 2 * CARD_PAD - SWITCH_W - 16);
    lv_obj_set_pos(ns, 0, 4 + lv_font_montserrat_20.line_height + 2);
    B.sw = lv_switch_create(row);
    kit_style_switch(B.sw);
    lv_obj_set_size(B.sw, SWITCH_W, SWITCH_H);
    lv_obj_set_style_bg_color(B.sw, lv_color_hex(CYGM_BTN_BG), LV_PART_MAIN);
    lv_obj_set_style_bg_color(B.sw, lv_color_hex(COLOR_TEXT_WHITE), LV_PART_KNOB);
    lv_obj_clear_flag(B.sw, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CHECKABLE);
    kit_no_focus(B.sw);
    lv_obj_align(B.sw, LV_ALIGN_RIGHT_MID, 0, 0);

    /* Close, as the info card has it. */
    lv_obj_t *btns = ui_plain(card);
    lv_obj_set_size(btns, LV_PCT(100), UI_HIT_MIN);
    lv_obj_t *c = kit_button(btns, "Close", &lv_font_montserrat_16, CYGM_BTN_BG, COLOR_TEXT_WHITE);
    lv_obj_set_size(c, 120, UI_HIT_MIN);
    lv_obj_align(c, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(c, close_cb, LV_EVENT_CLICKED, NULL);

    refresh(true);
    B.timer = lv_timer_create(tick_cb, TICK_MS, NULL);
    kit_touch_activity();
    printf("KIT brightness card up\n");
}
