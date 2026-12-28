/*
 * Wi-Fi screens: the network list, joining, saved networks, a hidden network, and the status label
 * page (NET-3). scr_wifi_open() is in ui_screens.h. Every function runs with the LVGL lock held.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ui_screens.h"

/* The status label page opened from the home Wi-Fi icon: the current state in one sentence,
 * Retry now, and a way to the network list. ui_flow_t has no field to ask scr_wifi_open() for it,
 * so it has its own entry point. */
void scr_wifi_status_open(const ui_flow_t *flow);

/* Bench console evidence (console_netui.c); defined only with CONFIG_CYGM_BENCH_CONSOLE. */
typedef enum { NETUI_SHOW_RUNNING, NETUI_SHOW_OK, NETUI_SHOW_FAILED, NETUI_SHOW_INVALID } netui_show_t;
/* Opens the Wi-Fi list and over it the join page for `ssid`, in a forced state (no operation runs):
 * running, OK with `reason` 0 or CYGM_R_WIFI_NO_INTERNET, failed with `reason`, or the local
 * passphrase message (reason = a netui_pass_t). False when a page could not be opened. */
bool scr_wifi_show_join(const char *ssid, bool secured, netui_show_t what, uint16_t reason);
/* Opens the Wi-Fi list and the page of the first saved network. */
bool scr_wifi_show_saved(void);
/* What the status page reads in place of the snapshot, so each state can be shown on a build
 * that cannot produce it; on = false follows the snapshot again. */
void scr_wifi_force_status(bool on, bool connected, int8_t rssi, uint32_t faults, uint16_t reason);
