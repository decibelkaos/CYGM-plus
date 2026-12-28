/*
 * The settings root (spec D.3, UI-1): six tiles, two by three with no scroll, each with a one-line status
 * naming what is chosen now, a power icon at the right of its header (the Power off card, W9), and the
 * helpers the SETUP screens share. Tiles and rows redraw from their
 * status functions on the kit's 250 ms timer, so every formatter here is cheap and reads only caches. The
 * words themselves are in scr_settings_text.c, where the host tests pin them.
 */
#include "scr_settings.h"

#include <stdio.h>
#include <string.h>

#include "cygm_model.h"
#include "cygm_ops.h"
#include "kit_widgets.h"
#include "scr_alarm_ui.h"
#include "scr_settings_text.h"
#include "scr_setup_logic.h"
#include "scr_wifi_rules.h"
#include "ui_age.h"
#include "ui_theme.h"
#include "version.h"

/* ---- shared helpers ---- */

void scr_later(void (*fn)(void *), void *arg)
{
    lv_async_call(fn, arg);
}

void scr_flow_keep(scr_flow_t *k, const ui_flow_t *flow)
{
    k->has = flow != NULL;
    if (flow) {
        k->f = *flow;
    } else {
        memset(&k->f, 0, sizeof(k->f));
    }
}

bool scr_flow_wizard(const scr_flow_t *k)
{
    return k->has && k->f.wizard;
}

void scr_flow_exit(scr_flow_t *k, int result)
{
    if (!k->has) {
        return;
    }
    const ui_flow_t f = k->f;
    k->has = false;
    if (f.on_exit) {
        f.on_exit(result, f.ctx);
    }
}

kit_page_opts_t scr_flow_opts(const scr_flow_t *k, kit_open_fn on_back, kit_open_fn on_next, kit_open_fn on_skip)
{
    kit_page_opts_t o = {.wizard = scr_flow_wizard(k), .on_back = on_back};
    if (o.wizard) {
        o.on_next = on_next;
        o.on_skip = on_skip;
    }
    return o;
}

int32_t scr_get_i(cygm_setting_id_t id, int32_t def)
{
    int32_t v;
    return cygm_setting_get_i(id, &v) ? v : def;
}

lv_obj_t *scr_text(lv_obj_t *body, const char *text, uint32_t rgb)
{
    if (!body) {
        return NULL;
    }
    lv_obj_t *l = ui_label(body, &lv_font_montserrat_16, rgb, text);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, LV_PCT(100));
    lv_obj_set_style_pad_left(l, 8, 0);
    lv_obj_set_style_pad_right(l, 8, 0);
    return l;
}

static lv_obj_tree_walk_res_t skip_cb(lv_obj_t *o, void *ud)
{
    (void)ud;
    if (lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), "Skip")) {
        lv_obj_t *b = o;
        while (b && !lv_obj_has_flag(b, LV_OBJ_FLAG_CLICKABLE)) {
            b = lv_obj_get_parent(b);
        }
        if (b) {
            lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
        }
        return LV_OBJ_TREE_WALK_END;
    }
    return LV_OBJ_TREE_WALK_NEXT;
}

void scr_hide_skip(lv_obj_t *body)
{
    if (!body) {
        return;
    }
    /* The header is the screen's other child; the body is never searched, so a row titled Skip is
     * left alone. */
    lv_obj_t *scr = lv_obj_get_screen(body);
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(scr); i++) {
        lv_obj_t *c = lv_obj_get_child(scr, (int32_t)i);
        if (c != body) {
            lv_obj_tree_walk(c, skip_cb, NULL);
        }
    }
}

/* ---- status lines ---- */

void scr_fmt_alarms(char *buf, size_t n)
{
    scr_text_alarms(buf, n, scr_get_i(CYGM_SETTING_ALARM_URGENT_LOW_MGDL, 55),
                    scr_get_i(CYGM_SETTING_ALARM_LOW_ON, 1) != 0, scr_get_i(CYGM_SETTING_ALARM_LOW_MGDL, 80),
                    scr_get_i(CYGM_SETTING_ALARM_HIGH_ON, 1) != 0, scr_get_i(CYGM_SETTING_ALARM_HIGH_MGDL, 180),
                    scr_get_i(CYGM_SETTING_ALARM_URGENT_HIGH_ON, 1) != 0,
                    scr_get_i(CYGM_SETTING_ALARM_URGENT_HIGH_MGDL, 250),
                    scr_get_i(CYGM_SETTING_DISPLAY_UNITS_MMOL, 0) != 0);
}

void scr_fmt_display(char *buf, size_t n)
{
    scr_text_display(buf, n, scr_get_i(CYGM_SETTING_DISPLAY_BRIGHTNESS, 80),
                     scr_get_i(CYGM_SETTING_DISPLAY_NIGHT, 0) != 0,
                     scr_get_i(CYGM_SETTING_DISPLAY_NIGHT_BRIGHTNESS, 15),
                     scr_get_i(CYGM_SETTING_DISPLAY_HOME_LAYOUT, 0) != 0);
}

/* "UTC+01:00" while the clock is set, else "". */
static void zone_offset(char *buf, size_t n)
{
    cygm_snapshot_t s;
    if (cygm_get_snapshot(&s) && s.time_valid) {
        const long a = (s.utc_offset_s < 0 ? -(long)s.utc_offset_s : (long)s.utc_offset_s) / 60;
        snprintf(buf, n, "UTC%c%02ld:%02ld", s.utc_offset_s < 0 ? '-' : '+', a / 60, a % 60);
    } else {
        buf[0] = '\0';
    }
}

void scr_fmt_zone(char *buf, size_t n)
{
    char tz[64] = "", off[16];
    cygm_setting_get_s(CYGM_SETTING_PLACE_TIMEZONE, tz, sizeof(tz));
    zone_offset(off, sizeof(off));
    if (tz[0] && off[0]) {
        snprintf(buf, n, "%s, %s", tz, off);
    } else {
        snprintf(buf, n, "%s", tz[0] ? tz : "Not set");
    }
}

void scr_fmt_formats(char *buf, size_t n)
{
    char u[24], c[24], d[24], t[24];
    scr_format_value(SCR_FMT_UNITS, u, sizeof(u));
    scr_format_value(SCR_FMT_CLOCK, c, sizeof(c));
    scr_format_value(SCR_FMT_DATE, d, sizeof(d));
    scr_format_value(SCR_FMT_TEMP, t, sizeof(t));
    snprintf(buf, n, "%s, %s, %s, %s", u, c, d, t);
}

static const char *source_name(cygm_source_t s)
{
    switch (s) {
    case CYGM_SRC_DEXCOM: return "Dexcom Share";
    case CYGM_SRC_LIBRE: return "LibreLinkUp";
    case CYGM_SRC_NIGHTSCOUT: return "Nightscout";
    default: return "Glucose service";
    }
}

void scr_fmt_source(char *buf, size_t n)
{
    cygm_source_status_t st;
    if (!cygm_source_status(&st)) {
        snprintf(buf, n, "Checking");
        return;
    }
    if (!st.configured) {
        snprintf(buf, n, "Not set up");
        return;
    }
    cygm_snapshot_t s;
    char what[24] = "";
    if (cygm_get_snapshot(&s)) {
        if (s.state == CYGM_DATA_AUTH) {
            snprintf(what, sizeof(what), "not signed in");
        } else if (s.have_reading) {
            ui_fmt_ago(s.age_s, false, what, sizeof(what));
        } else {
            snprintf(what, sizeof(what), "waiting for a reading");
        }
    }
    if (what[0]) {
        snprintf(buf, n, "%s, %s", source_name(st.source), what);
    } else {
        snprintf(buf, n, "%s", source_name(st.source));
    }
}

int scr_saved_count(void)
{
    static int last = -1, zeros;
    cygm_saved_net_t one;
    const int got = (int)cygm_wifi_saved(&one, 1);
    zeros = got ? 0 : zeros + 1;
    if (got || zeros >= 2) {
        last = got;
    }
    return last;
}

/* NETUI's status words; a link that is up still reads as connected when the trouble lies past it
 * (the device's memory, the glucose service), since this line is about the Wi-Fi itself. Returns true
 * when the link is down for a reason that needs the user (nothing saved, a wrong password, a network
 * gone, no internet): no readings come until it is fixed. */
static bool wifi_line(char *buf, size_t n)
{
    cygm_snapshot_t s;
    if (!cygm_get_snapshot(&s)) {
        buf[0] = '\0';
        return false;
    }
    const netui_status_t st = netui_net_status(&s, scr_saved_count());
    switch (st.state) {
    case NETUI_ST_CONNECTED:
    case NETUI_ST_LOW_MEMORY:
    case NETUI_ST_UNREACHABLE:
    case NETUI_ST_ACCOUNT:
        scr_text_wifi(buf, n, netui_state_title(NETUI_ST_CONNECTED), netui_rssi_word(s.wifi_rssi));
        return false;
    case NETUI_ST_CONNECTING:
        scr_text_wifi(buf, n, netui_state_title(st.state), NULL);
        return false;
    default:
        scr_text_wifi(buf, n, netui_state_title(st.state), NULL);
        return true;
    }
}

void scr_fmt_wifi(char *buf, size_t n)
{
    wifi_line(buf, n);
}

void scr_fmt_version(char *buf, size_t n)
{
    scr_text_system(buf, n, CYGM_VERSION_MAJOR, CYGM_VERSION_MINOR, CYGM_VERSION_PATCH, CYGM_VERSION_STAGE);
}

/* ---- the root: six tiles, each a short line of what is chosen now ---- */

static kit_tile_tone_t tone(bool attention)
{
    return attention ? KIT_TILE_ATTENTION : KIT_TILE_NORMAL;
}

/* The alarms as the Alarms page reads them; a value the cache does not answer keeps what was read last. */
static void alarm_tile_read(scr_alarm_tile_t *a)
{
    static almui_vals_t v;
    static bool have;
    if (!have) {
        almui_vals_defaults(&v);
        have = true;
    }
    almui_read(&v);
    scr_alarm_tile_from(&v, a);
}

bool scr_alarms_chip(char *lng, size_t ln, char *shrt, size_t sn)
{
    scr_alarm_tile_t a;
    alarm_tile_read(&a);
    return scr_chip_alarms(lng, ln, shrt, sn, &a);
}

static kit_tile_tone_t t_alarms(char *b, size_t n, void *c)
{
    (void)c;
    scr_alarm_tile_t a;
    alarm_tile_read(&a);
    return tone(scr_tile_alarms(b, n, &a));
}

static kit_tile_tone_t t_display(char *b, size_t n, void *c)
{
    (void)c;
    scr_tile_display(b, n, scr_get_i(CYGM_SETTING_DISPLAY_BRIGHTNESS, 80),
                     scr_get_i(CYGM_SETTING_DISPLAY_NIGHT, 0) != 0,
                     scr_get_i(CYGM_SETTING_DISPLAY_NIGHT_BRIGHTNESS, 15),
                     scr_get_i(CYGM_SETTING_DISPLAY_UNITS_MMOL, 0) != 0,
                     scr_get_i(CYGM_SETTING_DISPLAY_FLIP, 1) == 0);
    return KIT_TILE_NORMAL;
}

static kit_tile_tone_t t_source(char *b, size_t n, void *c)
{
    (void)c;
    cygm_source_status_t st = {0};
    cygm_snapshot_t s;
    scr_src_state_t state = SCR_SRC_CHECKING;
    int age = 0;
    if (cygm_source_status(&st)) {
        if (!st.configured) {
            state = SCR_SRC_NOT_SET_UP;
        } else if (cygm_get_snapshot(&s)) {
            state = s.state == CYGM_DATA_AUTH ? SCR_SRC_SIGNED_OUT : s.have_reading ? SCR_SRC_READING : SCR_SRC_WAITING;
            age = s.age_s;
        }
    }
    return tone(scr_tile_source(b, n, state, source_name(st.source), age));
}

static kit_tile_tone_t t_wifi(char *b, size_t n, void *c)
{
    (void)c;
    return tone(wifi_line(b, n));
}

static kit_tile_tone_t t_place(char *b, size_t n, void *c)
{
    (void)c;
    char name[64] = "", tz[64] = "", city[48] = "", off[16];
    cygm_setting_get_s(CYGM_SETTING_PLACE_NAME, name, sizeof(name));
    cygm_setting_get_s(CYGM_SETTING_PLACE_TIMEZONE, tz, sizeof(tz));
    if (tz[0]) {
        setup_tz_city(tz, city, sizeof(city));
    }
    zone_offset(off, sizeof(off));
    scr_tile_place(b, n, name, city, tz[0] ? off : "");
    return KIT_TILE_NORMAL;
}

static kit_tile_tone_t t_system(char *b, size_t n, void *c)
{
    (void)c;
    scr_fmt_version(b, n);
    return KIT_TILE_NORMAL;
}

static void o_alarms(void *c) { (void)c; scr_alarms_open(NULL); }
static void o_display(void *c) { (void)c; scr_display_open(NULL); }
static void o_source(void *c) { (void)c; scr_source_open(NULL); }
static void o_wifi(void *c) { (void)c; scr_wifi_open(NULL); }
static void o_place(void *c) { (void)c; scr_place_open(NULL); }
static void o_system(void *c) { (void)c; scr_system_open(NULL); }

/* Power off (cygm_power_off): the charger's key does not switch this unit off when held, so the core puts it
 * into deep sleep and the charger's light-load cut-off turns it off on battery (BOARD Q9). The hold fires at
 * the end of its fill, with no release and no second confirmation. */
static void power_off_now(void *c)
{
    (void)c;
    printf("SETUP power off held\n");
    cygm_power_off();
}

static const kit_hold_card_t k_power_card = {
    .title = "Power off",
    .line = "Hold the button for two seconds.",
    .note = "Alarms do not sound while the device is off. To switch it on again, tap the screen twice.",
    .button = "Turn off",
    .fired_button = "Turning off...",
    .fired_line = "Powering off.",
    .fn = power_off_now,
};

static void power_card_open(void *c)
{
    (void)c;
    kit_hold_card(&k_power_card);
}

void scr_settings_open(const ui_flow_t *flow)
{
    (void)flow;   /* the root is never a wizard step */
    const kit_page_opts_t o = {.header_icon = LV_SYMBOL_POWER, .header_fn = power_card_open};
    lv_obj_t *b = kit_page_open("Settings", &o);
    if (!b) {
        return;
    }
    kit_tile(b, "Alarms", t_alarms, o_alarms, NULL);
    kit_tile(b, "Display", t_display, o_display, NULL);
    kit_tile(b, "Glucose data", t_source, o_source, NULL);
    kit_tile(b, "Wi-Fi", t_wifi, o_wifi, NULL);
    kit_tile(b, "Time and place", t_place, o_place, NULL);
    kit_tile(b, "System", t_system, o_system, NULL);
    printf("SETUP settings root open\n");
}
