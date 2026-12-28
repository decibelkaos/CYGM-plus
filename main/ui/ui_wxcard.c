#include "ui_wxcard.h"

#include <stdio.h>
#include <string.h>
#include "ui_theme.h"
#include "ui_wxicon.h"
#include "wx_codes.h"

#define ICON_SZ      80
#define TEXT_INSET   6     /* labels run the card width less this on each side */
#define LOC_INSET    2     /* the place name's label, which has the most to fit */
#define FLASH_TICKS  2     /* feedback ends on the second 250 ms poll tick: shown 250-500 ms */

static struct {
    lv_obj_t *card, *icon, *spk, *hit, *temp, *cond, *hilo, *loc;
} C;
static bool s_hidden = true;
static int s_flash;
static uint32_t s_taps;
static char s_loc[sizeof((cygm_weather_t *)0)->location];   /* the name as the model gave it, to see a change */
static lv_coord_t s_loc_w;                                  /* the label's width */

/* Puts `name` on one line no wider than max_w px: the whole name; else the place without its region (the
 * part before the first comma); else that part cut at a character boundary and ended with dots. LVGL's own
 * dotted mode wraps first, so a name of two words would show its first word and dots. */
static void fit_location(const char *name, char *out, size_t n, const lv_font_t *font, lv_coord_t max_w)
{
    snprintf(out, n, "%s", name);
    if (n < 4 || lv_txt_get_width(out, strlen(out), font, 0, LV_TEXT_FLAG_NONE) <= max_w) {
        return;
    }
    char base[sizeof s_loc];
    snprintf(base, sizeof base, "%s", name);
    char *comma = strchr(base, ',');
    if (comma != NULL && comma != base) {
        *comma = '\0';
    }
    size_t len = strlen(base);
    if (lv_txt_get_width(base, len, font, 0, LV_TEXT_FLAG_NONE) <= max_w) {
        snprintf(out, n, "%s", base);
        return;
    }
    if (len > n - 4) {
        len = n - 4;
    }
    for (;;) {
        while (len > 0 && ((unsigned char)base[len] & 0xC0) == 0x80) {
            len--;   /* never end inside a character */
        }
        memcpy(out, base, len);
        memcpy(out + len, "...", 4);
        if (len == 0 || lv_txt_get_width(out, len + 3, font, 0, LV_TEXT_FLAG_NONE) <= max_w) {
            return;
        }
        len--;
    }
}

static void spk_color(void)
{
    ui_set_text_color(C.spk, s_flash ? COLOR_ACCENT_LIGHT : COLOR_TEXT_GRAY);
}

void ui_wxcard_flash(void)
{
    if (!C.card) {
        return;
    }
    s_flash = FLASH_TICKS;
    spk_color();
}

static void tap_cb(lv_event_t *e)
{
    (void)e;
    s_taps++;
    printf("UI weather tap %lu: speak requested, speaker %s\n", (unsigned long)s_taps,
           lv_obj_has_flag(C.spk, LV_OBJ_FLAG_HIDDEN) ? "hidden" : "shown");
    cygm_speak_weather();
    ui_wxcard_flash();
}

static lv_obj_t *text(lv_obj_t *scr, const lv_font_t *font, uint32_t rgb, int x, int y, int w)
{
    lv_obj_t *l = ui_label(scr, font, rgb, "");
    lv_obj_set_pos(l, x, y);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

void ui_wxcard_create(lv_obj_t *scr, int x, int y, int w, int h)
{
    C.card = ui_plain(scr);
    lv_obj_set_pos(C.card, x, y);
    lv_obj_set_size(C.card, w, h);
    ui_glass_card(C.card);

    /* Top to bottom in a 225 px card: icon, temperature, condition, high/low, place. */
    const int icon_x = x + (w - ICON_SZ) / 2, icon_y = y + 8;
    C.icon = ui_wxicon_create(scr, ICON_SZ, ui_card_color());
    lv_obj_set_pos(C.icon, icon_x, icon_y);
    /* Beside the icon's lower right corner, clear of every icon's ink. */
    C.spk = ui_label(scr, &lv_font_montserrat_20, COLOR_TEXT_GRAY, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_pos(C.spk, icon_x + ICON_SZ + 2, icon_y + ICON_SZ - 22);
    /* Starts below the clock's touch target (y 0-47) so the two never overlap. */
    C.hit = ui_plain(scr);
    lv_obj_set_pos(C.hit, x + 8, icon_y - 2);
    lv_obj_set_size(C.hit, w - 16, ICON_SZ + 8);
    lv_obj_add_flag(C.hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(C.hit, tap_cb, LV_EVENT_CLICKED, NULL);

    const int tx = x + TEXT_INSET, tw = w - 2 * TEXT_INSET;
    C.temp = text(scr, &lv_font_montserrat_48, COLOR_TEXT_WHITE, tx, y + 90, tw);
    C.cond = text(scr, &lv_font_montserrat_18, COLOR_TEXT_GRAY, tx, y + 146, tw);
    C.hilo = text(scr, &lv_font_montserrat_20, COLOR_TEXT_GRAY, tx, y + 169, tw);
    /* The place name gets the card's width less 2 px a side, so a name like "Madison, Wisconsin" fits whole. */
    s_loc_w = w - 2 * LOC_INSET;
    C.loc = text(scr, &lv_font_montserrat_14, COLOR_TEXT_GRAY, x + LOC_INSET, y + h - 24, s_loc_w);
    lv_label_set_long_mode(C.loc, LV_LABEL_LONG_CLIP);
    lv_obj_set_height(C.loc, lv_font_get_line_height(&lv_font_montserrat_14));

    s_loc[0] = '\0';
    s_flash = 0;
    s_hidden = false;
    ui_wxcard_set_hidden(true);
}

void ui_wxcard_forget(void)
{
    memset(&C, 0, sizeof(C));
    s_hidden = true;
    s_flash = 0;
}

void ui_wxcard_set_hidden(bool hidden)
{
    if (!C.card || hidden == s_hidden) {
        return;
    }
    s_hidden = hidden;
    lv_obj_t *const all[] = {C.card, C.icon, C.spk, C.hit, C.temp, C.cond, C.hilo, C.loc};
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        ui_set_hidden(all[i], hidden);
    }
    if (hidden) {
        s_flash = 0;
        spk_color();
    }
}

void ui_wxcard_update(const cygm_weather_t *w, const cygm_snapshot_t *s, bool speaker)
{
    if (!C.card || s_hidden) {
        return;
    }
    char buf[40];
    const bool ok = w->valid;
    ui_set_hidden(C.icon, !ok);
    ui_set_hidden(C.hit, !ok);
    ui_set_hidden(C.spk, !ok || !speaker);
    ui_set_hidden(C.hilo, !ok);
    if (ok) {
        const bool c = w->celsius;
        ui_wxicon_set(C.icon, w->condition, ui_wx_night(w, s));
        snprintf(buf, sizeof(buf), "%d\xC2\xB0%c", c ? wx_f_to_c(w->temp_f) : w->temp_f, c ? 'C' : 'F');
        ui_set_text(C.temp, buf);
        ui_set_text_color(C.temp, COLOR_TEXT_WHITE);
        ui_set_text(C.cond, wx_condition_text(w->condition));
        snprintf(buf, sizeof(buf), "H %d\xC2\xB0  L %d\xC2\xB0", c ? wx_f_to_c(w->high_f) : w->high_f,
                 c ? wx_f_to_c(w->low_f) : w->low_f);
        ui_set_text(C.hilo, buf);
    } else {
        /* No forecast yet: nothing that could pass for a reading. */
        ui_set_text(C.temp, "--");
        ui_set_text_color(C.temp, COLOR_TEXT_DIM);
        ui_set_text(C.cond, "No forecast yet");
    }
    if (strncmp(s_loc, w->location, sizeof(s_loc)) != 0) {
        snprintf(s_loc, sizeof(s_loc), "%s", w->location);
        char fit[sizeof s_loc];
        fit_location(s_loc, fit, sizeof fit, &lv_font_montserrat_14, s_loc_w);
        lv_label_set_text(C.loc, fit);
    }
    ui_set_hidden(C.loc, s_loc[0] == '\0');
}

void ui_wxcard_tick(void)
{
    if (C.card && s_flash > 0 && --s_flash == 0) {
        spk_color();
    }
}

lv_obj_t *ui_wxcard_hit(void)
{
    return C.hit;
}

void ui_wxcard_print(void)
{
    if (!C.card) {
        printf("UI-WXCARD none\n");
        return;
    }
    const intptr_t icon = (intptr_t)lv_obj_get_user_data(C.icon);
    printf("UI-WXCARD shown=%d icon=%d night=%d icon_shown=%d speaker=%d flash=%d speaker_rgb=%06lX hit=%d "
           "temp=\"%s\" cond=\"%s\" hilo=\"%s\" hilo_shown=%d loc_chars=%u loc_shown=%d loc_text_chars=%u taps=%lu\n",
           !s_hidden, icon < 0 ? -1 : (int)(icon & 0xFF), icon >= 0 && (icon & 0x100) != 0,
           !lv_obj_has_flag(C.icon, LV_OBJ_FLAG_HIDDEN), !lv_obj_has_flag(C.spk, LV_OBJ_FLAG_HIDDEN), s_flash,
           (unsigned long)(lv_color_to32(lv_obj_get_style_text_color(C.spk, 0)) & 0xFFFFFF),
           !lv_obj_has_flag(C.hit, LV_OBJ_FLAG_HIDDEN), lv_label_get_text(C.temp), lv_label_get_text(C.cond),
           lv_label_get_text(C.hilo), !lv_obj_has_flag(C.hilo, LV_OBJ_FLAG_HIDDEN), (unsigned)strlen(s_loc),
           !lv_obj_has_flag(C.loc, LV_OBJ_FLAG_HIDDEN), (unsigned)strlen(lv_label_get_text(C.loc)),
           (unsigned long)s_taps);
}

const char *ui_wxcard_location_text(void)
{
    return C.loc ? lv_label_get_text(C.loc) : "";
}
