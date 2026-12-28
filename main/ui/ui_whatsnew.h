/*
 * The What's new card (W16 WHATSNEW): shown once on the home screen after a firmware update, when the
 * version last seen (system.seen_version) is not the running one. Lock held for every call.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Called when the home screen is shown and from its poll (a boot through the splash never re-enters
 * ui_show_home()). Opens the card when it is due and nothing else is up; cheap once settled. */
void ui_whatsnew_check(void);
/* Console: forget the seen version so the card shows again; true when the clear was accepted. */
bool ui_whatsnew_reset(void);
/* The card is on screen. */
bool ui_whatsnew_up(void);
/* Bench builds: show these bullets instead of whats_new.h's (NULL restores them). */
void ui_whatsnew_bench_bullets(const char *const *bullets, size_t n);
