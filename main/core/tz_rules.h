/* Timezone rules and clock arithmetic (pure). See tz_rules.c. */
#pragma once

#include <stdbool.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* POSIX TZ string for an IANA zone; NULL when the zone is not in the table. */
const char *tz_posix_lookup(const char *iana);

/* POSIX TZ string to set: the table entry, else the whole-hour zone implied by the longitude
 * (when coordinates are known), else UTC. Never NULL. */
const char *tz_posix_for(const char *iana, bool have_coords, float lon);

/* Wi-Fi regulatory country code derived from the zone ("US", "DE", "JP", "AU", or "01"). */
const char *tz_wifi_country(const char *iana);

int tz_table_size(void);
const char *tz_table_iana(int i);

long tz_days_from_civil(int y, int m, int d);

/* Local time minus UTC at t, in seconds, under the TZ currently set (setenv + tzset). */
int tz_utc_offset_s(time_t t);

/* Minutes since local midnight at t, under the TZ currently set. */
int tz_local_minute(time_t t);

/* True once t is a real date (2020 or later), i.e. SNTP has set the clock. */
bool tz_time_plausible(time_t t);

#ifdef __cplusplus
}
#endif
