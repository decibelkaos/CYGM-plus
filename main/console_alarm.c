/*
 * ALARMOUT console commands. The dispatcher offers every line here before the built-in commands,
 * so the shared first words (audio, bl, ui) return false for every subcommand that is not ours.
 *
 *   audio fault on|off       force audio_ok() false (the speaker-fault chip); other `audio` is built in
 *   alarmui [show <kind> [mgdl] [trend] [age_min] [faults_hex] [test_of] | off | tap snooze|hold | hits |
 *            test <kind>]
 *                            the takeover: status; present a kind the model is not raising (1 urgent
 *                            low ... 10 rate fall); end it; what a finger does; its touch targets;
 *                            the engine's 30 s test alert imitating <kind> (real core only)
 *   ui hits                  prints the takeover's targets, then the home screen's (built in)
 *   bl policy | bl preview <pct> | bl preview end
 *                            the backlight policy (with night, night_level and home); a brightness
 *                            slider's preview calls
 *   button | button press <ms>
 *                            the BOOT key's counters; run a press of <ms> without the key
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "backlight_policy.h"
#include "button.h"
#include "console.h"
#include "cygm_model.h"
#include "ui.h"
#include "ui_alarm.h"
#include "sdkconfig.h"
#if !CONFIG_CYGM_MODEL_FAKE
#include "core_internal.h"
#endif

/* The text after `w` when the line starts with that word, else NULL. */
static const char *after(const char *line, const char *w)
{
    const size_t n = strlen(w);
    if (strncmp(line, w, n) != 0 || (line[n] != '\0' && line[n] != ' ')) {
        return NULL;
    }
    line += n;
    while (*line == ' ') {
        line++;
    }
    return line;
}

/* Runs fn with the LVGL lock, once the UI exists (a console handler never touches LVGL before). */
static bool with_ui(void (*fn)(const char *), const char *arg)
{
    if (!ui_alarm_ready()) {
        printf("ALARMUI not started (no UI yet)\n");
        return false;
    }
    if (!ui_lock(1000)) {
        printf("ALARMUI LVGL lock not obtained\n");
        return false;
    }
    fn(arg);
    ui_unlock();
    return true;
}

static void do_hits(const char *arg)
{
    (void)arg;
    ui_alarm_print_hits();
}

static void do_show(const char *arg)
{
    long v[6] = {0, 0, CYGM_TREND_FLAT, 0, 0, 0};
    char *end = (char *)arg;
    int n = 0;
    while (n < 6 && *end) {
        char *next;
        v[n] = strtol(end, &next, n == 4 ? 16 : 10);
        if (next == end) {
            break;
        }
        n++;
        end = next;
    }
    if (n < 1 || v[0] < CYGM_ALARM_URGENT_LOW || v[0] > CYGM_ALARM_RATE_FALL) {
        printf("usage: alarmui show <kind 1-10> [mgdl] [trend 0-9] [age_min] [faults_hex] [test_of 1-10]\n"
               "  kinds: 1 urgent_low 2 low 3 high 4 urgent_high 5 predicted_low 6 data_gap 7 data_lost_low 8 test\n"
               "         9 rate_rise 10 rate_fall\n");
        return;
    }
    static const int dflt_mgdl[] = {0, 52, 72, 214, 260, 84, 140, 52, 112, 190, 95};
    const int mgdl = n >= 2 ? (int)v[1] : dflt_mgdl[v[0]];
    ui_alarm_force((cygm_alarm_kind_t)v[0], n >= 6 ? (cygm_alarm_kind_t)v[5] : CYGM_ALARM_URGENT_LOW, mgdl,
                   n >= 3 ? (cygm_trend_t)v[2] : CYGM_TREND_FLAT, n >= 4 ? (int)v[3] * 60 : 0,
                   n >= 5 ? (uint32_t)v[4] : 0);
    ui_alarm_print();
}

static void do_off(const char *arg)
{
    (void)arg;
    ui_alarm_force_off();
    ui_alarm_print();
}

static void do_tap(const char *arg)
{
    if (!ui_alarm_tap(arg)) {
        printf("ALARMUI tap %s not sent: %s\n", arg,
               (!strcmp(arg, "snooze") || !strcmp(arg, "hold")) ? "the takeover is hidden" : "use snooze or hold");
    }
}

static void do_print(const char *arg)
{
    (void)arg;
    ui_alarm_print();
}

bool console_alarm_cmd(char *line)
{
    const char *a;
    if (!strcmp(line, "help")) {
        printf("alarmout: audio fault on|off | alarmui [show <kind 1-10> [mgdl] [trend] [age_min] [faults_hex] [test_of] |\n"
               "  off | tap snooze|hold | hits | test <kind>] | bl policy | bl preview <pct>|end | button [press <ms>]\n");
        return false;
    }
    if ((a = after(line, "audio")) != NULL) {
        const char *f = after(a, "fault");
        if (!f) {
            return false;
        }
        if (strcmp(f, "on") && strcmp(f, "off")) {
            printf("usage: audio fault on|off\n");
            return true;
        }
        audio_force_fault(!strcmp(f, "on"));
        printf("AUDIO fault_forced=%d audio_ok=%d (the snapshot's speaker_ok follows on its next copy)\n",
               audio_fault_forced() ? 1 : 0, audio_ok() ? 1 : 0);
        return true;
    }
    if ((a = after(line, "ui")) != NULL) {
        if (!strcmp(a, "hits") && ui_alarm_ready()) {
            with_ui(do_hits, "");
        }
        return false;
    }
    if ((a = after(line, "alarmui")) != NULL) {
        const char *s;
        if ((s = after(a, "show")) != NULL) {
            with_ui(do_show, s);
        } else if (!strcmp(a, "off")) {
            with_ui(do_off, "");
        } else if ((s = after(a, "tap")) != NULL) {
            with_ui(do_tap, s);
        } else if (!strcmp(a, "hits")) {
            with_ui(do_hits, "");
        } else if ((s = after(a, "test")) != NULL) {
            const long k = strtol(s, NULL, 10);
#if CONFIG_CYGM_MODEL_FAKE
            (void)k;
            printf("ALARMUI test not built: the fake model has no engine (use alarmui show 8 ...)\n");
#else
            if (k < CYGM_ALARM_URGENT_LOW || k > CYGM_ALARM_RATE_FALL || k == CYGM_ALARM_TEST) {
                printf("usage: alarmui test <kind 1-10, not 8>\n");
            } else {
                printf("ALARMUI test %ld requested: %s\n", k,
                       core_request_alarm_test((cygm_alarm_kind_t)k) ? "queued for the engine" : "core not running or queue full");
            }
#endif
        } else {
            with_ui(do_print, "");
        }
        return true;
    }
    if ((a = after(line, "bl")) != NULL) {
        const char *p;
        if (!strcmp(a, "policy")) {
            backlight_policy_print();
        } else if ((p = after(a, "preview")) != NULL) {
            if (!strcmp(p, "end")) {
                backlight_policy_preview_end();
                printf("BL preview end requested\n");
            } else {
                const int pct = atoi(p);
                backlight_policy_preview(pct);
                printf("BL preview %d requested (5..100; the policy applies it within 100 ms)\n", pct);
            }
        } else {
            return false;
        }
        return true;
    }
    if ((a = after(line, "button")) != NULL) {
        const char *p = after(a, "press");
        if (p) {
            button_press((uint32_t)strtoul(p, NULL, 10), true);
        } else if (*a) {
            printf("usage: button | button press <ms>\n");
        }
        button_print();
        return true;
    }
    return false;
}
