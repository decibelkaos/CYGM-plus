/*
 * Glucose-data screens: choose the glucose service, sign in to it, its account page.
 * scr_source_open() is in ui_screens.h. Every function runs with the LVGL lock held.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cygm_ops.h"
#include "ui_screens.h"

/* Bench console evidence (console_netui.c); defined only with CONFIG_CYGM_BENCH_CONSOLE. Each
 * opens the glucose-data page and over it one page. */
typedef enum { NETUI_SRC_RUNNING, NETUI_SRC_OK, NETUI_SRC_WAIT, NETUI_SRC_FAILED } netui_src_show_t;
/* The sign-in form of `s` in a forced result state (no operation runs). OK shows the latest
 * reading from the snapshot, WAIT "waiting for the first reading", FAILED the sentence of `reason`
 * with the previous-service line when `previous` is set. */
bool scr_source_show_result(cygm_source_t s, netui_src_show_t what, uint16_t reason, bool previous);
bool scr_source_show_form(cygm_source_t s);
bool scr_source_show_account(void);
