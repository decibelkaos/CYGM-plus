/* The UI's age and duration words (ui_age.h). Pure C: the host suite compiles this file. */
#include "ui_age.h"

#include <stdio.h>

void ui_fmt_duration(int seconds, char *buf, size_t n)
{
    const int min = seconds < 0 ? 0 : seconds / 60;
    if (min < 60) {
        snprintf(buf, n, "%d min", min);
    } else if (min < 24 * 60) {
        if (min % 60) {
            snprintf(buf, n, "%d h %d min", min / 60, min % 60);
        } else {
            snprintf(buf, n, "%d h", min / 60);
        }
    } else {
        const int days = min / (24 * 60);
        snprintf(buf, n, "%d %s", days, days == 1 ? "day" : "days");
    }
}

void ui_fmt_ago(int age_s, bool capital, char *buf, size_t n)
{
    if (age_s < 60) {
        snprintf(buf, n, "%s", capital ? "Just now" : "just now");
        return;
    }
    char d[32];
    ui_fmt_duration(age_s, d, sizeof(d));
    snprintf(buf, n, "%s ago", d);
}
