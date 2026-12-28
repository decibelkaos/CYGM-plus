/*
 * The firmware update screens (W8): the Update page (scr_update_open() in ui_screens.h) and the one
 * cache of the update service's status that the page, the System page's row and the home chip read.
 * Every function runs with the LVGL lock held.
 */
#pragma once

#include <stdbool.h>

#include "cygm_update.h"

/* The update service's status: read again only when cygm_update_seq() has moved, so the kit's 250 ms
 * row redraws cost no lock. A missed read keeps the copy read last. false only until the first read
 * succeeds; out may be NULL. */
bool scr_update_read(cygm_update_status_t *out);
