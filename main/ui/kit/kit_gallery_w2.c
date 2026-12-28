/*
 * Gallery pages 20-26: the Wave 2 widgets (kit_widgets.h) on demo values, so the renders and the
 * simulator exercise them without the alarm screens: tiles, the large stepper in both units, with a
 * switch, wrapping minutes and a fixed state, chips, and the two-button card. Nothing here changes a real
 * setting.
 */
#include "kit_internal.h"
#include "kit_widgets.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    int32_t low, high, urgent_low, quiet_start;
    bool low_on;
    int8_t how, volume;
} wdemo_t;

static wdemo_t *W;                 /* PSRAM, allocated on the first gallery open */

bool kit_gallery_w2_reset(void)
{
    if (!W) {
        W = lv_mem_alloc(sizeof(*W));
        if (!W) {
            return false;
        }
    }
    *W = (wdemo_t){.low = 80, .high = 180, .urgent_low = 55, .quiet_start = 1380, .low_on = true, .how = 0,
                   .volume = 2};
    return true;
}

static void glu(int32_t v, char *out, size_t n)
{
    const bool mmol = kit_units_mmol();
    char g[12];
    kit_fmt_glucose((int)v, mmol, g, sizeof(g));
    snprintf(out, n, "%s %s", g, mmol ? "mmol/L" : "mg/dL");
}

/* ---- tiles ---- */

static kit_tile_tone_t st_urgent_low(char *out, size_t n, void *ctx)
{
    (void)ctx;
    char v[24];
    glu(W->urgent_low, v, sizeof(v));
    snprintf(out, n, "%s, always on", v);
    return KIT_TILE_NORMAL;
}

static kit_tile_tone_t st_low(char *out, size_t n, void *ctx)
{
    (void)ctx;
    if (!W->low_on) {
        snprintf(out, n, "Off");
        return KIT_TILE_ATTENTION;
    }
    char v[24];
    glu(W->low, v, sizeof(v));
    snprintf(out, n, "%s, on", v);
    return KIT_TILE_NORMAL;
}

static kit_tile_tone_t st_high(char *out, size_t n, void *ctx)
{
    (void)ctx;
    char v[24];
    glu(W->high, v, sizeof(v));
    snprintf(out, n, "%s, on", v);
    return KIT_TILE_NORMAL;
}

/* The longest status the alarm screens write: 28 characters in mmol/L, cut with dots in a tile. */
static kit_tile_tone_t st_urgent_high(char *out, size_t n, void *ctx)
{
    (void)ctx;
    char v[24];
    glu(250, v, sizeof(v));
    snprintf(out, n, "%s, silent at night", v);
    return KIT_TILE_NORMAL;
}

static kit_tile_tone_t st_text(char *out, size_t n, void *ctx)
{
    const char *t = ctx;
    snprintf(out, n, "%s", t + 1);   /* first character: 'A' attention, 'N' normal */
    return t[0] == 'A' ? KIT_TILE_ATTENTION : KIT_TILE_NORMAL;
}

static void open_low(void *ctx);

static void tile_say(void *ctx)
{
    printf("KIT gallery tile: %s\n", (const char *)ctx + 1);
}

static void page_tiles_note(const char *title, const char *note)
{
    lv_obj_t *b = kit_page_open(title, NULL);
    if (!b) {
        return;
    }
    if (note) {
        kit_note(b, note);
    }
    kit_tile(b, "Urgent low", st_urgent_low, tile_say, (void *)"Nurgent low");
    kit_tile(b, "Low", st_low, open_low, NULL);
    kit_tile(b, "High", st_high, tile_say, (void *)"Nhigh");
    kit_tile(b, "Urgent high", st_urgent_high, tile_say, (void *)"Nurgent high");
    kit_tile(b, "No data", st_text, tile_say, (void *)"NAfter 20 min, on, repeats every 5 min until seen");
    kit_tile(b, "Predicted low", st_text, tile_say, (void *)"AScreen only, no sound");
    kit_tile(b, "Quiet hours", st_text, tile_say, (void *)"N22:00 to 07:00");
    kit_tile(b, "Sound and repeat", st_text, tile_say, (void *)"NSnooze 30 min, louder on");
}

static void page_tiles(void)
{
    page_tiles_note("Gallery 20: tiles", NULL);
}

/* ---- the large stepper ---- */

static int32_t low_min(void *ctx)
{
    (void)ctx;
    return W->urgent_low + 10;
}

static int32_t low_max(void *ctx)
{
    (void)ctx;
    return W->high - 10;
}

static void low_sentence(int32_t v, char *out, size_t n, void *ctx)
{
    (void)ctx;
    char g[24];
    glu(v, g, sizeof(g));
    if (W->low_on) {
        snprintf(out, n, "You will hear this at or below %s.", g);
    } else {
        snprintf(out, n, "Off: nothing will sound at %s.", g);
    }
}

static void low_refused(int32_t v, bool at_max, char *out, size_t n, void *ctx)
{
    (void)ctx;
    char g[24], why[24];
    glu(v, g, sizeof(g));
    glu(at_max ? W->high : W->urgent_low, why, sizeof(why));
    snprintf(out, n, "%s allowed: %s, because %s is %s", at_max ? "Highest" : "Lowest", g,
             at_max ? "High" : "Urgent low", why);
}

/* A range bar: a track from 40 to 400 mg/dL and the edited marker. */
static void low_draft(int32_t v, lv_obj_t *bar, void *ctx)
{
    (void)ctx;
    if (!bar) {
        return;
    }
    if (lv_obj_get_child_cnt(bar) == 0) {
        lv_obj_t *track = ui_plain(bar);
        lv_obj_set_size(track, LV_PCT(100), 8);
        lv_obj_align(track, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_style_radius(track, 4, 0);
        lv_obj_set_style_bg_color(track, lv_color_hex(CYGM_BTN_BG), 0);
        lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
        lv_obj_t *mark = ui_plain(bar);
        lv_obj_set_size(mark, 6, 28);
        lv_obj_set_style_radius(mark, 3, 0);
        lv_obj_set_style_bg_color(mark, lv_color_hex(COLOR_YELLOW), 0);
        lv_obj_set_style_bg_opa(mark, LV_OPA_COVER, 0);
    }
    lv_obj_update_layout(bar);
    const lv_coord_t w = lv_obj_get_width(bar) - 6;
    lv_obj_t *mark = lv_obj_get_child(bar, 1);
    lv_obj_set_pos(mark, (lv_coord_t)((v - 40) * w / 360), 2);
}

static bool low_get(void *ctx)
{
    (void)ctx;
    return W->low_on;
}

static void low_turn_off(void *ctx)
{
    (void)ctx;
    W->low_on = false;
    printf("KIT gallery: Low turned off\n");
    kit_toast("Low turned off.", NULL, NULL);
}

static void low_set(bool on, void *ctx)
{
    (void)ctx;
    if (on) {
        W->low_on = true;
        printf("KIT gallery: Low turned on\n");
        kit_toast("Low turned on.", NULL, NULL);
        return;
    }
    /* The safe answer carries the accent. */
    kit_choice_card_ex("Turn off Low?", "You will not hear Low until you turn it back on. The Alarms page will say Off.",
                       "Turn off", "Keep on", low_turn_off, NULL, NULL, true);
}

static const char *const HOW[] = {"Sound and screen", "Screen only"};
static const char *const VOL[] = {"1", "2", "3", "4", "5"};

static bool pick_how(uint8_t i, void *ctx)
{
    (void)ctx;
    W->how = (int8_t)i;
    printf("KIT gallery: how %u\n", (unsigned)i);
    return true;
}

static bool pick_vol(uint8_t i, void *ctx)
{
    (void)ctx;
    W->volume = (int8_t)i;
    printf("KIT gallery: volume %u\n", (unsigned)i + 1);
    return true;
}

static void v_tone(char *out, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(out, n, "Chime (gentle)");
}

static void low_extras(lv_obj_t *body, void *ctx)
{
    (void)ctx;
    kit_row_chips(body, "How it alerts", HOW, 2, W->how, pick_how, NULL);
    kit_row_nav(body, "Tone", v_tone, NULL, NULL);
    kit_row_chips(body, "Volume", VOL, 5, W->volume, pick_vol, NULL);
    /* A settings row in the extras: its toast on this page is text only (no Undo over the + key). */
    const kit_row_opts_t every = {.unit = " min"};
    kit_row_bound(body, "Repeat every", kit_gallery_w2_extra, kit_gallery_store_of(kit_gallery_w2_extra), &every);
}

/* Low lives in the gallery's store, which reports applied changes like the settings service, so the Save
 * toast waits for the change to apply (and says "Could not save" when the store fails it). */
static bool low_save(int32_t v, void *ctx)
{
    (void)ctx;
    const kit_store_t *st = kit_gallery_store_of(kit_gallery_w2_low);
    if (!st || st->set(kit_gallery_w2_low, v) != CYGM_SET_OK) {
        return false;
    }
    int32_t now = W->low;
    st->get(kit_gallery_w2_low, &now);
    W->low = now;
    printf("KIT gallery: Low saved %ld\n", (long)v);
    return true;
}

static void open_low(void *ctx)
{
    (void)ctx;
    const kit_stepper_req_t r = {
        .title = "Low", .value = W->low, .def = 80, .glucose = true, .min = 40, .max = 400,
        .min_of = low_min, .max_of = low_max, .sentence = low_sentence, .refused = low_refused,
        .has_bar = true, .on_draft = low_draft, .build_extras = low_extras,
        .has_switch = true, .switch_get = low_get, .switch_set = low_set,
        .on_save = low_save, .setting = kit_gallery_w2_low,
    };
    kit_stepper_open(&r);
}

static void minutes_fmt(int32_t v, char *out, size_t n, void *ctx)
{
    (void)ctx;
    kit_fmt_minutes(v, kit_clock_24h(), out, n);
}

static bool quiet_save(int32_t v, void *ctx)
{
    (void)ctx;
    W->quiet_start = v;
    printf("KIT gallery: quiet start saved %ld\n", (long)v);
    return true;
}

static void open_quiet(void)
{
    const kit_stepper_req_t r = {
        .title = "Quiet hours start", .value = W->quiet_start, .def = 1320, .wrap = true, .step = 15,
        .step_fast = 60, .min = 0, .max = 1435, .format = minutes_fmt, .on_save = quiet_save,
    };
    kit_stepper_open(&r);
}

static int32_t ul_max(void *ctx)
{
    (void)ctx;
    return W->low - 10;
}

static void ul_sentence(int32_t v, char *out, size_t n, void *ctx)
{
    (void)ctx;
    char g[24];
    glu(v, g, sizeof(g));
    snprintf(out, n, "This alarm always sounds at or below %s. The factory value is 55 mg/dL.", g);
}

static bool ul_save(int32_t v, void *ctx)
{
    (void)ctx;
    W->urgent_low = v;
    return true;
}

static void open_urgent_low(void)
{
    const kit_stepper_req_t r = {
        .title = "Urgent low", .value = W->urgent_low, .def = 55, .glucose = true, .min = 40, .max = 90,
        .max_of = ul_max, .sentence = ul_sentence, .fixed_state = "Always on", .on_save = ul_save,
    };
    kit_stepper_open(&r);
}

/* ---- minutes in steps of 5: a typed value must land on the grid ---- */

static int32_t s_nodata = 20;

static void nodata_sentence(int32_t v, char *out, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(out, n, "The alarm sounds when no reading has come for %ld min.", (long)v);
}

static bool nodata_save(int32_t v, void *ctx)
{
    (void)ctx;
    s_nodata = v;
    printf("KIT gallery: no data saved %ld\n", (long)v);
    return true;
}

static void open_nodata(void)
{
    s_nodata = 20;
    const kit_stepper_req_t r = {
        .title = "No data alarm after", .value = s_nodata, .def = 20, .step = 5, .step_fast = 15, .min = 10,
        .max = 60, .unit = " min", .sentence = nodata_sentence, .on_save = nodata_save,
    };
    kit_stepper_open(&r);
}

/* ---- chips and the choice card ---- */

static const char *const SNOOZE[] = {"5 min", "10 min", "15 min", "30 min", "60 min"};
/* A value none of the presets hold adds a sixth chip; six still share one line. */
static const char *const SNOOZE6[] = {"5 min", "10 min", "15 min", "30 min", "1 h", "45 min"};
/* Beyond six the chips wrap; a label wider than its chip is cut with dots. */
static const char *const MANY[] = {"Off", "1 min", "2 min", "5 min", "10 min", "20 min", "Screen only, quiet"};

static bool pick_say(uint8_t i, void *ctx)
{
    printf("KIT gallery: %s chip %u\n", (const char *)ctx, (unsigned)i);
    return true;
}

/* A screen whose write fails for the last chip: the highlight stays where it was. */
static bool pick_refuse_last(uint8_t i, void *ctx)
{
    (void)ctx;
    if (i == 4) {
        printf("KIT gallery: volume chip %u could not be saved\n", (unsigned)i);
        kit_toast("Could not save that change.", NULL, NULL);
        return false;
    }
    printf("KIT gallery: volume chip %u stored\n", (unsigned)i);
    return true;
}

static void page_chips(void)
{
    lv_obj_t *b = kit_page_open("Gallery 25: chips", NULL);
    if (!b) {
        return;
    }
    kit_row_chips(b, "Volume", VOL, 5, 2, pick_say, (void *)"volume");
    kit_row_chips(b, "How it alerts", HOW, 2, 0, pick_say, (void *)"how");
    kit_row_chips(b, "Snooze length (now 45 min, none of these)", SNOOZE, 5, -1, pick_say, (void *)"snooze");
    kit_row_chips(b, "Snooze length (45 min as a sixth chip)", SNOOZE6, 6, 5, pick_say, (void *)"snooze6");
    kit_row_chips(b, "Seven chips wrap", MANY, 7, 6, pick_say, (void *)"many");
    kit_row_chips(b, "Volume (5 cannot be saved)", VOL, 5, 1, pick_refuse_last, NULL);
}

static void choice_yes(void *ctx)
{
    (void)ctx;
    printf("KIT gallery choice: Turn off\n");
}

static void choice_no(void *ctx)
{
    (void)ctx;
    printf("KIT gallery choice: Keep on\n");
}

/* ---- the stepper from any depth: a page below three, the editor slot at three ---- */

static void page_depth(void);

static void open_deeper(void *ctx)
{
    (void)ctx;
    page_depth();
}

static void v_low(char *out, size_t n, void *ctx)
{
    (void)ctx;
    glu(W->low, out, n);
}

static void page_depth(void)
{
    char t[40];
    snprintf(t, sizeof(t), "Gallery 27: page %d of 3", kit_depth() + 1);
    lv_obj_t *b = kit_page_open(t, NULL);
    if (!b) {
        kit_toast("The page stack is full", NULL, NULL);
        return;
    }
    kit_row_nav(b, "Deeper", NULL, open_deeper, NULL);
    kit_row_nav(b, "Low", v_low, open_low, NULL);
}

bool kit_gallery_w2(int n)
{
    switch (n) {
    case 27:
        kit_units_force(0);
        page_depth();
        return true;
    case 30:
        kit_units_force(0);
        open_nodata();
        return true;
    case 28:
        kit_units_force(0);
        page_tiles_note("Gallery 28: a note", "Alarms sound through the speaker even when the screen is off.");
        return true;
    case 29:
        kit_units_force(0);
        page_tiles_note("Gallery 29: two-line note",
                        "Quiet hours are on: from 22:00 to 07:00 only urgent alarms sound, and every other alarm "
                        "shows on the screen until you look at it.");
        return true;
    case 20:
        kit_units_force(0);
        page_tiles();
        return true;
    case 21:
    case 22:
        kit_units_force(n == 22);
        open_low(NULL);
        return true;
    case 23:
        kit_units_force(0);
        open_quiet();
        return true;
    case 24:
        kit_units_force(1);
        open_urgent_low();
        return true;
    case 25:
        kit_units_force(0);
        page_chips();
        return true;
    case 26:
        kit_units_force(0);
        page_tiles();
        kit_choice_card("Turn off Low?", "You will not hear Low until you turn it back on. The Alarms page will say Off.",
                        "Turn off", "Keep on", choice_yes, choice_no, NULL);
        return true;
    default:
        return false;
    }
}
