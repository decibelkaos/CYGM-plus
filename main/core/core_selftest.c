/*
 * Device-side checks that need this C library rather than the host's: the timezone table's
 * POSIX strings against the tzdata vectors, through newlib's TZ parser. Built only with
 * CONFIG_CYGM_SELFTEST. The process timezone is restored afterwards.
 */
#include "sdkconfig.h"

#if CONFIG_CYGM_SELFTEST && !CONFIG_CYGM_MODEL_FAKE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "core_internal.h"
#include "tz_rules.h"
#include "tz_vectors.h"

void core_selftest(void)
{
    char saved[MAX_TIMEZONE_LEN];
    const char *cur = getenv("TZ");
    snprintf(saved, sizeof(saved), "%s", cur ? cur : "GMT0");

    size_t nv = sizeof(k_tz_vectors) / sizeof(k_tz_vectors[0]);
    int bad = 0, tolerated = 0, zones_bad = 0;
    const char *last_bad = "";
    for (size_t i = 0; i < nv; i++) {
        const tz_vector_t *v = &k_tz_vectors[i];
        const char *posix = tz_posix_lookup(v->iana);
        if (posix == NULL) { bad++; continue; }
        setenv("TZ", posix, 1);
        tzset();
        int got = tz_utc_offset_s((time_t)v->utc);
        // The same two tolerances as tests/host/test_tz.c, and no others.
        if ((strcmp(v->iana, "Africa/Casablanca") == 0 && v->offset_s == 0 && got == 3600) ||
            (strcmp(v->iana, "America/Havana") == 0 && v->utc < 1805000400 && v->offset_s == -14400 &&
             got == -18000)) {
            tolerated++;
            continue;
        }
        if (got != v->offset_s) {
            bad++;
            if (strcmp(last_bad, v->iana) != 0) {
                zones_bad++;
                last_bad = v->iana;
                printf("SELFTEST tz MISMATCH %s \"%s\" at %lld: newlib %+d s, tzdata %+d s\n", v->iana, posix,
                       (long long)v->utc, got, (int)v->offset_s);
            }
        }
    }
    printf("SELFTEST tz %s: %u vectors, %d wrong in %d zones, %d tolerated\n", bad ? "FAIL" : "PASS",
           (unsigned)nv, bad, zones_bad, tolerated);

    setenv("TZ", saved, 1);
    tzset();
}

#endif
