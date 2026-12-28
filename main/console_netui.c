/*
 * Bench console commands of the Wi-Fi and glucose-data screens: open each page and show each result
 * state, for screenshots. Built only with CONFIG_CYGM_BENCH_CONSOLE. Every handler checks that the
 * UI is up before it touches LVGL (a command can arrive during boot) and takes the lock itself.
 * Nothing typed and no network name is printed; the forced pages name only the bench network
 * CYGM-BENCH.
 *
 *   netui open wifi|status|saved|source|account [wizard]
 *   netui open form dexcom|libre|nightscout
 *   netui state <reason>|ok|wait|running|invalid [wifi|source] [dexcom|libre|nightscout] [previous]
 *   netui status <faults hex> <reason> [down] [rssi]     the status page with forced inputs
 *   netui status off                                     the status page follows the snapshot again
 *   netui close
 */
#include "console.h"

#include "sdkconfig.h"

#if !CONFIG_CYGM_BENCH_CONSOLE

bool console_netui_cmd(char *line)
{
    (void)line;
    return false;
}

#else

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cygm_ops.h"
#include "lvgl.h"
#include "scr_source.h"
#include "scr_wifi.h"
#include "scr_wifi_rules.h"
#include "ui.h"
#include "ui_kit.h"
#include "ui_screens.h"

#define BENCH_SSID "CYGM-BENCH"

static bool ui_up(void)
{
    return lv_is_initialized() && lv_disp_get_default() != NULL;
}

static void wizard_exit(int result, void *ctx)
{
    (void)ctx;
    printf("NETUI wizard exit result=%d (0 back, 1 next, 2 skip)\n", result);
}

static const ui_flow_t k_wizard = {.wizard = true, .on_exit = wizard_exit, .ctx = NULL};

static bool word_is(const char *w, const char *s)
{
    return w && strcmp(w, s) == 0;
}

static bool parse_source(const char *w, cygm_source_t *out)
{
    if (word_is(w, "dexcom")) {
        *out = CYGM_SRC_DEXCOM;
    } else if (word_is(w, "libre")) {
        *out = CYGM_SRC_LIBRE;
    } else if (word_is(w, "nightscout")) {
        *out = CYGM_SRC_NIGHTSCOUT;
    } else {
        return false;
    }
    return true;
}

static bool cmd_open(char **w, int n)
{
    const char *what = n > 1 ? w[1] : NULL;
    const ui_flow_t *flow = n > 2 && word_is(w[2], "wizard") ? &k_wizard : NULL;
    if (word_is(what, "wifi")) {
        kit_close_all();
        scr_wifi_open(flow);
        return true;
    }
    if (word_is(what, "status")) {
        kit_close_all();
        scr_wifi_status_open(flow);
        return true;
    }
    if (word_is(what, "saved")) {
        return scr_wifi_show_saved();
    }
    if (word_is(what, "source")) {
        kit_close_all();
        scr_source_open(flow);
        return true;
    }
    if (word_is(what, "account")) {
        return scr_source_show_account();
    }
    cygm_source_t s;
    if (word_is(what, "form") && n > 2 && parse_source(w[2], &s)) {
        return scr_source_show_form(s);
    }
    printf("usage: netui open wifi|status|saved|source|account [wizard] | netui open form dexcom|libre|nightscout\n");
    return false;
}

static bool cmd_state(char **w, int n)
{
    if (n < 2) {
        printf("usage: netui state <reason>|ok|wait|running|invalid [wifi|source] [dexcom|libre|nightscout] [previous]\n");
        return false;
    }
    const char *what = w[1];
    char *end = NULL;
    const long code = strtol(what, &end, 10);
    const bool numeric = end != what && *end == '\0' && code >= 0 && code <= 0xFFFF;
    bool wifi = numeric ? (code >= CYGM_R_WIFI_WRONG_PASSWORD && code <= CYGM_R_WIFI_TIMEOUT) : !word_is(what, "wait");
    cygm_source_t src = CYGM_SRC_NIGHTSCOUT;
    bool previous = false;
    for (int i = 2; i < n; i++) {
        if (word_is(w[i], "wifi")) {
            wifi = true;
        } else if (word_is(w[i], "source")) {
            wifi = false;
        } else if (word_is(w[i], "previous")) {
            previous = true;
        } else if (!parse_source(w[i], &src)) {
            printf("NETUI state: unknown word\n");
            return false;
        }
    }
    if (!numeric && !word_is(what, "ok") && !word_is(what, "wait") && !word_is(what, "running") &&
        !word_is(what, "invalid")) {
        printf("NETUI state: unknown state\n");
        return false;
    }
    if (wifi) {
        netui_show_t show = NETUI_SHOW_FAILED;
        uint16_t reason = numeric ? (uint16_t)code : CYGM_R_NONE;
        if (word_is(what, "ok") || (numeric && (code == CYGM_R_NONE || code == CYGM_R_WIFI_NO_INTERNET))) {
            show = NETUI_SHOW_OK;   /* reason 4 is a join that worked, with no internet */
        } else if (word_is(what, "running")) {
            show = NETUI_SHOW_RUNNING;
        } else if (word_is(what, "invalid")) {
            show = NETUI_SHOW_INVALID;
            reason = NETUI_PASS_HEX;
        }
        printf("NETUI state wifi show=%d reason=%u\n", (int)show, (unsigned)reason);
        return scr_wifi_show_join(BENCH_SSID, true, show, reason);
    }
    netui_src_show_t show = NETUI_SRC_FAILED;
    if (word_is(what, "ok") || (numeric && code == CYGM_R_NONE)) {
        show = NETUI_SRC_OK;
    } else if (word_is(what, "wait")) {
        show = NETUI_SRC_WAIT;
    } else if (word_is(what, "running")) {
        show = NETUI_SRC_RUNNING;
    }
    const uint16_t reason = numeric ? (uint16_t)code : CYGM_R_NONE;
    printf("NETUI state source src=%d show=%d reason=%u previous=%d\n", (int)src, (int)show, (unsigned)reason,
           previous);
    return scr_source_show_result(src, show, reason, previous);
}

static bool cmd_status(char **w, int n)
{
    if (n > 1 && word_is(w[1], "off")) {
        scr_wifi_force_status(false, true, 0, 0, 0);
        printf("NETUI status follows the snapshot\n");
        return true;
    }
    if (n < 3) {
        printf("usage: netui status <faults hex> <reason> [down] [rssi] | netui status off\n");
        return false;
    }
    const uint32_t faults = (uint32_t)strtoul(w[1], NULL, 16);
    const uint16_t reason = (uint16_t)strtoul(w[2], NULL, 10);
    bool up = true;
    int rssi = -58;
    for (int i = 3; i < n; i++) {
        if (word_is(w[i], "down")) {
            up = false;
        } else {
            rssi = atoi(w[i]);
        }
    }
    kit_close_all();
    scr_wifi_force_status(true, up, (int8_t)rssi, faults, reason);
    scr_wifi_status_open(NULL);
    printf("NETUI status forced faults=0x%lx reason=%u up=%d rssi=%d\n", (unsigned long)faults, (unsigned)reason, up,
           rssi);
    return true;
}

bool console_netui_cmd(char *line)
{
    if (strncmp(line, "help", 4) == 0 && (line[4] == '\0' || line[4] == ' ')) {
        printf("  netui open wifi|status|saved|source|account [wizard] | open form <src>   NETUI pages\n"
               "  netui state <reason>|ok|wait|running|invalid [wifi|source] [src] [previous]   a result page\n"
               "  netui status <faults hex> <reason> [down] [rssi] | status off   netui close\n");
        return false;
    }
    if (strncmp(line, "netui", 5) != 0 || (line[5] != '\0' && line[5] != ' ')) {
        return false;
    }
    char *w[8] = {0};
    int n = 0;
    char *save = NULL;
    for (char *t = strtok_r(line + 5, " ", &save); t && n < 8; t = strtok_r(NULL, " ", &save)) {
        w[n++] = t;
    }
    if (n == 0) {
        printf("usage: netui open|state|status|close ...\n");
        return true;
    }
    if (!ui_up()) {
        printf("NETUI the UI is not up yet\n");
        return true;
    }
    if (!ui_lock(1000)) {
        printf("NETUI busy: no LVGL lock\n");
        return true;
    }
    bool ok;
    if (word_is(w[0], "open")) {
        ok = cmd_open(w, n);
    } else if (word_is(w[0], "state")) {
        ok = cmd_state(w, n);
    } else if (word_is(w[0], "status")) {
        ok = cmd_status(w, n);
    } else if (word_is(w[0], "close")) {
        kit_close_all();
        ok = true;
    } else {
        printf("usage: netui open|state|status|close ...\n");
        ok = false;
    }
    ui_unlock();
    printf("NETUI %s %s\n", w[0], ok ? "ok" : "failed");
    return true;
}

#endif /* CONFIG_CYGM_BENCH_CONSOLE */
