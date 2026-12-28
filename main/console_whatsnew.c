/*
 * Bench console for the What's new card (ui_whatsnew.h), both builds:
 *
 *   whatsnew     forget the seen version and, when the home screen is up, show the card again now
 *
 * Bench builds only: the product console's gate (console.c) answers help, info, status and W13's three alone.
 */
#include <stdio.h>
#include <string.h>

#include "console.h"
#include "ui.h"
#include "ui_whatsnew.h"

bool console_whatsnew_cmd(char *line)
{
    char word[16];
    snprintf(word, sizeof(word), "%.*s", (int)strcspn(line, " "), line);
    if (strcmp(word, "whatsnew") != 0) {
        return false;
    }
    if (!ui_lock(1000)) {
        printf("WHATSNEW LVGL lock not obtained\n");
        return true;
    }
    ui_whatsnew_reset();
    if (ui_home_active()) {
        ui_whatsnew_check();
        printf("WHATSNEW card %s\n", ui_whatsnew_up() ? "up" : "not shown (first run unfinished, an overlay or an alarm)");
    } else {
        printf("WHATSNEW due: shows when the home screen is next shown\n");
    }
    ui_unlock();
    return true;
}
