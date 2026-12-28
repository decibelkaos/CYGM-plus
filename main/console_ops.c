/*
 * Bench console for the operations service (cygm_ops.h), both builds:
 *
 *   wifi scan                      scan and list (strongest first, saved marked)
 *   wifi saved                     the saved networks in priority order
 *   wifi join <ssid> <pass>        test the network, save it only if it gets an address
 *   wifi hidden <ssid> <pass>      the same for a network that does not announce its name
 *   wifi forget <ssid> | wifi prio <ssid> <n> | wifi retry
 *   source signin <dexcom|libre|nightscout> <a> [b] | source signout | source status
 *   place search <query> | place pick <n> | tz list [offset]
 *   ops status | ops test <alarm kind 1-10> | ops reset <settings|signout|everything> confirm
 *   opsfake <op|all> ok|fail [reason] | opsfake delay <ms> | opsfake show      (fake build)
 *   updfake found|none|fail <reason> | updfake show   what the fake update service's checks and
 *                                  installs do from now on (update_fake.c says where each reason strikes)
 *   sdfake none|mounted|format|unusable|suspended | sdfake rows <saved> <lost> | sdfake days <n> |
 *   sdfake formatfail | sdfake show
 *                                  the fake memory card's state, counts and day files, and a format that
 *                                  fails (sd_fake.c)
 *   hb                             a cygm.me heartbeat now: HEARTBEAT result=<code>, nothing else
 *   power off                      cygm_power_off(): the board sleeps 0.7 s later (the fake prints a line)
 *
 * Arguments arrive in clear over the port, so a passphrase or password belongs here only for a
 * bench network or a fake server: each such command says so, never prints its arguments back
 * and wipes them from the line buffer. Network names are printed in full only for the bench's
 * own "CYGM-" networks; any other appears as its length, so a captured log names no one's home.
 * Commands that wait for their operation print the ticket's end state with the reason sentence.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "console.h"
#include "cygm_model.h"
#include "cygm_ops.h"
#include "cygm_update.h"
#include "ops_rules.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if CONFIG_CYGM_MODEL_FAKE
/* ops_fake.c, not part of the contract. */
bool ops_fake_set(const char *op, bool ok, uint16_t reason);
void ops_fake_delay(uint32_t ms);
void ops_fake_print(void);
/* update_fake.c, not part of the contract. */
void update_fake_set(int mode, uint8_t reason);
void update_fake_print(void);
/* sd_fake.c, not part of the contract. */
void sd_fake_set_state(uint8_t state);
void sd_fake_set_rows(uint32_t saved, uint32_t lost);
void sd_fake_set_days(uint16_t days);
void sd_fake_format_fail(void);
void sd_fake_print(void);
#else
#include "core_ops.h"
#include "heartbeat.h"
#endif

static const char *const k_reason_name[] = {
    "NONE", "WIFI_WRONG_PASSWORD", "WIFI_NOT_FOUND", "WIFI_NO_IP", "WIFI_NO_INTERNET", "WIFI_TIMEOUT",
    "SRC_REJECTED", "SRC_UNREACHABLE", "SRC_TLS", "SRC_TIMEOUT", "SRC_ACCOUNT_STEP", "SRC_VERSION",
    "SRC_NO_FOLLOWER", "SRC_LOW_MEMORY", "CLOCK_UNSET", "PLACE_NONE", "PLACE_FAILED", "BUSY", "BAD_INPUT",
    "SRC_SERVICE_ERROR", "STORAGE", "SRC_HTTP_NOT_LOCAL",
};
#define REASONS (sizeof(k_reason_name) / sizeof(k_reason_name[0]))
_Static_assert(REASONS == CYGM_R_SRC_HTTP_NOT_LOCAL + 1, "a console name for every reason code");

static const char *reason_name(uint16_t r) { return r < REASONS ? k_reason_name[r] : "?"; }

#if CONFIG_CYGM_MODEL_FAKE
/* A code as a number or a name, with or without the CYGM_R_ prefix; -1 if neither. */
static int parse_reason(const char *s)
{
    if (s == NULL || *s == '\0') return 0;
    char *end;
    long v = strtol(s, &end, 10);
    if (*end == '\0') return (v >= 0 && v < 65536) ? (int)v : -1;
    if (strncasecmp(s, "CYGM_R_", 7) == 0) s += 7;
    for (size_t i = 0; i < REASONS; i++) {
        if (strcasecmp(s, k_reason_name[i]) == 0) return (int)i;
    }
    return -1;
}

static const char *const k_upd_reason_name[] = {
    "NONE", "NO_NETWORK", "NO_TIME", "BUSY", "MANIFEST", "MANIFEST_BAD", "URL_REFUSED", "DOWNLOAD", "IMAGE_BAD",
    "VOICE", "FLASH", "MEMORY",
};
#define UPD_REASONS (sizeof(k_upd_reason_name) / sizeof(k_upd_reason_name[0]))
_Static_assert(UPD_REASONS == CYGM_UPD_R_MEMORY + 1, "a console name for every update reason");

/* An update reason as a number or a name, with or without the CYGM_UPD_R_ prefix; -1 if neither. */
static int parse_upd_reason(const char *s)
{
    if (s == NULL || *s == '\0') return -1;
    char *end;
    long v = strtol(s, &end, 10);
    if (*end == '\0') return (v >= 0 && v < (long)UPD_REASONS) ? (int)v : -1;
    if (strncasecmp(s, "CYGM_UPD_R_", 11) == 0) s += 11;
    for (size_t i = 0; i < UPD_REASONS; i++) {
        if (strcasecmp(s, k_upd_reason_name[i]) == 0) return (int)i;
    }
    return -1;
}
#endif

static void wipe(char *s)
{
    if (s == NULL) return;
    volatile char *v = s;
    while (*v) *v++ = 0;
}

static void print_name(const char *ssid)
{
    if (strncmp(ssid, "CYGM-", 5) == 0) printf("%s", ssid);
    else printf("<other network, %u chars>", (unsigned)strlen(ssid));
}

static const char *state_name(cygm_op_state_t s)
{
    static const char *const n[] = {"idle", "running", "ok", "failed"};
    return (unsigned)s <= CYGM_OP_FAILED ? n[s] : "?";
}

/* Wait for a ticket to end and print it. 0 is busy. */
static cygm_op_status_t finish(const char *what, uint32_t t, int timeout_s)
{
    cygm_op_status_t st = {t, CYGM_OP_RUNNING, 0};
    if (t == 0) {
        printf("OPS %s busy (another one is running)\n", what);
        st.state = CYGM_OP_FAILED;
        st.reason = CYGM_R_BUSY;
        return st;
    }
    for (int i = 0; i < timeout_s * 4; i++) {
        if (cygm_op_status(t, &st) && st.state != CYGM_OP_RUNNING) break;
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    printf("OPS %s ticket=%u state=%s reason=%u %s \"%s\"\n", what, (unsigned)t, state_name(st.state),
           (unsigned)st.reason, reason_name(st.reason), cygm_reason_text(st.reason));
    return st;
}

static void print_scan(void)
{
    cygm_ap_t ap[20];
    size_t n = cygm_wifi_scan_results(ap, 20);
    printf("WIFI scan: %u network(s)\n", (unsigned)n);
    for (size_t i = 0; i < n; i++) {
        printf("WIFI %2u rssi=%d auth=%u%s ", (unsigned)i, ap[i].rssi, ap[i].auth, ap[i].saved ? " saved" : "");
        print_name(ap[i].ssid);
        printf("\n");
    }
}

static void print_saved(void)
{
    cygm_saved_net_t s[8];
    size_t n = cygm_wifi_saved(s, 8);
    printf("WIFI saved: %u network(s)\n", (unsigned)n);
    for (size_t i = 0; i < n; i++) {
        printf("WIFI saved prio=%u auto=%d wpa2_only=%d last_ok=%ld ", s[i].priority, s[i].auto_join, s[i].wpa2_only,
               (long)s[i].last_ok);
        print_name(s[i].ssid);
        printf("\n");
    }
}

static void print_places(void)
{
    cygm_place_t p[5];
    size_t n = cygm_place_results(p, 5);
    printf("PLACE results: %u\n", (unsigned)n);
    for (size_t i = 0; i < n; i++) {
        // A place is someone's home: the label's length, the zone, and coordinates to about 10 km.
        printf("PLACE %u label_chars=%u country=%s zone=%s lat=%.1f lon=%.1f\n", (unsigned)i,
               (unsigned)(strlen(p[i].name) + strlen(p[i].admin1)), p[i].country, p[i].tz, p[i].lat_u / 1e6,
               p[i].lon_u / 1e6);
    }
}

static void print_source(void)
{
    cygm_source_status_t s;
    if (!cygm_source_status(&s)) {
        printf("SOURCE status not available yet\n");
        return;
    }
    static const char *const name[] = {"dexcom", "libre", "nightscout"};
    printf("SOURCE configured=%d source=%s account=%s region=%u last_ok=%ld last_reason=%u %s\n", s.configured,
           (unsigned)s.source <= CYGM_SRC_NIGHTSCOUT ? name[s.source] : "?", s.account_masked,
           (unsigned)s.region, (long)s.last_ok, (unsigned)s.last_reason, reason_name(s.last_reason));
}

static bool cmd_wifi(char *args)
{
    char *save = NULL;
    char *sub = strtok_r(args, " ", &save);
    if (sub == NULL) return false;
    if (!strcmp(sub, "scan")) {
        if (finish("scan", cygm_wifi_scan(), 20).state == CYGM_OP_OK) print_scan();
    } else if (!strcmp(sub, "saved")) {
        print_saved();
    } else if (!strcmp(sub, "join") || !strcmp(sub, "hidden")) {
        printf("WIFI WARNING: console arguments are visible to anything on this port; bench networks only\n");
        // The passphrase is the rest of the line, so one with spaces arrives whole.
        char *pass;
        char *ssid = ops_split_word(save, &pass);
        if (ssid == NULL) {
            printf("usage: wifi %s <ssid> [passphrase]\n", sub);
        } else {
            uint32_t t = cygm_wifi_join(ssid, pass, sub[0] == 'h');
            wipe(ssid);
            wipe(pass);
            if (finish("join", t, 120).state == CYGM_OP_OK) print_saved();
        }
    } else if (!strcmp(sub, "forget")) {
        char *ssid = strtok_r(NULL, " ", &save);
        if (ssid == NULL) {
            printf("usage: wifi forget <ssid>\n");
        } else {
            uint32_t t = cygm_wifi_forget(ssid);
            wipe(ssid);
            finish("forget", t, 10);
            print_saved();
        }
    } else if (!strcmp(sub, "prio")) {
        char *ssid = strtok_r(NULL, " ", &save);
        char *n = strtok_r(NULL, " ", &save);
        if (ssid == NULL || n == NULL) {
            printf("usage: wifi prio <ssid> <position from 0>\n");
        } else {
            uint32_t t = cygm_wifi_set_priority(ssid, (uint8_t)atoi(n));
            wipe(ssid);
            finish("priority", t, 10);
            print_saved();
        }
    } else if (!strcmp(sub, "retry")) {
        cygm_wifi_retry_now();
        printf("WIFI retry requested\n");
    } else {
        return false;   // the main console's own commands start with other words
    }
    return true;
}

static bool cmd_source(char *args)
{
    char *save = NULL;
    char *sub = strtok_r(args, " ", &save);
    if (sub == NULL) return false;
    if (!strcmp(sub, "status")) {
        print_source();
    } else if (!strcmp(sub, "signout")) {
        finish("signout", cygm_source_signout(), 20);
        print_source();
    } else if (!strcmp(sub, "signin")) {
        printf("SOURCE WARNING: console arguments are visible to anything on this port; fake servers only\n");
        // The password or token is the rest of the line, so one with spaces arrives whole.
        char *rest, *b;
        char *name = ops_split_word(save, &rest);
        char *a = ops_split_word(rest, &b);
        int src = -1;
        if (name && !strcmp(name, "dexcom")) src = CYGM_SRC_DEXCOM;
        if (name && !strcmp(name, "libre")) src = CYGM_SRC_LIBRE;
        if (name && !strcmp(name, "nightscout")) src = CYGM_SRC_NIGHTSCOUT;
        if (src < 0 || a == NULL) {
            printf("usage: source signin <dexcom|libre|nightscout> <a> [b]\n");
        } else {
            uint32_t t = cygm_source_signin((cygm_source_t)src, a, b);
            wipe(a);
            wipe(b);
            finish("signin", t, 120);
            print_source();
        }
    } else {
        return false;
    }
    return true;
}

static bool cmd_place(char *args)
{
    if (!strncmp(args, "search ", 7)) {
        char *q = args + 7;
        while (*q == ' ') q++;
        uint32_t t = cygm_place_search(q);
        wipe(q);
        if (finish("place", t, 60).state == CYGM_OP_OK) print_places();
    } else if (!strncmp(args, "pick ", 5)) {
        finish("choose", cygm_place_choose(atoi(args + 5)), 20);
    } else if (!strcmp(args, "results")) {
        print_places();
    } else {
        return false;
    }
    return true;
}

static void cmd_tz(const char *args)
{
    const char *zones[20];
    size_t offset = (size_t)atoi(args);
    size_t n = cygm_tz_list(zones, 20, offset);
    for (size_t i = 0; i < n; i++) printf("TZ %u %s\n", (unsigned)(offset + i), zones[i]);
    printf("TZ %u zone(s) from %u\n", (unsigned)n, (unsigned)offset);
}

static bool cmd_ops(char *args)
{
    if (!strcmp(args, "status")) {
#if CONFIG_CYGM_MODEL_FAKE
        ops_fake_print();
#else
        core_ops_print();
#endif
        print_source();
        cygm_snapshot_t snap;
        if (cygm_get_snapshot(&snap)) {
            printf("OPS clock %s utc_offset=%d s wifi=%s faults=0x%x last_reason=%u %s\n", snap.time_valid ? "set" : "unset",
                   snap.utc_offset_s, snap.wifi_connected ? "up" : "down", (unsigned)snap.faults,
                   (unsigned)snap.last_reason, reason_name(snap.last_reason));
        }
    } else if (!strncmp(args, "test ", 5)) {
        finish("test", cygm_alarm_test(atoi(args + 5)), 45);
    } else if (!strncmp(args, "reset ", 6)) {
        char *save = NULL;
        char *level = strtok_r(args + 6, " ", &save);
        char *confirm = strtok_r(NULL, " ", &save);
        int lv = -1;
        if (level && !strcmp(level, "settings")) lv = CYGM_RESET_SETTINGS;
        if (level && !strcmp(level, "signout")) lv = CYGM_RESET_SIGNOUT_NETWORKS;
        if (level && !strcmp(level, "everything")) lv = CYGM_RESET_EVERYTHING;
        if (lv < 0 || confirm == NULL || strcmp(confirm, "confirm") != 0) {
            printf("usage: ops reset <settings|signout|everything> confirm   (the device restarts)\n");
        } else {
            finish("reset", cygm_reset((cygm_reset_level_t)lv), 30);
        }
    } else {
        return false;
    }
    return true;
}

static void cmd_opsfake(char *args)
{
#if CONFIG_CYGM_MODEL_FAKE
    char *save = NULL;
    char *op = strtok_r(args, " ", &save);
    char *how = strtok_r(NULL, " ", &save);
    char *why = strtok_r(NULL, " ", &save);
    if (op && !strcmp(op, "show")) {
        ops_fake_print();
    } else if (op && !strcmp(op, "delay") && how) {
        ops_fake_delay((uint32_t)atoi(how));
        printf("OPSFAKE delay %d ms\n", atoi(how));
    } else if (op && how && (!strcmp(how, "ok") || !strcmp(how, "fail"))) {
        int r = parse_reason(why);
        if (r < 0) {
            printf("OPSFAKE unknown reason \"%s\"\n", why);
        } else if (!ops_fake_set(op, !strcmp(how, "ok"), (uint16_t)r)) {
            printf("OPSFAKE unknown operation \"%s\"\n", op);
        } else {
            printf("OPSFAKE %s next %s reason=%d %s\n", op, how, r, reason_name((uint16_t)r));
        }
    } else {
        printf("usage: opsfake <scan|join|forget|priority|signin|signout|place|choose|test|reset|all> ok|fail [reason]"
               " | opsfake delay <ms> | opsfake show\n");
    }
#else
    (void)args;
    printf("OPSFAKE not built: CONFIG_CYGM_MODEL_FAKE is off\n");
#endif
}

static void cmd_updfake(char *args)
{
#if CONFIG_CYGM_MODEL_FAKE
    char *save = NULL;
    char *how = strtok_r(args, " ", &save);
    char *why = strtok_r(NULL, " ", &save);
    int r = -1;
    if (how && !strcmp(how, "show")) {
        update_fake_print();
    } else if (how && (!strcmp(how, "found") || !strcmp(how, "none"))) {
        update_fake_set(!strcmp(how, "found") ? 0 : 1, CYGM_UPD_R_NONE);
        printf("UPDFAKE checks from now: %s\n", !strcmp(how, "found") ? "offer 2.0.99" : "nothing newer");
    } else if (how && !strcmp(how, "fail") && (r = parse_upd_reason(why)) > 0) {
        update_fake_set(2, (uint8_t)r);
        printf("UPDFAKE fail reason=%d %s\n", r, k_upd_reason_name[r]);
    } else {
        printf("usage: updfake found|none|show | updfake fail <NO_NETWORK|NO_TIME|BUSY|MANIFEST|MANIFEST_BAD|"
               "URL_REFUSED|DOWNLOAD|IMAGE_BAD|VOICE|FLASH|MEMORY>\n");
    }
#else
    (void)args;
    printf("UPDFAKE not built: CONFIG_CYGM_MODEL_FAKE is off\n");
#endif
}

static void cmd_sdfake(char *args)
{
#if CONFIG_CYGM_MODEL_FAKE
    static const char *const k_state[] = {"none", "mounted", "format", "unusable", "suspended"};
    char *save = NULL;
    char *how = strtok_r(args, " ", &save);
    char *a = strtok_r(NULL, " ", &save);
    char *b = strtok_r(NULL, " ", &save);
    int st = -1;
    for (int i = 0; how && i < (int)(sizeof(k_state) / sizeof(k_state[0])); i++) {
        if (!strcmp(how, k_state[i])) st = i;
    }
    if (st >= 0) {
        sd_fake_set_state((uint8_t)st);
        sd_fake_print();
    } else if (how && !strcmp(how, "rows") && a && b) {
        sd_fake_set_rows((uint32_t)strtoul(a, NULL, 10), (uint32_t)strtoul(b, NULL, 10));
        sd_fake_print();
    } else if (how && !strcmp(how, "days") && a) {
        const unsigned long n = strtoul(a, NULL, 10);
        sd_fake_set_days((uint16_t)(n > UINT16_MAX ? UINT16_MAX : n));
        sd_fake_print();
    } else if (how && !strcmp(how, "formatfail")) {
        sd_fake_format_fail();
        sd_fake_print();
    } else if (how && !strcmp(how, "show")) {
        sd_fake_print();
    } else {
        printf("usage: sdfake none|mounted|format|unusable|suspended | sdfake rows <saved> <lost> | sdfake days <n> | "
               "sdfake formatfail | sdfake show\n");
    }
#else
    (void)args;
    printf("SDFAKE not built: CONFIG_CYGM_MODEL_FAKE is off\n");
#endif
}

/* A heartbeat now, on the network task. Prints the result code only: never the id, the place or the
 * request. */
static void cmd_hb(void)
{
#if CONFIG_CYGM_MODEL_FAKE
    printf("HEARTBEAT result=fake\n");
#else
    hb_result_t r;
    printf("HEARTBEAT result=%s\n", heartbeat_force(30000, &r) ? hb_result_name(r) : "pending");
#endif
}

bool console_ops_cmd(char *line)
{
    if (!strcmp(line, "help")) {
        printf("ops: wifi scan|saved|join <ssid> <pass>|hidden <ssid> <pass>|forget <ssid>|prio <ssid> <n>|retry |\n"
               "  source signin <dexcom|libre|nightscout> <a> [b]|signout|status | place search <q>|pick <n>|results |\n"
               "  tz list [offset] | ops status|test <kind>|reset <level> confirm | opsfake ... (fake build) | hb |\n"
               "  power off | updfake found|none|fail <reason>|show (fake build) |\n"
               "  sdfake none|mounted|format|unusable|suspended|rows <saved> <lost>|days <n>|formatfail|show (fake build)\n");
        return false;
    }
    if (!strcmp(line, "hb")) {
        cmd_hb();
        return true;
    }
    if (!strcmp(line, "power off")) {
        printf("POWER off requested: deep sleep in 0.7 s, a touch wakes it on USB\n");
        cygm_power_off();
        return true;
    }
    if (!strncmp(line, "wifi ", 5)) return cmd_wifi(line + 5);
    if (!strncmp(line, "source ", 7)) return cmd_source(line + 7);
    if (!strncmp(line, "place ", 6)) return cmd_place(line + 6);
    if (!strcmp(line, "tz list") || !strncmp(line, "tz list ", 8)) {
        cmd_tz(line[7] ? line + 8 : "0");
        return true;
    }
    if (!strncmp(line, "ops ", 4)) return cmd_ops(line + 4);
    if (!strcmp(line, "opsfake") || !strncmp(line, "opsfake ", 8)) {
        cmd_opsfake(line[7] ? line + 8 : line + 7);
        return true;
    }
    if (!strcmp(line, "updfake") || !strncmp(line, "updfake ", 8)) {
        cmd_updfake(line[7] ? line + 8 : line + 7);
        return true;
    }
    if (!strcmp(line, "sdfake") || !strncmp(line, "sdfake ", 7)) {
        cmd_sdfake(line[6] ? line + 7 : line + 6);
        return true;
    }
    return false;
}
