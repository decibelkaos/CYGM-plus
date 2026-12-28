/*
 * Time zone (TIME-1): "From your place", which opens the place search (choosing a place sets its
 * zone), or a choice from the zone table, grouped by the region before the "/" (the current zone's
 * region first, its list opened on the current zone), every row showing the zone's UTC offset now
 * (its POSIX rule, evaluated here without touching the TZ the core has set). The region list and a
 * region's zones share one page, so the page stack stays three deep under Settings > Time and place.
 */
#include "scr_settings.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cygm_model.h"
#include "cygm_ops.h"
#include "scr_setup_logic.h"
#include "tz_rules.h"
#include "ui_theme.h"

#define MAX_ZONES   256
#define MAX_REGIONS 12

typedef struct {
    char name[16];
    int count;
} region_t;

typedef struct {
    lv_obj_t *body;
    int nz, nr;
    const char *zone[MAX_ZONES];
    int32_t off[MAX_ZONES];
    region_t region[MAX_REGIONS];
    int order[MAX_ZONES];          /* the zones of the region shown, by city */
    int norder;
    char current[64];
} tzp_t;

static tzp_t *s_tz;
static scr_flow_t s_flow;

static const char *region_label(const char *r)
{
    if (!strcmp(r, "America")) {
        return "Americas";
    }
    if (!strcmp(r, "Indian")) {
        return "Indian Ocean";
    }
    return r;
}

static bool in_region(const char *zone, const char *region)
{
    const size_t n = setup_tz_region_len(zone);
    return n == strlen(region) && strncmp(zone, region, n) == 0;
}

static void load(tzp_t *T)
{
    cygm_snapshot_t s;
    const time_t now = cygm_get_snapshot(&s) ? s.now : 0;
    size_t off = 0, got;
    const char *chunk[32];
    while (T->nz < MAX_ZONES && (got = cygm_tz_list(chunk, 32, off)) > 0) {
        for (size_t i = 0; i < got && T->nz < MAX_ZONES; i++) {
            T->zone[T->nz] = chunk[i];
            int32_t o = 0;
            setup_tz_offset(tz_posix_lookup(chunk[i]), now, &o);
            T->off[T->nz++] = o;
        }
        off += got;
    }
    for (int z = 0; z < T->nz; z++) {
        const size_t n = setup_tz_region_len(T->zone[z]);
        int r = 0;
        while (r < T->nr && !(strlen(T->region[r].name) == n && !strncmp(T->region[r].name, T->zone[z], n))) {
            r++;
        }
        if (r == T->nr) {
            if (T->nr == MAX_REGIONS || n >= sizeof(T->region[0].name)) {
                continue;
            }
            memcpy(T->region[r].name, T->zone[z], n);
            T->region[r].name[n] = '\0';
            T->nr++;
        }
        T->region[r].count++;
    }
    cygm_setting_get_s(CYGM_SETTING_PLACE_TIMEZONE, T->current, sizeof(T->current));
    /* Regions alphabetically, the current zone's region first: a change is most often to a city near by. */
    for (int i = 1; i < T->nr; i++) {
        region_t k = T->region[i];
        const bool k_cur = in_region(T->current, k.name);
        int j = i - 1;
        while (j >= 0 && !in_region(T->current, T->region[j].name) &&
               (k_cur || strcmp(T->region[j].name, k.name) > 0)) {
            T->region[j + 1] = T->region[j];
            j--;
        }
        T->region[j + 1] = k;
    }
}

/* ---- rows ---- */

static void v_current(char *buf, size_t n, void *ctx)
{
    (void)ctx;
    scr_fmt_zone(buf, n);
}

static void v_auto(char *buf, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(buf, n, "Choose a place: its time zone comes with it");
}

static void v_region(char *buf, size_t n, void *ctx)
{
    const int r = (int)(intptr_t)ctx;
    if (s_tz && r >= 0 && r < s_tz->nr) {
        if (in_region(s_tz->current, s_tz->region[r].name)) {
            char city[48];
            setup_tz_city(s_tz->current, city, sizeof(city));
            snprintf(buf, n, "%d zones, now %s", s_tz->region[r].count, city);
        } else {
            snprintf(buf, n, "%d zones", s_tz->region[r].count);
        }
    } else if (s_tz) {
        snprintf(buf, n, "%d regions", s_tz->nr);
    }
}

static void v_zone(char *buf, size_t n, void *ctx)
{
    const int z = (int)(intptr_t)ctx;
    if (!s_tz || z < 0 || z >= s_tz->nz) {
        buf[0] = '\0';
        return;
    }
    char o[16];
    setup_fmt_utc_offset(s_tz->off[z], o, sizeof(o));
    snprintf(buf, n, "%s%s", o, strcmp(s_tz->zone[z], s_tz->current) ? "" : ", current");
}

static void show(void *arg);

static void o_region(void *ctx)
{
    scr_later(show, ctx);
}

static void o_regions(void *ctx)
{
    (void)ctx;
    scr_later(show, (void *)(intptr_t)-1);
}

static void auto_close(void *arg)
{
    (void)arg;
    if (!s_tz) {
        return;
    }
    const ui_flow_t f = s_flow.f;
    const bool had = s_flow.has;
    s_flow.has = false;
    kit_page_close();
    scr_location_open(had ? &f : NULL);
}

static void o_auto(void *ctx)
{
    (void)ctx;
    scr_later(auto_close, NULL);
}

/* The zone before the last change, for the toast's Undo (it outlives the page). */
static char s_undo_zone[64];

static void zone_undo(void *ctx)
{
    (void)ctx;
    const cygm_set_err_t err = cygm_setting_set_s(CYGM_SETTING_PLACE_TIMEZONE, s_undo_zone);
    printf("SETUP zone undo%s\n", err == CYGM_SET_OK ? "" : " (refused)");
}

static void zone_close(void *arg)
{
    const int z = (int)(intptr_t)arg;
    if (!s_tz || z < 0 || z >= s_tz->nz) {
        return;
    }
    const bool wizard = scr_flow_wizard(&s_flow);
    char msg[96];
    snprintf(msg, sizeof(msg), "Time zone changed to %s.", s_tz->zone[z]);
    /* No Undo back to no zone at all: the clock would fall back to the factory zone. */
    const bool undo = s_tz->current[0] && strcmp(s_tz->current, s_tz->zone[z]) != 0;
    snprintf(s_undo_zone, sizeof(s_undo_zone), "%s", s_tz->current);
    kit_page_close();
    if (wizard) {
        scr_flow_exit(&s_flow, UI_FLOW_NEXT);
    } else {
        kit_toast(msg, undo ? zone_undo : NULL, NULL);
    }
}

static void o_zone(void *ctx)
{
    const int z = (int)(intptr_t)ctx;
    if (!s_tz || z < 0 || z >= s_tz->nz) {
        return;
    }
    const cygm_set_err_t err = cygm_setting_set_s(CYGM_SETTING_PLACE_TIMEZONE, s_tz->zone[z]);
    /* A zone says roughly where the user is, and so does its table index: neither is logged. */
    printf("SETUP zone chosen%s\n", err == CYGM_SET_OK ? "" : " (refused)");
    if (err != CYGM_SET_OK) {
        kit_toast("Could not change that", NULL, NULL);
        return;
    }
    scr_later(zone_close, ctx);
}

/* Rebuilds the page body: the regions (arg -1) or one region's zones. Runs outside any event of
 * the rows it deletes. */
static void show(void *arg)
{
    tzp_t *T = s_tz;
    if (!T) {
        return;
    }
    const int r = (int)(intptr_t)arg;
    lv_obj_clean(T->body);
    lv_obj_t *current = NULL;
    if (r < 0 || r >= T->nr) {
        kit_row_info(T->body, "Current time zone", v_current);
        kit_row_nav(T->body, "From your place", v_auto, o_auto, NULL);
        for (int i = 0; i < T->nr; i++) {
            kit_row_nav(T->body, region_label(T->region[i].name), v_region, o_region, (void *)(intptr_t)i);
        }
    } else {
        kit_row_nav(T->body, "All regions", v_region, o_regions, (void *)(intptr_t)-1);
        T->norder = 0;
        char a[48], b[48];
        for (int z = 0; z < T->nz; z++) {
            if (!in_region(T->zone[z], T->region[r].name)) {
                continue;
            }
            int j = T->norder++;
            setup_tz_city(T->zone[z], a, sizeof(a));
            while (j > 0) {
                setup_tz_city(T->zone[T->order[j - 1]], b, sizeof(b));
                if (strcmp(b, a) <= 0) {
                    break;
                }
                T->order[j] = T->order[j - 1];
                j--;
            }
            T->order[j] = z;
        }
        for (int i = 0; i < T->norder; i++) {
            setup_tz_city(T->zone[T->order[i]], a, sizeof(a));
            lv_obj_t *row = kit_row_nav(T->body, a, v_zone, o_zone, (void *)(intptr_t)T->order[i]);
            if (!strcmp(T->zone[T->order[i]], T->current)) {
                current = row;
            }
        }
    }
    lv_obj_scroll_to_y(T->body, 0, LV_ANIM_OFF);
    /* A region's list opens on the current zone, so a city near by is a short drag away. */
    if (current) {
        lv_obj_update_layout(T->body);
        lv_obj_scroll_to_view(current, LV_ANIM_OFF);
    }
}

static void body_delete_cb(lv_event_t *e)
{
    tzp_t *T = lv_event_get_user_data(e);
    if (lv_event_get_target(e) != T->body) {
        return;
    }
    if (s_tz == T) {
        s_tz = NULL;
    }
    lv_mem_free(T);
}

static void on_back(void *c) { (void)c; scr_flow_exit(&s_flow, UI_FLOW_BACK); }
/* Next with no zone at all leaves the step undone, so the Finish setup chip stays. */
static void on_next(void *c)
{
    (void)c;
    char tz[64] = "";
    const bool read = cygm_setting_get_s(CYGM_SETTING_PLACE_TIMEZONE, tz, sizeof(tz));
    scr_flow_exit(&s_flow, (read && !tz[0]) ? UI_FLOW_SKIP : UI_FLOW_NEXT);
}
static void on_skip(void *c) { (void)c; scr_flow_exit(&s_flow, UI_FLOW_SKIP); }

void scr_zone_open(const ui_flow_t *flow)
{
    scr_flow_keep(&s_flow, flow);
    const bool wizard = scr_flow_wizard(&s_flow);
    tzp_t *T = lv_mem_alloc(sizeof(*T));
    if (!T) {
        scr_flow_exit(&s_flow, UI_FLOW_BACK);
        return;
    }
    memset(T, 0, sizeof(*T));
    const kit_page_opts_t o = scr_flow_opts(&s_flow, on_back, on_next, on_skip);
    lv_obj_t *b = kit_page_open(wizard ? "Choose your time zone" : "Time zone", &o);
    if (!b) {
        lv_mem_free(T);
        scr_flow_exit(&s_flow, UI_FLOW_BACK);
        return;
    }
    T->body = b;
    s_tz = T;
    lv_obj_add_event_cb(b, body_delete_cb, LV_EVENT_DELETE, T);
    load(T);
    show((void *)(intptr_t)-1);
    printf("SETUP time zone open: %d zones in %d regions%s\n", T->nz, T->nr, wizard ? " (wizard)" : "");
}
