/*
 * Console commands of the settings kit: the widget gallery and its evidence (object count, LVGL
 * stack, hit areas, injected taps). The console can run before the UI exists, so every handler
 * checks that LVGL and a display are up before it touches LVGL, and takes the lock itself.
 */
#include "console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_config.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kit_internal.h"
#include "ui.h"

static bool ui_up(void)
{
    return lv_is_initialized() && lv_disp_get_default() != NULL;
}

static lv_obj_tree_walk_res_t count_cb(lv_obj_t *o, void *ud)
{
    (void)o;
    (*(uint32_t *)ud)++;
    return LV_OBJ_TREE_WALK_NEXT;
}

static uint32_t count_tree(lv_obj_t *root)
{
    uint32_t n = 0;
    if (root) {
        lv_obj_tree_walk(root, count_cb, &n);
    }
    return n;
}

/* Every object LVGL holds: all screens, the top layer and the system layer. */
static uint32_t objcount(uint32_t *screens, uint32_t *active)
{
    lv_disp_t *d = lv_disp_get_default();
    uint32_t total = 0;
    for (uint32_t i = 0; i < d->screen_cnt; i++) {
        total += count_tree(d->screens[i]);
    }
    total += count_tree(lv_disp_get_layer_top(d)) + count_tree(lv_disp_get_layer_sys(d));
    if (screens) {
        *screens = d->screen_cnt;
    }
    if (active) {
        *active = count_tree(lv_scr_act());
    }
    return total;
}

static void print_objcount(const char *tag)
{
    uint32_t screens = 0, active = 0;
    const uint32_t total = objcount(&screens, &active);
    printf("KIT objcount%s total=%lu screens=%lu active=%lu depth=%d editor=%d int_free=%u psram_free=%u\n", tag,
           (unsigned long)total, (unsigned long)screens, (unsigned long)active, kit_depth(),
           kit_editor_active() ? kit_editor_active()->editor : 0,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

/* ---- hit areas ---- */

typedef struct {
    int targets, small, keys, small_keys, offscreen;
} hits_t;

static const char *obj_name(lv_obj_t *o, char *buf, size_t n)
{
    if (!kit_gallery_up()) {
        snprintf(buf, n, "(target)");
        return buf;
    }
    if (lv_obj_check_type(o, &lv_label_class)) {
        snprintf(buf, n, "%s", lv_label_get_text(o));
        return buf;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(o); i++) {
        lv_obj_t *c = lv_obj_get_child(o, (int32_t)i);
        if (lv_obj_check_type(c, &lv_label_class)) {
            snprintf(buf, n, "%s", lv_label_get_text(c));
            return buf;
        }
        for (uint32_t j = 0; j < lv_obj_get_child_cnt(c); j++) {
            lv_obj_t *g = lv_obj_get_child(c, (int32_t)j);
            if (lv_obj_check_type(g, &lv_label_class)) {
                snprintf(buf, n, "%s", lv_label_get_text(g));
                return buf;
            }
        }
    }
    snprintf(buf, n, "(%s)", lv_obj_check_type(o, &lv_keyboard_class) ? "keyboard"
                             : lv_obj_check_type(o, &lv_btnmatrix_class) ? "keypad" : "object");
    return buf;
}

/* Each key of a button matrix with the area a press selects it in: get_button_from_point() in
 * lv_btnmatrix.c widens a key by half the gap inside the matrix and by the matrix padding (at
 * most LV_DPI_DEF / 10) at its edges. Clipped to the screen, which a finger cannot leave. */
static void print_keys(lv_obj_t *m, hits_t *h)
{
    lv_btnmatrix_t *b = (lv_btnmatrix_t *)m;
    const lv_coord_t emax = LV_DPI_DEF / 10;
    lv_coord_t prow = lv_obj_get_style_pad_row(m, LV_PART_MAIN);
    lv_coord_t pcol = lv_obj_get_style_pad_column(m, LV_PART_MAIN);
    prow = LV_MIN(prow / 2 + 1 + (prow & 1), emax);
    pcol = LV_MIN(pcol / 2 + 1 + (pcol & 1), emax);
    const lv_coord_t pl = lv_obj_get_style_pad_left(m, LV_PART_MAIN), pr = lv_obj_get_style_pad_right(m, LV_PART_MAIN);
    const lv_coord_t pt = lv_obj_get_style_pad_top(m, LV_PART_MAIN), pb = lv_obj_get_style_pad_bottom(m, LV_PART_MAIN);
    const lv_coord_t ow = lv_obj_get_width(m), oh = lv_obj_get_height(m);
    for (uint16_t i = 0; i < b->btn_cnt; i++) {
        if (b->ctrl_bits[i] & LV_BTNMATRIX_CTRL_HIDDEN) {
            continue;
        }
        const lv_area_t *k = &b->button_areas[i];
        lv_area_t a;
        a.x1 = m->coords.x1 + k->x1 - (k->x1 <= pl ? LV_MIN(pl, emax) : pcol);
        a.y1 = m->coords.y1 + k->y1 - (k->y1 <= pt ? LV_MIN(pt, emax) : prow);
        a.x2 = m->coords.x1 + k->x2 + (k->x2 >= ow - pr - 2 ? LV_MIN(pr, emax) : pcol);
        a.y2 = m->coords.y1 + k->y2 + (k->y2 >= oh - pb - 2 ? LV_MIN(pb, emax) : prow);
        a.x1 = LV_MAX(a.x1, 0);
        a.y1 = LV_MAX(a.y1, 0);
        a.x2 = LV_MIN(a.x2, UI_W - 1);
        a.y2 = LV_MIN(a.y2, UI_H - 1);
        const lv_coord_t w = lv_area_get_width(&a), hh = lv_area_get_height(&a);
        const bool small = w < UI_HIT_MIN || hh < UI_HIT_MIN;
        const char *t = lv_btnmatrix_get_btn_text(m, i);
        char name[8];
        const kit_key_t key = kit_kb_key(t);
        if (key.kind == KIT_KEY_BACKSPACE) {
            snprintf(name, sizeof(name), "BS");
        } else if (key.kind == KIT_KEY_OK) {
            snprintf(name, sizeof(name), "OK");
        } else if (t && !strcmp(t, " ")) {
            snprintf(name, sizeof(name), "SPACE");
        } else {
            snprintf(name, sizeof(name), "%s", t ? t : "?");
        }
        printf("KITKEY \"%s\" x=%d y=%d w=%d h=%d%s\n", name, a.x1, a.y1, w, hh, small ? " SMALL" : "");
        h->keys++;
        h->small_keys += small;
    }
}

static lv_obj_tree_walk_res_t hits_cb(lv_obj_t *o, void *ud)
{
    hits_t *h = ud;
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
        return LV_OBJ_TREE_WALK_SKIP_CHILDREN;
    }
    if (!lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE) || lv_obj_get_parent(o) == NULL) {
        return LV_OBJ_TREE_WALK_NEXT;
    }
    if (!lv_obj_is_visible(o)) {
        h->offscreen++;
        return LV_OBJ_TREE_WALK_NEXT;
    }
    lv_area_t a;
    lv_obj_get_click_area(o, &a);
    const lv_coord_t w = lv_area_get_width(&a), hh = lv_area_get_height(&a);
    /* The same search a press runs: the centre and four points 2 px inside the corners that are
     * on the screen. */
    const lv_point_t pts[5] = {
        {(lv_coord_t)((a.x1 + a.x2) / 2), (lv_coord_t)((a.y1 + a.y2) / 2)},
        {(lv_coord_t)LV_MAX(a.x1 + 2, 0), (lv_coord_t)LV_MAX(a.y1 + 2, 0)},
        {(lv_coord_t)LV_MIN(a.x2 - 2, UI_W - 1), (lv_coord_t)LV_MAX(a.y1 + 2, 0)},
        {(lv_coord_t)LV_MAX(a.x1 + 2, 0), (lv_coord_t)LV_MIN(a.y2 - 2, UI_H - 1)},
        {(lv_coord_t)LV_MIN(a.x2 - 2, UI_W - 1), (lv_coord_t)LV_MIN(a.y2 - 2, UI_H - 1)},
    };
    int self = 0;
    for (int i = 0; i < 5; i++) {
        lv_point_t p = pts[i];
        lv_obj_t *hit = lv_indev_search_obj(lv_layer_top(), &p);
        if (!hit) {
            hit = lv_indev_search_obj(lv_scr_act(), &p);
        }
        self += hit == o;
    }
    char name[40];
    const bool small = w < UI_HIT_MIN || hh < UI_HIT_MIN;
    printf("KITHIT \"%s\" x=%d y=%d w=%d h=%d probes_on_target=%d/5%s\n", obj_name(o, name, sizeof(name)), a.x1, a.y1, w,
           hh, self, small ? " SMALL" : "");
    h->targets++;
    h->small += small;
    if (lv_obj_check_type(o, &lv_btnmatrix_class) || lv_obj_check_type(o, &lv_keyboard_class)) {
        print_keys(o, h);
    }
    return LV_OBJ_TREE_WALK_NEXT;
}

static void print_hits(void)
{
    hits_t h = {0};
    lv_obj_tree_walk(lv_scr_act(), hits_cb, &h);
    lv_obj_tree_walk(lv_layer_top(), hits_cb, &h);
    printf("KITHITS targets=%d small=%d keys=%d small_keys=%d offscreen=%d (minimum %d px)\n", h.targets, h.small,
           h.keys, h.small_keys, h.offscreen, UI_HIT_MIN);
}

/* ---- the command ---- */

static void usage(void)
{
    printf("usage: kit gallery <1-%d> | close | preempt [page] | objcount | cycle <n> [page] | stack | status | hits |\n"
           "  tap <x> <y> [ms] | drag <x> <y> <x2> <y2> <ms> | type <text> | ok\n",
           kit_gallery_pages());
}

bool console_kit_cmd(char *line)
{
    if (!strncmp(line, "help", 4) && (line[4] == '\0' || line[4] == ' ')) {
        printf("  kit gallery <n> | close | preempt [page] | objcount | cycle <n> [page] | stack | status | hits |\n"
               "  tap <x> <y> [ms] |\n"
               "  drag <x> <y> <x2> <y2> <ms> | type <text> | ok   (settings kit)\n");
        return false;
    }
    if (strncmp(line, "kit", 3) || (line[3] != '\0' && line[3] != ' ')) {
        return false;
    }
    char *args = line + 3;
    while (*args == ' ') {
        args++;
    }
    char sub[12] = {0};
    size_t n = strcspn(args, " ");
    if (n >= sizeof(sub)) {
        n = sizeof(sub) - 1;
    }
    memcpy(sub, args, n);
    char *rest = args + strcspn(args, " ");
    if (*rest == ' ') {
        rest++;
    }

    if (!ui_up()) {
        printf("KIT UI not up yet\n");
        return true;
    }
    if (!strcmp(sub, "stack")) {
        TaskHandle_t t = xTaskGetHandle("taskLVGL");
        if (!t) {
            printf("KIT stack: taskLVGL not found\n");
        } else {
            printf("KIT stack taskLVGL high_water_free=%u bytes (B5: under 1536 means grow it)\n",
                   (unsigned)uxTaskGetStackHighWaterMark(t));
        }
        return true;
    }
    if (!sub[0]) {
        usage();
        return true;
    }
    if (!ui_lock(1000)) {
        printf("KIT LVGL lock not obtained\n");
        return true;
    }
    kit_touch_activity();
    if (!strcmp(sub, "gallery")) {
        const int p = atoi(rest);
        if (!kit_gallery_open(p)) {
            printf("KIT gallery: page 1-%d\n", kit_gallery_pages());
        }
    } else if (!strcmp(sub, "close")) {
        kit_close_all();
    } else if (!strcmp(sub, "preempt")) {
        /* What the alarm takeover does once an alarm is acted on: ui_show_home() deletes the
         * active screen, here a kit page or the keyboard over one. "kit objcount" afterwards must read
         * the baseline. */
        const int p = *rest ? atoi(rest) : 10;
        if (kit_gallery_open(p)) {
            ui_show_home();
            printf("KIT preempt: gallery %d opened, home shown over it\n", p);
        } else {
            printf("usage: kit preempt [page 1-%d]\n", kit_gallery_pages());
        }
    } else if (!strcmp(sub, "objcount")) {
        print_objcount("");
    } else if (!strcmp(sub, "cycle")) {
        int cycles = 0, p = 1;
        sscanf(rest, "%d %d", &cycles, &p);
        if (cycles <= 0 || p < 1 || p > kit_gallery_pages()) {
            printf("usage: kit cycle <n> [page 1-%d]\n", kit_gallery_pages());
        } else {
            kit_close_all();
            const uint32_t before = objcount(NULL, NULL);
            const size_t int0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            const size_t ps0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
            uint32_t peak = before;
            for (int i = 0; i < cycles; i++) {
                kit_gallery_open(p);
                const uint32_t c = objcount(NULL, NULL);
                if (c > peak) {
                    peak = c;
                }
                kit_close_all();
            }
            const uint32_t after = objcount(NULL, NULL);
            printf("KIT cycle n=%d page=%d before=%lu open=%lu after=%lu delta=%ld int_free %u->%u psram_free %u->%u\n",
                   cycles, p, (unsigned long)before, (unsigned long)peak, (unsigned long)after,
                   (long)after - (long)before, (unsigned)int0, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                   (unsigned)ps0, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        }
    } else if (!strcmp(sub, "status")) {
        kit_page_t *ed = kit_editor_active();
        kit_page_t *top = kit_top_page();
        printf("KIT status depth=%d editor=%d gallery=%d active_is_kit=%d overlay=%d idle_ms=%lu taps_pending=%d\n",
               kit_depth(), ed ? ed->editor : 0, kit_gallery_up(),
               (ed && lv_scr_act() == ed->scr) || (top && lv_scr_act() == top->scr), kit_overlay_up(),
               (unsigned long)lv_disp_get_inactive_time(NULL), kit_tap_pending());
    } else if (!strcmp(sub, "hits")) {
        print_hits();
    } else if (!strcmp(sub, "tap")) {
        int x = -1, y = -1, ms = 0;
        sscanf(rest, "%d %d %d", &x, &y, &ms);
        if (x < 0 || y < 0 || x >= UI_W || y >= UI_H || ms < 0 || ms > 20000) {
            printf("usage: kit tap <x 0-%d> <y 0-%d> [press ms]\n", UI_W - 1, UI_H - 1);
        } else if (!kit_tap_queue((int16_t)x, (int16_t)y, (uint16_t)ms)) {
            printf("KIT tap queue full\n");
        } else {
            printf("KIT tap %d,%d for %d ms queued\n", x, y, ms ? ms : 80);
        }
    } else if (!strcmp(sub, "drag")) {
        int x = -1, y = -1, x2 = -1, y2 = -1, ms = 0;
        sscanf(rest, "%d %d %d %d %d", &x, &y, &x2, &y2, &ms);
        if (x < 0 || y < 0 || x2 < 0 || y2 < 0 || x >= UI_W || x2 >= UI_W || y >= UI_H || y2 >= UI_H || ms <= 0 ||
            ms > 20000) {
            printf("usage: kit drag <x> <y> <x2> <y2> <ms>\n");
        } else if (!kit_tap_drag((int16_t)x, (int16_t)y, (int16_t)x2, (int16_t)y2, (uint16_t)ms)) {
            printf("KIT tap queue full\n");
        } else {
            printf("KIT drag %d,%d -> %d,%d over %d ms queued\n", x, y, x2, y2, ms);
        }
    } else if (!strcmp(sub, "type")) {
        /* The text stays out of every log line, and out of the line buffer once copied. */
        kit_gallery_expect(rest);
        kit_tap_type(rest, false);
        memset(rest, 0, strlen(rest));
    } else if (!strcmp(sub, "ok")) {
        kit_tap_type("", true);
    } else {
        usage();
    }
    ui_unlock();
    return true;
}
