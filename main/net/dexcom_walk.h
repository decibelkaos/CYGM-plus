/*
 * The order in which a Dexcom sign-in tries the three regional services, as a pure function over
 * a "try this region" callback, so the host tests can drive it with a fake transport.
 *
 * Accounts are regional, so a first sign-in (no region cached) tries all three. Once a region has
 * worked, it is tried first, and a refusal there ends the walk: walking on would cost the same
 * wrong password two more logins, which is how an account gets locked. An outage in the cached
 * region (anything but a refusal) still walks on to the others, but their refusals do not count:
 * they refuse an account that lives elsewhere, and an outage must never read as a wrong password
 * (the core would then hold sign-in for 30 minutes after the outage ended).
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define DX_REGIONS 3   /* dexcom_region_t: 0 US, 1 outside US, 2 Japan */

/* 0 when the region signed in; `reject` when it refused the credentials; anything else is an
 * outage or a transport error. */
typedef int (*dx_try_fn)(void *ctx, int region);

/* cached: the region that last worked for this account, or -1. Returns 0 with *winner set. On
 * failure: with a cached region, that region's own answer; without one, `reject` only when every
 * region refused, else the last outage. *attempts counts the regions tried. */
int dx_walk(int cached, dx_try_fn try_region, void *ctx, int reject, int *winner, int *attempts);

#ifdef __cplusplus
}
#endif
