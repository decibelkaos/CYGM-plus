/*
 * Settings console commands (track SET, DEV-2), on the public service plus settings_schema.h:
 *
 *   get <name>                    one row from the cache
 *   set <name> <value>            stage a change, then wait up to 2 s for the core to apply it
 *   settings dump                 every row, the seq and the last change
 *   settings schema               every descriptor
 *   settings engine               the thresholds the engine runs on, from the snapshot
 *   settings failnvs on|off       bench: every settings write fails until off (real core only)
 *
 * place.name is printed as its length only: it names where the user lives. "settings open ..."
 * belongs to SETUP and is left to it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cygm_model.h"
#include "cygm_settings.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "settings_schema.h"

static const char *const TYPE_NAME[] = {"bool", "int", "enum", "str"};

static const char *err_name(cygm_set_err_t e)
{
    static const char *const n[] = {"OK", "BAD_ID", "RANGE", "READONLY", "LOCKED", "BUSY"};
    return ((int)e >= 0 && e <= CYGM_SET_BUSY) ? n[e] : "?";
}

static void print_row(int idx)
{
    const ss_row_t *r = &ss_rows[idx];
    if (r->d.type == CYGM_ST_STR) {
        char s[SS_STR_CAP];
        if (!cygm_setting_get_s(r->id, s, sizeof(s))) {
            printf("SETTING %s (busy)\n", r->d.name);
        } else if (r->id == CYGM_SETTING_PLACE_NAME) {
            printf("SETTING %s len=%u\n", r->d.name, (unsigned)strlen(s));
        } else {
            printf("SETTING %s \"%s\"\n", r->d.name, s);
        }
    } else {
        int32_t v;
        if (cygm_setting_get_i(r->id, &v)) printf("SETTING %s %ld\n", r->d.name, (long)v);
        else printf("SETTING %s (busy)\n", r->d.name);
    }
}

static void cmd_set(char *args)
{
    char *name = strtok(args, " ");
    char *value = name ? strtok(NULL, "") : NULL;
    const int idx = ss_index_by_name(name);
    if (idx < 0 || value == NULL) {
        printf("usage: set <name> <value>   (names: settings schema)\n");
        return;
    }
    const ss_row_t *r = &ss_rows[idx];
    const uint32_t seq0 = cygm_settings_seq();
    cygm_set_err_t err;
    if (r->d.type == CYGM_ST_STR) {
        err = settings_set_s_from(r->id, value, SS_ORIGIN_CONSOLE);
    } else {
        char *end;
        const long v = strtol(value, &end, 10);
        if (end == value || *end != '\0') {
            printf("SETTINGS set %s: not a whole number\n", r->d.name);
            return;
        }
        err = settings_set_i_from(r->id, (int32_t)v, SS_ORIGIN_CONSOLE);
    }
    if (err != CYGM_SET_OK) {
        printf("SETTINGS set %s refused: %s (%ld..%ld step %ld%s)\n", r->d.name, err_name(err), (long)r->d.min,
               (long)r->d.max, (long)r->d.step, r->nz_min ? ", or 0" : "");
        return;
    }
    for (int t = 0; t < 200 && cygm_settings_seq() == seq0; t++) vTaskDelay(pdMS_TO_TICKS(10));
    cygm_setting_change_t c;
    if (cygm_settings_seq() == seq0 || !cygm_setting_last_change(&c)) {
        printf("SETTINGS set %s staged; not applied within 2 s\n", r->d.name);
        return;
    }
    printf("SETTINGS set %s %s seq=%lu\n", r->d.name, c.saved ? "saved" : "NOT SAVED (kept the old value)",
           (unsigned long)c.seq);
    print_row(idx);
}

static void cmd_dump(void)
{
    for (int i = 0; i < SS_ROWS; i++) print_row(i);
    cygm_setting_change_t c;
    if (cygm_setting_last_change(&c)) {
        const cygm_setting_desc_t *d = cygm_setting_desc(c.id);
        printf("SETTINGS seq=%lu last=%s %ld->%ld origin=%u saved=%d apply_max_us=%lu\n",
               (unsigned long)cygm_settings_seq(), d ? d->name : "?", (long)c.old_i, (long)c.new_i,
               (unsigned)c.origin, c.saved ? 1 : 0, (unsigned long)settings_apply_max_us());
    } else {
        printf("SETTINGS seq=%lu last=none\n", (unsigned long)cygm_settings_seq());
    }
}

static void cmd_schema(void)
{
    for (int i = 0; i < SS_ROWS; i++) {
        const ss_row_t *r = &ss_rows[i];
        const cygm_setting_desc_t *d = &r->d;
        printf("SCHEMA %u %s %s min=%ld max=%ld def=%ld step=%ld len=%u flags=0x%02x%s\n", (unsigned)r->id,
               d->name, TYPE_NAME[d->type & 3], (long)d->min, (long)d->max, (long)d->def, (long)d->step,
               (unsigned)d->max_len, (unsigned)d->flags, r->nz_min ? " (or 0)" : "");
    }
}

static void cmd_engine(void)
{
    cygm_snapshot_t s;
    if (!cygm_get_snapshot(&s)) {
        vTaskDelay(pdMS_TO_TICKS(5));
        if (!cygm_get_snapshot(&s)) {
            printf("SETTINGS engine: snapshot busy\n");
            return;
        }
    }
    printf("SETTINGS engine urgent_low=%d low=%d high=%d urgent_high=%d (snapshot seq=%lu)\n", s.thresholds.urgent_low,
           s.thresholds.low, s.thresholds.high, s.thresholds.urgent_high, (unsigned long)s.seq);
}

bool console_settings_cmd(char *line)
{
    char word[16], sub[16] = "";
    if (sscanf(line, "%15s %15s", word, sub) < 1) return false;
    if (!strcmp(word, "help")) {
        printf("settings: get <name> | set <name> <value> | settings dump|schema|engine|failnvs on|off\n");
        return false;
    }
    const bool mine = !strcmp(word, "get") || !strcmp(word, "set") ||
                      (!strcmp(word, "settings") && (!strcmp(sub, "dump") || !strcmp(sub, "schema") ||
                                                     !strcmp(sub, "engine") || !strcmp(sub, "failnvs")));
    if (!mine) return false;
    for (size_t n = strlen(line); n > 0 && (line[n - 1] == ' ' || line[n - 1] == '\r' || line[n - 1] == '\n'); n--) {
        line[n - 1] = '\0';
    }
    if (!settings_ready()) {
        printf("SETTINGS core not running\n");
        return true;
    }
    char *args = line + strcspn(line, " ");
    while (*args == ' ') args++;
    if (!strcmp(word, "get")) {
        const int idx = ss_index_by_name(args);
        if (idx < 0) printf("usage: get <name>   (names: settings schema)\n");
        else print_row(idx);
    } else if (!strcmp(word, "set")) {
        cmd_set(args);
    } else if (!strcmp(sub, "dump")) {
        cmd_dump();
    } else if (!strcmp(sub, "schema")) {
        cmd_schema();
    } else if (!strcmp(sub, "engine")) {
        cmd_engine();
    } else {
        char *arg = args + strcspn(args, " ");
        while (*arg == ' ') arg++;
        const bool on = !strcmp(arg, "on");
        if (!on && strcmp(arg, "off")) {
            printf("usage: settings failnvs on|off\n");
        } else if (!settings_fail_writes(on)) {
            printf("SETTINGS failnvs: not available in the fake build (it has no NVS)\n");
        } else {
            printf("SETTINGS failnvs %s%s\n", on ? "on" : "off", on ? ": every settings write fails until off" : "");
        }
    }
    return true;
}
