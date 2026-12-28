/*
 * The memory card screens (W11): the Memory card page (scr_sd_open() in ui_screens.h) and the one cache of
 * the card service's status that the page and the System page's row read. Every function runs with the LVGL
 * lock held.
 */
#pragma once

#include <stdbool.h>

#include "cygm_sd.h"

/* The card service's status: read again only when cygm_sd_seq() has moved, so the kit's 250 ms row redraws
 * cost no lock. A missed read keeps the copy read last. false only until the first read succeeds; out may be
 * NULL. */
bool scr_sd_read(cygm_sd_status_t *out);
