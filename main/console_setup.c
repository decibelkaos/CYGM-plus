/*
 * SETUP track console commands (bench driving and screenshots):
 *
 *   setup open <1-10>        opens the first-run wizard at that step (writes system.setup_step)
 *   setup reset              system.setup_step back to 0 through the settings service
 *   setup status             the wizard's state and the stored step
 *   settings open <group>    root | alarms | display | data | wifi | place | system | about |
 *                            reset | restart | notice | formats | location | zone | update | card
 *
 * "settings dump|schema|engine|failnvs" belong to console_settings.c and are not answered here.
 * Every handler proves the UI exists before it takes the LVGL lock: a command can arrive before
 * the display is up.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cygm_settings.h"
#include "lvgl.h"
#include "scr_settings.h"
#include "ui.h"
#include "ui_screens.h"

static bool ui_ready(void)
{
    return lv_is_initialized() && lv_disp_get_default() != NULL;
}

static bool open_group(const char *g)
{
    static const struct {
        const char *name;
        void (*flow)(const ui_flow_t *);
        void (*plain)(void);
    } k[] = {
        {"root", scr_settings_open, NULL},   {"alarms", scr_alarms_open, NULL},  {"display", scr_display_open, NULL},
        {"data", scr_source_open, NULL},     {"wifi", scr_wifi_open, NULL},      {"place", scr_place_open, NULL},
        {"system", scr_system_open, NULL},   {"formats", scr_formats_open, NULL}, {"location", scr_location_open, NULL},
        {"zone", scr_zone_open, NULL},       {"about", NULL, scr_about_open},    {"reset", NULL, scr_reset_open},
        {"restart", NULL, scr_restart_open}, {"notice", NULL, scr_notice_open},  {"update", scr_update_open, NULL},
        {"card", scr_sd_open, NULL},
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        if (!strcmp(g, k[i].name)) {
            kit_close_all();
            if (k[i].flow) {
                k[i].flow(NULL);
            } else {
                k[i].plain();
            }
            return true;
        }
    }
    return false;
}

static void usage(void)
{
    printf("usage: setup open <1-10> | setup reset | setup status | settings open "
           "root|alarms|display|data|wifi|place|system|about|reset|restart|notice|formats|location|zone|update|card\n");
}

bool console_setup_cmd(char *line)
{
    char word[16] = "", sub[16] = "", arg[24] = "";
    if (sscanf(line, "%15s %15s %23s", word, sub, arg) < 1) {
        return false;
    }
    if (!strcmp(word, "help")) {
        printf("setup: setup open <1-10> | setup reset | setup status | settings open <group>\n");
        return false;
    }
    const bool mine = !strcmp(word, "setup") || (!strcmp(word, "settings") && !strcmp(sub, "open"));
    if (!mine) {
        return false;
    }
    if (!ui_ready()) {
        printf("SETUP the UI is not up yet\n");
        return true;
    }
    if (!ui_lock(1000)) {
        printf("SETUP LVGL lock not obtained\n");
        return true;
    }
    if (!strcmp(word, "settings")) {
        if (!open_group(arg)) {
            usage();
        } else {
            printf("SETUP settings open %s\n", arg);
        }
    } else if (!strcmp(sub, "open")) {
        const int step = atoi(arg);
        if (step < 1 || step > 10) {
            usage();
        } else {
            scr_setup_start(step);
        }
    } else if (!strcmp(sub, "reset")) {
        const cygm_set_err_t err = cygm_setting_set_i(CYGM_SETTING_SYSTEM_SETUP_STEP, 0);
        printf("SETUP setup_step -> 0 %s\n", err == CYGM_SET_OK ? "staged" : "refused");
    } else if (!strcmp(sub, "status") || !sub[0]) {
        scr_setup_print();
    } else {
        usage();
    }
    ui_unlock();
    return true;
}
