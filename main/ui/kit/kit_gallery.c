/*
 * The widget gallery for screenshots ("kit gallery <n>"): every widget in every state, in both
 * units. Rows are bound to a demo store with its own descriptors, so the gallery works before the
 * settings service has descriptors and never changes a real setting: a bench run on a unit that carries
 * its owner's alarms must not touch them. Each "kit gallery" resets the demo values, so a page always
 * looks the same.
 */
#include "kit_internal.h"

#include <stdio.h>
#include <string.h>

enum {
    G_BASE = 60000,
    G_ON = G_BASE, G_OFF, G_STEP, G_STEP_MIN, G_STEP_MAX, G_GLU, G_GLU_UL, G_TIME, G_ENUM,
    G_SL, G_SL_MIN, G_SL_MAX, G_RO, G_HOLD,
    /* Page 19 and the wizard page: the "what changed" toast, through a store that reports its changes. */
    G_CLOCK24, G_SNOOZE, G_LOW_SVC, G_BRIGHT, G_KEEP,
    G_W2_LOW,   /* the large stepper's Low (kit_gallery_w2.c), watched until it applies */
    G_W2_EXTRA, /* a settings row in that stepper's extras */
    G_END
};
#define G_N (G_END - G_BASE)

static const cygm_setting_desc_t G_DESC[G_N] = {
    [G_ON - G_BASE]       = {"gallery.toggle_on", CYGM_ST_BOOL, 0, 0, 1, 1, 1, 0},
    [G_OFF - G_BASE]      = {"gallery.toggle_off", CYGM_ST_BOOL, 0, 0, 1, 0, 1, 0},
    [G_STEP - G_BASE]     = {"gallery.step", CYGM_ST_INT, 0, 5, 120, 30, 5, 0},
    [G_STEP_MIN - G_BASE] = {"gallery.step_min", CYGM_ST_INT, 0, 5, 120, 5, 5, 0},
    [G_STEP_MAX - G_BASE] = {"gallery.step_max", CYGM_ST_INT, 0, 5, 120, 120, 5, 0},
    [G_GLU - G_BASE]      = {"gallery.low_mgdl", CYGM_ST_INT, CYGM_SF_GLUCOSE, 60, 150, 80, 1, 0},
    [G_GLU_UL - G_BASE]   = {"gallery.urgent_low_mgdl", CYGM_ST_INT, CYGM_SF_GLUCOSE, 40, 90, 55, 1, 0},
    [G_TIME - G_BASE]     = {"gallery.quiet_start", CYGM_ST_INT, CYGM_SF_MINUTES, 0, 1435, 1320, 5, 0},
    [G_ENUM - G_BASE]     = {"gallery.chart_range", CYGM_ST_ENUM, 0, 0, 3, 1, 1, 0},
    [G_SL - G_BASE]       = {"gallery.brightness", CYGM_ST_INT, 0, 5, 100, 80, 5, 0},
    [G_SL_MIN - G_BASE]   = {"gallery.volume_min", CYGM_ST_INT, 0, 10, 100, 10, 5, 0},
    [G_SL_MAX - G_BASE]   = {"gallery.volume_max", CYGM_ST_INT, 0, 10, 100, 100, 5, 0},
    [G_RO - G_BASE]       = {"gallery.readonly", CYGM_ST_INT, CYGM_SF_READONLY, 0, 999, 42, 1, 0},
    [G_HOLD - G_BASE]     = {"gallery.unattended", CYGM_ST_BOOL, 0, 0, 1, 1, 1, 0},
    [G_CLOCK24 - G_BASE]  = {"gallery.clock_24h", CYGM_ST_BOOL, 0, 0, 1, 0, 1, 0},
    [G_SNOOZE - G_BASE]   = {"gallery.snooze", CYGM_ST_INT, 0, 5, 120, 30, 5, 0},
    [G_LOW_SVC - G_BASE]  = {"gallery.service_low", CYGM_ST_INT, CYGM_SF_GLUCOSE, 40, 400, 80, 1, 0},
    [G_BRIGHT - G_BASE]   = {"gallery.service_brightness", CYGM_ST_INT, 0, 5, 100, 80, 5, 0},
    [G_KEEP - G_BASE]     = {"gallery.keep_sounding", CYGM_ST_BOOL, 0, 0, 1, 0, 1, 0},
    [G_W2_LOW - G_BASE]   = {"gallery.w2_low", CYGM_ST_INT, CYGM_SF_GLUCOSE, 40, 400, 80, 1, 0},
    [G_W2_EXTRA - G_BASE] = {"gallery.w2_repeat", CYGM_ST_INT, 0, 5, 60, 10, 5, 0},
};

const cygm_setting_id_t kit_gallery_w2_low = G_W2_LOW, kit_gallery_w2_extra = G_W2_EXTRA;

static int32_t *s_val;      /* PSRAM, allocated on the first gallery open */
static uint32_t s_seq;
static cygm_setting_change_t s_last;
static bool s_have_last, s_fail_saves;
static char *s_expect;      /* what "kit type" typed, for the keyboard's match line; wiped after */

static const cygm_setting_desc_t *g_desc(cygm_setting_id_t id)
{
    return (id >= G_BASE && id < G_END) ? &G_DESC[id - G_BASE] : NULL;
}

static bool g_get(cygm_setting_id_t id, int32_t *out)
{
    if (!g_desc(id) || !s_val) {
        return false;
    }
    *out = s_val[id - G_BASE];
    return true;
}

static cygm_set_err_t g_set(cygm_setting_id_t id, int32_t v)
{
    const cygm_setting_desc_t *d = g_desc(id);
    if (!d || !s_val) {
        return CYGM_SET_BAD_ID;
    }
    if (d->flags & CYGM_SF_READONLY) {
        return CYGM_SET_READONLY;
    }
    if (v < d->min || v > d->max) {
        return CYGM_SET_RANGE;
    }
    const int32_t old = s_val[id - G_BASE];
    /* Like the service: a failed save applies to nothing (the cache keeps the old value) but is reported. */
    printf("KIT gallery set %s %ld->%ld%s\n", d->name, (long)old, (long)v, s_fail_saves ? " (not saved)" : "");
    if (!s_fail_saves) {
        s_val[id - G_BASE] = v;
    }
    s_seq++;
    s_last = (cygm_setting_change_t){.id = id, .old_i = old, .new_i = v, .seq = s_seq, .saved = !s_fail_saves};
    s_have_last = true;
    return CYGM_SET_OK;
}

static bool g_last_change(cygm_setting_change_t *out)
{
    if (s_have_last && out) {
        *out = s_last;
    }
    return s_have_last;
}

void kit_gallery_fail_saves(bool on)
{
    s_fail_saves = on;
}

static uint32_t g_seq(void)
{
    return s_seq;
}

static const kit_store_t G_STORE = {.get = g_get, .set = g_set, .seq = g_seq, .desc = g_desc};
/* The same values through a store that reports its changes, so its rows raise the "what changed" toast. */
static const kit_store_t G_STORE_TOAST = {
    .get = g_get, .set = g_set, .seq = g_seq, .desc = g_desc, .last_change = g_last_change,
};

const kit_store_t *kit_gallery_store_of(cygm_setting_id_t id)
{
    return g_desc(id) ? &G_STORE_TOAST : NULL;
}

static const char *const L_RANGE[] = {"3 hours", "6 hours", "12 hours", "24 hours"};

static bool reset_values(void)
{
    if (!s_val) {
        s_val = lv_mem_alloc(sizeof(int32_t) * G_N);
        if (!s_val) {
            return false;
        }
    }
    for (int i = 0; i < G_N; i++) {
        s_val[i] = G_DESC[i].def;
    }
    s_seq++;
    return kit_gallery_w2_reset();
}

/* ---- callbacks the gallery's rows run ---- */

static void say(void *ctx)
{
    printf("KIT gallery action: %s\n", (const char *)ctx);
}

static void undo_cb(void *ctx)
{
    (void)ctx;
    printf("KIT gallery undo ran\n");
}

static void open_page_2(void *ctx);

static void v_network(char *out, size_t n, void *ctx)
{
    (void)ctx;
    /* No middle dot: the built-in fonts have no U+00B7 (it draws nothing until the W2 fonts). */
    snprintf(out, n, "Connected, good signal");
}

/* Longer than a nav row's value line: cut with dots before the chevron. */
static void v_long(char *out, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(out, n, "Rising chime, three notes, then louder every minute until seen");
}

static void v_version(char *out, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(out, n, "Kit gallery");
}

static void v_uptime(char *out, size_t n, void *ctx)
{
    (void)ctx;
    snprintf(out, n, "%lu s", (unsigned long)(lv_tick_get() / 1000));
}

static void preview(int32_t v, bool dragging, void *ctx)
{
    (void)ctx;
    printf("KIT gallery preview %ld%s\n", (long)v, dragging ? "" : " (end)");
}

static void kb_ok(const char *text, void *ctx)
{
    (void)ctx;
    const size_t n = strlen(text);
    int match = -1;
    if (s_expect) {
        match = strcmp(text, s_expect) == 0;
        memset(s_expect, 0, strlen(s_expect));
        lv_mem_free(s_expect);
        s_expect = NULL;
    }
    printf("KIT gallery keyboard ok len=%u match=%d\n", (unsigned)n, match);
}

static void kb_cancel(void *ctx)
{
    (void)ctx;
    printf("KIT gallery keyboard cancel\n");
}

static void wiz_next(void *ctx)
{
    (void)ctx;
    printf("KIT gallery wizard: next\n");
}

static void wiz_skip(void *ctx)
{
    (void)ctx;
    printf("KIT gallery wizard: skip\n");
}

static void wiz_back(void *ctx)
{
    (void)ctx;
    printf("KIT gallery page closed (on_back)\n");
}

void kit_gallery_expect(const char *text)
{
    if (s_expect) {
        memset(s_expect, 0, strlen(s_expect));
        lv_mem_free(s_expect);
        s_expect = NULL;
    }
    const size_t n = strlen(text);
    s_expect = lv_mem_alloc(n + 1);
    if (s_expect) {
        memcpy(s_expect, text, n + 1);
    }
}

/* ---- pages ---- */

static void mark_gallery(void)
{
    kit_page_t *p = kit_bottom_page();
    if (p) {
        p->gallery = true;
    }
}

bool kit_gallery_up(void)
{
    const kit_page_t *p = kit_bottom_page();
    return p && p->gallery;
}

static lv_obj_t *page(const char *title)
{
    const kit_page_opts_t o = {.on_back = wiz_back};
    lv_obj_t *b = kit_page_open(title, &o);
    mark_gallery();
    return b;
}

static lv_obj_t *row(lv_obj_t *b, const char *title, cygm_setting_id_t id, const char *unit, uint8_t edit,
                     uint16_t hold_ms)
{
    const kit_row_opts_t o = {
        .labels = id == G_ENUM ? L_RANGE : NULL, .n_labels = id == G_ENUM ? 4 : 0, .unit = unit, .edit = edit,
        .hold_ms = hold_ms, .preview = edit == KIT_EDIT_SLIDER ? preview : NULL,
    };
    return kit_row_bound(b, title, id, &G_STORE, &o);
}

static lv_obj_t *page_rows_mgdl(void)
{
    kit_units_force(0);
    lv_obj_t *b = page("Gallery 1: setting rows");
    if (!b) {
        return NULL;
    }
    row(b, "Toggle, on", G_ON, NULL, 0, 0);
    row(b, "Toggle, off", G_OFF, NULL, 0, 0);
    row(b, "Stepper", G_STEP, " min", 0, 0);
    row(b, "Stepper at its minimum", G_STEP_MIN, " min", 0, 0);
    row(b, "Stepper at its maximum", G_STEP_MAX, " min", 0, 0);
    row(b, "Low alarm (keypad)", G_GLU, NULL, 0, 0);
    row(b, "Quiet hours start (time)", G_TIME, NULL, 0, 0);
    row(b, "Chart range (choice)", G_ENUM, NULL, 0, 0);
    row(b, "Read-only value", G_RO, NULL, 0, 0);
    kit_row_bound(b, "Low alarm (with change toast)", G_LOW_SVC, &G_STORE_TOAST, NULL);
    return b;
}

static lv_obj_t *page_rows_mmol(void)
{
    kit_units_force(1);
    lv_obj_t *b = page("Gallery 2: mmol/L, nav, actions");
    if (!b) {
        return NULL;
    }
    /* The two hold rows first, so a bench tap reaches them without scrolling. */
    kit_row_action_ex(b, "Restart", say, (void *)"restart (confirmed)", KIT_HOLD_CONFIRM,
                      "The display restarts and is back in about ten seconds. Settings are kept.");
    row(b, "Unattended stand-down", G_HOLD, NULL, 0, 3000);
    row(b, "Low alarm (keypad)", G_GLU, NULL, 0, 0);
    kit_row_nav(b, "Wi-Fi", v_network, open_page_2, NULL);
    row(b, "Urgent low (keypad)", G_GLU_UL, NULL, 0, 0);
    kit_row_nav(b, "About", NULL, open_page_2, NULL);
    kit_row_nav(b, "Tone", v_long, open_page_2, NULL);
    kit_row_action(b, "Test alarm", say, (void *)"test alarm (tap)", KIT_HOLD_NONE);
    kit_row_info(b, "Version", v_version);
    kit_row_info(b, "Up for", v_uptime);
    return b;
}

static void open_page_2(void *ctx)
{
    (void)ctx;
    if (kit_depth() < KIT_DEPTH) {
        lv_obj_t *b = page("Opened from a nav row");
        if (b) {
            kit_row_info(b, "Depth", NULL);
            row(b, "Toggle", G_ON, NULL, 0, 0);
        }
    } else {
        kit_toast("The page stack is full", NULL, NULL);
    }
}

static lv_obj_t *page_sliders(void)
{
    kit_units_force(0);
    lv_obj_t *b = page("Gallery 3: sliders, steppers");
    if (!b) {
        return NULL;
    }
    row(b, "Brightness", G_SL, "%", KIT_EDIT_SLIDER, 0);
    row(b, "Volume at its minimum", G_SL_MIN, "%", KIT_EDIT_SLIDER, 0);
    row(b, "Volume at its maximum", G_SL_MAX, "%", KIT_EDIT_SLIDER, 0);
    row(b, "Snooze length", G_STEP, " min", KIT_EDIT_STEPPER, 0);
    row(b, "Glucose as a stepper", G_GLU, NULL, KIT_EDIT_STEPPER, 0);
    return b;
}

static lv_obj_t *page_wizard(void)
{
    kit_units_force(0);
    const kit_page_opts_t o = {.wizard = true, .on_next = wiz_next, .on_skip = wiz_skip};
    lv_obj_t *b = kit_page_open("Step 5 of 10: your formats", &o);
    mark_gallery();
    if (!b) {
        return NULL;
    }
    row(b, "Toggle, on", G_ON, NULL, 0, 0);
    row(b, "Chart range (choice)", G_ENUM, NULL, 0, 0);
    row(b, "Low alarm (keypad)", G_GLU, NULL, 0, 0);
    kit_row_bound(b, "24-hour clock (settings service)", G_CLOCK24, &G_STORE_TOAST, NULL);   /* no toast here */
    return b;
}

/* Rows through a store that reports applied changes, as the settings service does: a change raises the
 * "what changed" toast. Demo values only, never the unit's settings. */
static lv_obj_t *page_service(void)
{
    lv_obj_t *b = page("Gallery 19: settings service");
    if (!b) {
        return NULL;
    }
    kit_row_bound(b, "24-hour clock", G_CLOCK24, &G_STORE_TOAST, NULL);
    const kit_row_opts_t snooze = {.unit = " min"};
    kit_row_bound(b, "Snooze length", G_SNOOZE, &G_STORE_TOAST, &snooze);
    kit_row_bound(b, "Repeat every", G_W2_EXTRA, &G_STORE_TOAST, &snooze);
    kit_row_bound(b, "Low alarm", G_LOW_SVC, &G_STORE_TOAST, NULL);
    const kit_row_opts_t bright = {.unit = "%", .edit = KIT_EDIT_SLIDER};
    kit_row_bound(b, "Brightness", G_BRIGHT, &G_STORE_TOAST, &bright);
    /* A 40-character name: the toast says it whole, over two lines. */
    kit_row_bound(b, "Low alarm: keep sounding, no 3 min pause", G_KEEP, &G_STORE_TOAST, NULL);
    return b;
}

static const char *const NAMES[] = {
    "setting rows, mg/dL",
    "rows in mmol/L, nav, action and info rows",
    "sliders and steppers",
    "wizard page (Next and Skip)",
    "choice list",
    "time picker",
    "keypad, mg/dL",
    "keypad, mmol/L",
    "keypad, out of range",
    "keyboard, lower case, secret",
    "keyboard, upper case",
    "keyboard, symbols",
    "keyboard, more symbols",
    "keyboard, secret shown",
    "toast with Undo",
    "info card",
    "confirmation card",
    "hold in progress",
    "rows on a store that reports its changes (demo values; the what-changed toast)",
    "tiles: the Alarms grid, two in the attention tone",
    "large stepper, glucose mg/dL, with switch, bar and extras",
    "large stepper, glucose mmol/L",
    "large stepper, clock minutes that wrap",
    "large stepper, fixed state (Always on), mmol/L",
    "chips: five, two, and none selected",
    "two-button card named by outcome",
    "the stepper from any depth: a page below three, the editor slot at three",
    "eight tiles under a one-line note",
    "eight tiles under a two-line note",
    "large stepper, minutes in steps of 5 (a typed value must be on the grid)",
};

int kit_gallery_pages(void)
{
    return (int)(sizeof(NAMES) / sizeof(NAMES[0]));
}

static void keyboard(const char *title, const char *initial, bool secret, int map, bool shown)
{
    const kit_text_req_t r = {
        .title = title, .initial = initial, .max_len = 63, .secret = secret, .on_ok = kb_ok, .on_cancel = kb_cancel,
        .min_len = secret ? 8 : 0,
    };
    kit_keyboard_open(&r);
    kit_keyboard_debug(map, shown);
}

static void keypad(int force_units, const char *keys, bool press_ok)
{
    const cygm_setting_desc_t *d = g_desc(G_GLU);
    kit_units_force(force_units);
    const kit_num_req_t r = {.title = "Low alarm", .min = d->min, .max = d->max, .initial = s_val[G_GLU - G_BASE],
                             .glucose = true};
    kit_keypad_open_store(&r, G_GLU, &G_STORE);
    if (keys) {
        kit_keypad_debug(keys, press_ok);
    }
}

bool kit_gallery_open(int n)
{
    if (n < 1 || n > kit_gallery_pages()) {
        return false;
    }
    kit_close_all();
    if (!reset_values()) {
        return false;
    }
    printf("KIT gallery %d: %s\n", n, NAMES[n - 1]);
    switch (n) {
    case 1: page_rows_mgdl(); break;
    case 2: page_rows_mmol(); break;
    case 3: page_sliders(); break;
    case 4: page_wizard(); break;
    case 5:
        page_rows_mgdl();
        kit_choice_open("Chart range", G_ENUM, &G_STORE, L_RANGE, 4);
        break;
    case 6:
        page_rows_mgdl();
        kit_time_open("Quiet hours start", G_TIME, &G_STORE);
        break;
    case 7:
        page_rows_mgdl();
        keypad(0, NULL, false);
        break;
    case 8:
        page_rows_mmol();
        keypad(1, NULL, false);
        break;
    case 9:
        page_rows_mgdl();
        keypad(0, "200", true);
        break;
    case 10:
        page_rows_mgdl();
        keyboard("Wi-Fi password", "", true, KIT_KB_LOWER, false);   /* empty: "kit type" fills it */
        break;
    case 11:
        page_rows_mgdl();
        keyboard("Network name", "Kitchen display", false, KIT_KB_UPPER, false);
        break;
    case 12:
        page_rows_mgdl();
        keyboard("Server address", "https://", false, KIT_KB_SYM1, false);
        break;
    case 13:
        page_rows_mgdl();
        keyboard("Access token", "token-", false, KIT_KB_SYM2, false);
        break;
    case 14:
        page_rows_mgdl();
        keyboard("Wi-Fi password", "correct horse", true, KIT_KB_LOWER, true);
        break;
    case 15:
        page_rows_mgdl();
        kit_toast("Low alarm set to 80 mg/dL", undo_cb, NULL);
        break;
    case 16:
        page_rows_mmol();
        kit_info_card("Urgent low",
                      "This alarm is always on and cannot be turned off. It sounds at or below its limit and "
                      "repeats until it is acknowledged. A snooze lasts at most 30 minutes.");
        break;
    case 17:
        page_rows_mmol();
        kit_confirm_card("Restart", "Restart", "The display restarts and is back in about ten seconds. "
                         "Settings are kept.", say, (void *)"restart (confirmed)");
        break;
    case 19:
        page_service();
        break;
    case 18: {
        lv_obj_t *b = page_rows_mmol();
        if (b) {
            lv_obj_t *r = lv_obj_get_child(b, 0);   /* "Restart", the hold row */
            if (r) {
                kit_row_debug_fill(r, 500);
            }
        }
        break;
    }
    default:
        kit_gallery_w2(n);
        break;
    }
    mark_gallery();
    return true;
}
