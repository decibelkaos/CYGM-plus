/*
 * The tone picker, an overlay over the tier editor (scr_tone.h). The kit's stack is already three
 * pages deep under a tier editor opened from the menu, so the picker cannot be a page; as an
 * overlay it also returns to the editor exactly as it was, scroll position included. A tap on a
 * tone selects it at once with a toast and the picker stays open until Back; Play is its own
 * button (silent in the simulator, DEFERRED on the board).
 */
#include "scr_tone.h"

#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "scr_alarm_ui.h"

#define PLAY_W        92
#define PLAY_POLL_MS  100
#define PLAY_GRACE_MS 300     /* the audio task takes the request within a block; allow for it */
#define PLAY_MAX_MS   15000   /* the longest single repetition is a few seconds */

typedef struct {
    cygm_setting_id_t tone_id, vol_id;
    uint8_t           fixed;
    int32_t           cur;
    int               playing;    /* slot, or -1 */
    uint32_t          play_t0;
    lv_timer_t       *timer;
    lv_obj_t         *row[ALMUI_TONES];
    lv_obj_t         *btn[ALMUI_TONES];
    lv_obj_t         *tick;       /* the mark on the selected tone's row */
} picker_t;

static picker_t *s_tp;

static uint8_t preview_volume(const picker_t *p)
{
    int32_t v = p->fixed;
    if (p->vol_id) {
        cygm_setting_get_i(p->vol_id, &v);
    }
    return (uint8_t)(v < 0 ? 0 : v > 100 ? 100 : v);
}

static void show_button(picker_t *p, int slot, bool playing)
{
    lv_obj_t *b = p->btn[slot];
    if (!b) {
        return;
    }
    ui_set_bg(b, playing ? COLOR_BTN_BLUE : CYGM_BTN_BG, LV_OPA_COVER);
    ui_set_text(lv_obj_get_child(b, 0), playing ? "Stop" : "Play");
}

static void stop_playing(picker_t *p, const char *why)
{
    if (p->playing < 0) {
        return;
    }
    audio_preview_stop();
    printf("ALMUI preview stop slot=%d (%s)\n", p->playing, why);
    show_button(p, p->playing, false);
    p->playing = -1;
}

static void press(picker_t *p, int slot)
{
    if (p->playing == slot) {
        stop_playing(p, "stop button");
        return;
    }
    if (p->playing >= 0) {
        show_button(p, p->playing, false);
    }
    const uint8_t tone = almui_tone_order[slot];
    const uint8_t vol = preview_volume(p);
    audio_preview_play((alarm_tone_t)tone, vol);
    printf("ALMUI preview play slot=%d tone=%u vol=%u\n", slot, (unsigned)tone, (unsigned)vol);
    p->playing = slot;
    p->play_t0 = lv_tick_get();
    show_button(p, slot, true);
}

static void place_tick(picker_t *p, int slot);

/* The tick follows the setting (a refused write or a change from elsewhere). The row's Stop goes back
 * to Play once the audio task is no longer playing the preview: it ended, or an alarm dropped it. */
static void timer_cb(lv_timer_t *t)
{
    picker_t *p = t->user_data;
    int32_t tone = p->cur;
    if (cygm_setting_get_i(p->tone_id, &tone) && tone != p->cur) {
        p->cur = tone;
        place_tick(p, almui_tone_slot(tone));
    }
    if (p->playing < 0) {
        return;
    }
    const uint32_t age = lv_tick_elaps(p->play_t0);
    if (age < PLAY_GRACE_MS) {
        return;
    }
    audio_stats_t st;
    audio_get_stats(&st);
    if (st.source != AUDIO_SRC_MANUAL || age >= PLAY_MAX_MS) {
        printf("ALMUI preview ended slot=%d after %lu ms\n", p->playing, (unsigned long)age);
        show_button(p, p->playing, false);
        p->playing = -1;
    }
}

static void picker_gone(void *ctx)
{
    picker_t *p = ctx;
    stop_playing(p, "picker closed");
    if (p->timer) {
        lv_timer_del(p->timer);
    }
    if (s_tp == p) {
        s_tp = NULL;
    }
    lv_mem_free(p);
}

static void place_tick(picker_t *p, int slot)
{
    if (slot < 0) {
        return;
    }
    if (p->tick) {
        lv_obj_set_parent(p->tick, p->row[slot]);
    } else {
        p->tick = ui_label(p->row[slot], &lv_font_montserrat_20, COLOR_ACCENT_BLUE, LV_SYMBOL_OK);
    }
    lv_obj_align(p->tick, LV_ALIGN_RIGHT_MID, -4 - PLAY_W - 16, 0);
}

static void choose(picker_t *p, int slot)
{
    const int32_t tone = almui_tone_order[slot];
    char msg[64];
    snprintf(msg, sizeof(msg), "Tone changed to %s.", almui_tone_name(tone));
    printf("ALMUI tone id=%u %ld->%ld\n", (unsigned)p->tone_id, (long)p->cur, (long)tone);
    if (almui_change(msg, &p->tone_id, &tone, 1)) {
        p->cur = tone;
        place_tick(p, slot);
    }
}

static int slot_of(picker_t *p, lv_obj_t *o, bool button)
{
    for (int i = 0; i < ALMUI_TONES; i++) {
        if ((button ? p->btn[i] : p->row[i]) == o) {
            return i;
        }
    }
    return -1;
}

static void play_cb(lv_event_t *e)
{
    picker_t *p = lv_event_get_user_data(e);
    const int slot = slot_of(p, lv_event_get_current_target(e), true);
    if (slot >= 0) {
        press(p, slot);
    }
}

static void row_cb(lv_event_t *e)
{
    picker_t *p = lv_event_get_user_data(e);
    const int slot = slot_of(p, lv_event_get_current_target(e), false);
    if (slot >= 0) {
        choose(p, slot);
    }
}

void scr_tone_open(const char *title, cygm_setting_id_t tone_id, cygm_setting_id_t volume_id, uint8_t fixed_volume)
{
    picker_t *p = lv_mem_alloc(sizeof(*p));
    if (!p) {
        return;
    }
    memset(p, 0, sizeof(*p));
    p->tone_id = tone_id;
    p->vol_id = volume_id;
    p->fixed = fixed_volume;
    p->playing = -1;
    p->cur = 0;
    cygm_setting_get_i(tone_id, &p->cur);
    lv_obj_t *body = almui_ov_open(title, picker_gone, p);
    if (!body) {
        return;
    }
    s_tp = p;
    const int cur_slot = almui_tone_slot(p->cur);
    for (int slot = 0; slot < ALMUI_TONES; slot++) {
        if (slot % ALMUI_TONES_PER_GROUP == 0) {
            almui_heading(body, almui_tone_group(slot));
        }
        lv_obj_t *row = almui_ov_row(body, almui_tone_name(almui_tone_order[slot]));
        p->row[slot] = row;
        lv_obj_add_event_cb(row, row_cb, LV_EVENT_CLICKED, p);
        if (slot == cur_slot) {
            place_tick(p, slot);
        }
        lv_obj_t *b = almui_button(row, "Play", PLAY_W, UI_HIT_MIN, CYGM_BTN_BG, COLOR_TEXT_WHITE);
        lv_obj_align(b, LV_ALIGN_RIGHT_MID, -4, 0);
        lv_obj_add_event_cb(b, play_cb, LV_EVENT_CLICKED, p);
        p->btn[slot] = b;
    }
    /* Open on the current tone, centred where the list allows. */
    lv_coord_t scroll = 0;
    if (cur_slot >= 0) {
        lv_obj_update_layout(lv_obj_get_parent(body));
        const lv_coord_t room = lv_obj_get_scroll_bottom(body);
        scroll = lv_obj_get_y(p->row[cur_slot]) - (lv_obj_get_height(body) - lv_obj_get_height(p->row[cur_slot])) / 2;
        if (scroll > room) {
            scroll = room;
        }
        if (scroll < 0) {
            scroll = 0;
        }
        lv_obj_scroll_to_y(body, scroll, LV_ANIM_OFF);
    }
    p->timer = lv_timer_create(timer_cb, PLAY_POLL_MS, p);
    printf("ALMUI tone picker id=%u tone=%ld slot=%d scroll=%d vol=%u\n", (unsigned)tone_id, (long)p->cur, cur_slot,
           (int)scroll, (unsigned)preview_volume(p));
}

bool scr_tone_up(void)
{
    return s_tp != NULL;
}

int scr_tone_playing(void)
{
    return s_tp ? s_tp->playing : -1;
}

bool scr_tone_press(int slot)
{
    if (!s_tp || slot < 0 || slot >= ALMUI_TONES) {
        return false;
    }
    press(s_tp, slot);
    return true;
}

bool scr_tone_choose(int slot)
{
    if (!s_tp || slot < 0 || slot >= ALMUI_TONES) {
        return false;
    }
    choose(s_tp, slot);
    return true;
}
