/*
 * Console commands of the alarm settings screens (track ALMUI): open any page for a screenshot,
 * drive the tone picker, and list the targets on screen with their centres for injected taps.
 * Every handler proves the UI exists before it touches LVGL (MISTAKES 2026-09-13) and takes the
 * lock itself. "almui hits" prints a target's label only on an alarm settings screen (its own fixed
 * text); on any other screen it prints "(target)", since that screen can hold user data.
 */
#include "console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_config.h"
#include "kit_logic.h"
#include "scr_alarm_ui.h"
#include "scr_tone.h"
#include "ui.h"

static bool ui_up(void)
{
    return lv_is_initialized() && lv_disp_get_default() != NULL;
}

static void usage(void)
{
    printf("usage: almui [status] | open <page> [wizard] | tiles | tone <ul|low|high|uh|nodata> | play <slot> |\n"
           "  choose <slot> | hits | close\n"
           "  pages: alarms, a tile (uh predict high sound low nodata ul quiet), review, practice\n");
}

static void console_flow_exit(int result, void *ctx)
{
    (void)ctx;
    printf("ALMUI console flow ended: %s\n", result == UI_FLOW_NEXT ? "next" : result == UI_FLOW_SKIP ? "skip" : "back");
}

/* The console's name of each tile, indexed by almui_tile_t. */
static const char *const k_tile_slug[ALMUI_TILES] = {"ul", "low", "high", "uh", "nodata", "predict", "quiet", "sound"};

static int tile_of(const char *s)
{
    for (int t = 0; t < ALMUI_TILES; t++) {
        if (!strcmp(s, k_tile_slug[t])) {
            return t;
        }
    }
    return -1;
}

static bool open_page(const char *page, bool wizard)
{
    const ui_flow_t f = {.wizard = wizard, .on_exit = console_flow_exit, .ctx = NULL};
    const int t = tile_of(page);
    if (t >= 0) {
        almui_tile_open((almui_tile_t)t);
    } else if (!strcmp(page, "alarms")) {
        scr_alarms_open(&f);
    } else if (!strcmp(page, "review")) {
        scr_alarm_review_open(&f);
    } else if (!strcmp(page, "practice")) {
        scr_alarm_practice_open(&f);
    } else {
        return false;
    }
    return true;
}

/* The tiles in the order the Alarms page and step 7 show them, each with its status line (fixed words
 * and numbers only). */
static void print_tiles(void)
{
    almui_vals_t v;
    almui_fresh(&v);
    for (int i = 0; i < ALMUI_TILES; i++) {
        const almui_tile_t t = almui_tile_order[i];
        char line[48];
        const bool attention = almui_tile_status(&v, t, kit_fmt_minutes, line, sizeof(line));
        printf("ALMUITILE %d %s \"%s\" \"%s\"%s\n", i, k_tile_slug[t], almui_tile_titles[t], line,
               attention ? " attention" : "");
    }
}

/* ---- hits ---- */

typedef struct {
    int  targets, small;
    bool labels;   /* the active screen is an alarm settings screen: its labels are its own fixed text */
} hits_t;

static bool shown(lv_obj_t *o)
{
    for (; o; o = lv_obj_get_parent(o)) {
        if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
            return false;
        }
    }
    return true;
}

static const char *first_label(lv_obj_t *o)
{
    if (lv_obj_check_type(o, &lv_label_class)) {
        return lv_label_get_text(o);
    }
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(o); i++) {
        lv_obj_t *c = lv_obj_get_child(o, (int32_t)i);
        if (lv_obj_check_type(c, &lv_label_class)) {
            return lv_label_get_text(c);
        }
    }
    return "";
}

static lv_obj_tree_walk_res_t hits_cb(lv_obj_t *o, void *ud)
{
    hits_t *h = ud;
    if (!shown(o)) {
        return LV_OBJ_TREE_WALK_SKIP_CHILDREN;
    }
    if (!lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE) || lv_obj_get_parent(o) == NULL) {
        return LV_OBJ_TREE_WALK_NEXT;
    }
    lv_area_t a, c;
    lv_obj_get_coords(o, &a);
    if (a.y2 < 0 || a.y1 >= UI_H || a.x2 < 0 || a.x1 >= UI_W) {
        return LV_OBJ_TREE_WALK_NEXT;   /* scrolled out of view */
    }
    lv_obj_get_click_area(o, &c);
    const int w = lv_area_get_width(&c), hgt = lv_area_get_height(&c);
    /* Full-screen backdrops and scrolling bodies take stray taps; they are not targets. */
    if (w >= UI_W && hgt >= UI_H - 44) {
        return LV_OBJ_TREE_WALK_NEXT;
    }
    h->targets++;
    const bool small = w < UI_HIT_MIN || hgt < UI_HIT_MIN;
    h->small += small;
    /* A row cut by the header or the bottom edge: the centre of the part a finger can reach. */
    const lv_coord_t top = a.y1 < 44 && a.y2 > 44 ? 44 : a.y1, bottom = a.y2 > UI_H - 1 ? UI_H - 1 : a.y2;
    /* Another track's screen can hold a network or place name (D.0 rule 9): no label text there. */
    char txt[40];
    snprintf(txt, sizeof(txt), "%s", h->labels ? first_label(o) : "(target)");
    printf("ALMUIHIT x=%d y=%d w=%d h=%d centre=%d,%d%s%s \"%s\"\n", (int)c.x1, (int)c.y1, w, hgt,
           (int)(a.x1 + a.x2) / 2, (int)(top + bottom) / 2, small ? " SMALL" : "",
           (top != a.y1 || bottom != a.y2) ? " partly hidden" : "", txt);
    return LV_OBJ_TREE_WALK_NEXT;
}

static void print_hits(void)
{
    hits_t h = {0, 0, almui_owns(lv_scr_act())};
    lv_obj_tree_walk(lv_scr_act(), hits_cb, &h);
    printf("ALMUIHITS targets=%d small=%d (minimum %d px)\n", h.targets, h.small, UI_HIT_MIN);
}

/* ---- the command ---- */

bool console_almui_cmd(char *line)
{
    if (!strncmp(line, "help", 4) && (line[4] == '\0' || line[4] == ' ')) {
        printf("  almui [status] | open <page> [wizard] | tiles | tone <tier> | play <slot> | choose <slot> | hits |\n"
               "  close   (alarm settings screens)\n");
        return false;
    }
    if (strncmp(line, "almui", 5) || (line[5] != '\0' && line[5] != ' ')) {
        return false;
    }
    char *args = line + 5;
    while (*args == ' ') {
        args++;
    }
    char sub[12] = {0}, a1[16] = {0}, a2[12] = {0};
    sscanf(args, "%11s %15s %11s", sub, a1, a2);
    if (!ui_up()) {
        printf("ALMUI UI not up yet\n");
        return true;
    }
    if (!ui_lock(1000)) {
        printf("ALMUI LVGL lock not obtained\n");
        return true;
    }
    if (!sub[0] || !strcmp(sub, "status")) {
        almui_print_status();
        almui_practice_print();
    } else if (!strcmp(sub, "open")) {
        if (!open_page(a1, !strcmp(a2, "wizard"))) {
            usage();
        }
    } else if (!strcmp(sub, "tiles")) {
        print_tiles();
    } else if (!strcmp(sub, "tone")) {
        /* The editor, then its picker, as the Tone row would open it. */
        const int t = tile_of(a1);
        /* Only over its own editor: a picker on any other screen would sit outside the kit's idle return. */
        if (t >= ALMUI_TILE_URGENT_LOW && t <= ALMUI_TILE_URGENT_HIGH) {
            const almui_tier_def_t *d = &almui_tiers[t];
            char title[32];
            snprintf(title, sizeof(title), "%s tone", d->name);
            if (almui_tile_open((almui_tile_t)t)) {
                scr_tone_open(title, d->tone, d->volume, 100);
            } else {
                printf("ALMUI tone: the editor did not open, so no picker\n");
            }
        } else if (t == ALMUI_TILE_NO_DATA) {
            if (almui_tile_open(ALMUI_TILE_NO_DATA)) {
                scr_tone_open("No data tone", CYGM_SETTING_ALARM_GAP_TONE, CYGM_SETTING_ALARM_GAP_VOLUME, 100);
            } else {
                printf("ALMUI tone: the editor did not open, so no picker\n");
            }
        } else if (t == ALMUI_TILE_PREDICTED_LOW) {
            if (almui_tile_open(ALMUI_TILE_PREDICTED_LOW)) {
                scr_tone_open("Predicted low tone", CYGM_SETTING_ALARM_PREDICT_TONE, CYGM_SETTING_ALARM_PREDICT_VOLUME,
                              100);
            } else {
                printf("ALMUI tone: the editor did not open, so no picker\n");
            }
        } else {
            usage();
        }
    } else if (!strcmp(sub, "play")) {
        if (!scr_tone_press(atoi(a1))) {
            printf("ALMUI play: no picker open, or slot not 0-%d\n", ALMUI_TONES - 1);
        }
    } else if (!strcmp(sub, "choose")) {
        if (!scr_tone_choose(atoi(a1))) {
            printf("ALMUI choose: no picker open, or slot not 0-%d\n", ALMUI_TONES - 1);
        }
    } else if (!strcmp(sub, "hits")) {
        print_hits();
    } else if (!strcmp(sub, "close")) {
        kit_close_all();
    } else {
        usage();
    }
    ui_unlock();
    return true;
}
