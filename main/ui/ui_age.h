/*
 * The one way the UI writes how old something is: a reading, the last update, a sign-in. Pure C
 * (no LVGL), so the host suite checks it (tests/host/test_netui.c) and every screen can use it.
 *
 *   ui_fmt_duration:  "0 min", "3 min", "1 h", "1 h 5 min", "1 day", "3 days"
 *   ui_fmt_ago:       "just now" (under a minute), "3 min ago", "1 h 5 min ago", "2 days ago";
 *                     with capital set, "Just now", for the start of a line
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

void ui_fmt_duration(int seconds, char *buf, size_t n);
void ui_fmt_ago(int age_s, bool capital, char *buf, size_t n);
