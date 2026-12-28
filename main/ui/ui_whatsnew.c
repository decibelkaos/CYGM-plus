/*
 * The What's new card (W16 WHATSNEW). ui_show_home() calls ui_whatsnew_check() every time the home
 * screen is shown; the card is due when system.seen_version is not the running version and the first
 * run is finished. A unit still in its first run is told nothing (the running version is written as
 * seen at once), so a fresh install never opens with it; a unit updated from a build that never wrote
 * the row (every tester unit before 2.0.34) has an empty seen version and gets the card. Shown once
 * per boot; Close writes the running version. The card is the kit's modal: a black backdrop, a glass
 * card with the title, the bullets of whats_new.h (in a scrolling box when they are too many), a rule,
 * the thanks line and Close.
 */
#include "ui_whatsnew.h"

#include <stdio.h>
#include <string.h>

#include "board_config.h"
#include "cygm_model.h"
#include "cygm_settings.h"
#include "kit_internal.h"
#include "scr_setup_logic.h"
#include "sdkconfig.h"
#include "ui.h"
#include "ui_kit.h"
#include "ui_theme.h"
#include "version.h"
#include "whats_new.h"

#define CARD_W      420
#define CARD_PAD    16
#define CARD_MARGIN 8     /* the card keeps this much screen above and below it */
#define BODY_MIN_H  60    /* the scrolling box never shrinks below this */
#define BODY_CHARS  1200  /* the bullets joined, with their glyphs and line breaks */

static bool     s_shown;         /* the card was shown this boot */
static bool     s_settled;       /* seen written this boot, or a refused write: nothing more to do */
static uint32_t s_gen;           /* the modal generation of the card up, for a late close */
static bool     s_up;

static const char *const *s_bullets = whats_new_bullets;
static size_t              s_count   = WHATS_NEW_COUNT;

static void write_seen(const char *why)
{
    const cygm_set_err_t err = cygm_setting_set_s(CYGM_SETTING_SYSTEM_SEEN_VERSION, CYGM_VERSION_STRING);
    if (err != CYGM_SET_OK) {
        printf("WHATSNEW seen version not written (%s, err %d); not shown again this boot\n", why, (int)err);
    } else {
        printf("WHATSNEW %s, seen %s\n", why, CYGM_VERSION_STRING);
    }
    s_settled = true;
}

static void card_close(void *arg)
{
    (void)arg;
    s_up = false;
    kit_modal_close_later(s_gen);
}

static void close_cb(lv_event_t *e)
{
    (void)e;
    if (!s_up) {
        return;
    }
    write_seen("closed");
    kit_defer(card_close, NULL);
}

static void backdrop_gone_cb(lv_event_t *e)
{
    (void)e;
    s_up = false;   /* idle return, pre-emption or kit_close_all took the modal; the next home show retries */
}

/* The bullets as one label text, a glyph before each line. */
static void join_bullets(char *out, size_t n)
{
    size_t len = 0;
    out[0] = '\0';
    for (size_t i = 0; i < s_count && s_bullets[i]; i++) {
        const char *b = s_bullets[i];
        const size_t bl = strlen(b);
        if (len + 4 + bl + 2 > n) {
            break;
        }
        memcpy(out + len, "\xE2\x80\xA2 ", 4);
        len += 4;
        memcpy(out + len, b, bl);
        len += bl;
        out[len++] = '\n';
        out[len] = '\0';
    }
    if (len && out[len - 1] == '\n') {
        out[len - 1] = '\0';
    }
}

static void show_card(const char *seen)
{
    lv_obj_t *bd = kit_modal_open(&s_gen);
    lv_obj_add_event_cb(bd, backdrop_gone_cb, LV_EVENT_DELETE, NULL);

    lv_obj_t *card = ui_plain(bd);
    ui_glass_card(card);
    lv_obj_set_width(card, CARD_W);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, CARD_PAD, 0);
    lv_obj_set_style_pad_row(card, 10, 0);
    lv_obj_set_layout(card, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);

    char title[40];
    snprintf(title, sizeof(title), "What's new in %d.%d.%d", (int)CYGM_VERSION_MAJOR, (int)CYGM_VERSION_MINOR,
             (int)CYGM_VERSION_PATCH);
    lv_obj_t *t = ui_label(card, &lv_font_montserrat_20, COLOR_TEXT_WHITE, title);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(t, LV_PCT(100));

    /* The bullets in a box: as tall as the text, or BODY_MAX_H and scrolling when there are many. */
    char body[BODY_CHARS];
    join_bullets(body, sizeof(body));
    lv_obj_t *box = ui_plain(card);
    lv_obj_set_width(box, LV_PCT(100));
    lv_obj_t *b = ui_label(box, &lv_font_montserrat_16, COLOR_TEXT_GRAY, body);
    lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(b, CARD_W - 2 * CARD_PAD);
    lv_obj_set_pos(b, 0, 0);
    lv_obj_update_layout(b);
    const lv_coord_t bh = lv_obj_get_height(b);
    lv_obj_set_height(box, bh);

    lv_obj_t *rule = ui_plain(card);
    lv_obj_set_size(rule, LV_PCT(100), 1);
    lv_obj_set_style_bg_color(rule, lv_color_hex(CYGM_EDGE), 0);
    lv_obj_set_style_bg_opa(rule, CYGM_EDGE_OPA, 0);

    lv_obj_t *thanks = ui_label(card, &lv_font_montserrat_14, COLOR_TEXT_GRAY, WHATS_NEW_THANKS);
    lv_label_set_long_mode(thanks, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(thanks, LV_PCT(100));

    lv_obj_t *row = ui_plain(card);
    lv_obj_set_size(row, LV_PCT(100), UI_HIT_MIN);
    lv_obj_set_layout(row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *c = kit_button(row, "Close", &lv_font_montserrat_16, CYGM_BTN_BG, COLOR_TEXT_WHITE);
    lv_obj_set_size(c, 120, UI_HIT_MIN);
    lv_obj_add_event_cb(c, close_cb, LV_EVENT_CLICKED, NULL);

    /* The card must stay inside the screen with a margin: a long list gives up body height and scrolls. */
    lv_obj_update_layout(card);
    const lv_coord_t over = lv_obj_get_height(card) - (UI_H - 2 * CARD_MARGIN);
    const bool scrolls = over > 0;
    if (scrolls) {
        lv_obj_set_height(box, LV_MAX(bh - over, BODY_MIN_H));
        lv_obj_add_flag(box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC);
        lv_obj_set_scroll_dir(box, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_AUTO);
        lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);
    }

    kit_touch_activity();
    s_up = true;
    s_shown = true;
    printf("WHATSNEW card up for %s (seen \"%s\", %u lines%s)\n", CYGM_VERSION_STRING, seen, (unsigned)s_count,
           scrolls ? ", scrolling" : "");
}

void ui_whatsnew_check(void)
{
    if (s_settled || s_shown) {
        return;
    }
    char seen[40];
    if (!cygm_setting_get_s(CYGM_SETTING_SYSTEM_SEEN_VERSION, seen, sizeof(seen))) {
        return;   /* a lock miss or no settings yet: the next home show tries again */
    }
    if (strcmp(seen, CYGM_VERSION_STRING) == 0) {
        s_settled = true;
        return;
    }
    /* The stored step, not the wizard's view of it: this runs from the home poll too, while the wizard
     * may be up, and a unit still in its first run writes the running version as seen either way. */
    int32_t step;
    if (!cygm_setting_get_i(CYGM_SETTING_SYSTEM_SETUP_STEP, &step)) {
        return;
    }
    if (step != SETUP_FINISHED) {
        write_seen("first run unfinished, nothing to tell");
        return;
    }
    if (!ui_home_active() || kit_overlay_up()) {
        return;
    }
    cygm_snapshot_t s;
    if (!cygm_get_snapshot(&s) || s.alarm_active) {
        return;
    }
    show_card(seen);
}

bool ui_whatsnew_reset(void)
{
    const cygm_set_err_t err = cygm_setting_set_s(CYGM_SETTING_SYSTEM_SEEN_VERSION, "");
    s_shown = false;
    s_settled = false;
    if (s_up) {
        s_up = false;
        kit_modal_close_later(s_gen);
    }
    printf("WHATSNEW reset: seen version cleared%s; due at the next home show\n",
           err == CYGM_SET_OK ? "" : " (write refused, the cache may still hold it)");
    return err == CYGM_SET_OK;
}

bool ui_whatsnew_up(void)
{
    return s_up;
}

#if CONFIG_CYGM_MODEL_FAKE
void ui_whatsnew_bench_bullets(const char *const *bullets, size_t n)
{
    s_bullets = bullets ? bullets : whats_new_bullets;
    s_count = bullets ? n : WHATS_NEW_COUNT;
}
#endif
