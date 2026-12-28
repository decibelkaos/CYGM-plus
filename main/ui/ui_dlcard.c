#include "ui_dlcard.h"

#include <stdio.h>
#include <string.h>

#include "scr_settings_text.h"
#include "scr_update.h"
#include "ui_colors.h"
#include "ui_screens.h"
#include "ui_theme.h"

#define DL_INSET     14
#define DL_BAR_H     10
#define DL_FULL_MIN  60   /* under this the card is the weather arrangement's half-height strip */

static struct {
    lv_obj_t *card, *title, *step, *bar, *note;
    bool hidden, compact;
    int w;
    char title_txt[40], step_txt[32];
    uint8_t percent;
} D;

static void card_click_cb(lv_event_t *e)
{
    (void)e;
    printf("UI dlcard tap: Update page\n");
    scr_update_open(NULL);
}

bool ui_dlcard_wanted(const cygm_update_status_t *s)
{
    return s->state == CYGM_UPD_DOWNLOADING || s->state == CYGM_UPD_WRITING_VOICE || s->state == CYGM_UPD_READY;
}

void ui_dlcard_place(int x, int y, int w, int h)
{
    if (!D.card) {
        return;
    }
    D.compact = h < DL_FULL_MIN;
    D.w = w;
    lv_obj_set_pos(D.card, x, y);
    lv_obj_set_size(D.card, w, h);
    const lv_font_t *tf = D.compact ? &lv_font_montserrat_16 : &lv_font_montserrat_20;
    lv_obj_set_style_text_font(D.title, tf, 0);
    lv_obj_set_pos(D.title, DL_INSET, D.compact ? 6 : 10);
    lv_obj_align(D.step, LV_ALIGN_TOP_RIGHT, -DL_INSET, D.compact ? 6 : 12);
    lv_obj_set_pos(D.bar, DL_INSET, D.compact ? h - DL_BAR_H - 8 : 44);
    lv_obj_set_size(D.bar, w - 2 * DL_INSET, DL_BAR_H);
    lv_obj_set_pos(D.note, DL_INSET, 66);
    ui_set_hidden(D.note, D.compact);
}

void ui_dlcard_create(lv_obj_t *scr, int x, int y, int w, int h)
{
    memset(&D, 0, sizeof(D));
    D.card = ui_plain(scr);
    ui_glass_card(D.card);
    lv_obj_set_style_pad_all(D.card, 0, 0);
    lv_obj_add_flag(D.card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(D.card, card_click_cb, LV_EVENT_CLICKED, NULL);

    D.title = ui_label(D.card, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "Updating");
    D.step = ui_label(D.card, &lv_font_montserrat_16, COLOR_ACCENT_LIGHT, "");
    D.note = ui_label(D.card, &lv_font_montserrat_16, COLOR_TEXT_GRAY, "Keep it plugged in. It restarts by itself.");

    lv_obj_t *bar = lv_bar_create(D.card);
    lv_obj_remove_style_all(bar);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_anim_time(bar, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, DL_BAR_H / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_mix(lv_color_hex(CYGM_EDGE), ui_card_color(), CYGM_EDGE_OPA), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, DL_BAR_H / 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar, lv_color_hex(COLOR_ACCENT_BLUE), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, 0, LV_ANIM_OFF);
    D.bar = bar;

    ui_dlcard_place(x, y, w, h);
    ui_set_hidden(D.card, true);
    D.hidden = true;
}

void ui_dlcard_forget(void)
{
    memset(&D, 0, sizeof(D));
}

void ui_dlcard_set_hidden(bool hidden)
{
    if (!D.card || hidden == D.hidden) {
        return;
    }
    D.hidden = hidden;
    ui_set_hidden(D.card, hidden);
}

void ui_dlcard_update(const cygm_update_status_t *s)
{
    if (!D.card) {
        return;
    }
    char t[sizeof(D.title_txt)], st[sizeof(D.step_txt)];
    if (s->version[0]) {
        snprintf(t, sizeof(t), "Updating to %.*s", (int)sizeof(s->version), s->version);
    } else {
        snprintf(t, sizeof(t), "Updating");
    }
    scr_text_update_state(s, st, sizeof(st));
    const uint8_t p = s->state == CYGM_UPD_READY ? 100 : (s->percent > 100 ? 100 : s->percent);
    if (strcmp(t, D.title_txt) != 0) {
        snprintf(D.title_txt, sizeof(D.title_txt), "%s", t);
        ui_set_text(D.title, t);
    }
    if (strcmp(st, D.step_txt) != 0) {
        snprintf(D.step_txt, sizeof(D.step_txt), "%s", st);
        ui_set_text(D.step, st);
        lv_obj_align(D.step, LV_ALIGN_TOP_RIGHT, -DL_INSET, D.compact ? 6 : 12);
    }
    if (p != D.percent || lv_bar_get_value(D.bar) != p) {
        D.percent = p;
        lv_bar_set_value(D.bar, p, LV_ANIM_OFF);
    }
}

void ui_dlcard_print(void)
{
    printf("UI-DLCARD shown=%d compact=%d title=\"%s\" step=\"%s\" bar=%d\n", D.card && !D.hidden, D.compact,
           D.title_txt, D.step_txt, D.bar ? (int)lv_bar_get_value(D.bar) : -1);
}
