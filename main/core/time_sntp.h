/* SNTP and the process timezone, from the shipped firmware's features/time_system.c. */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start (or restart) SNTP polling against up to three public servers. */
void time_sntp_start(void);

/* Set the process timezone from an IANA name (see tz_rules.h for the fallbacks). */
void time_apply_tz(const char *iana, bool have_coords, float lon);

/* SNTP has set the clock. */
bool time_synced(void);

#ifdef __cplusplus
}
#endif
