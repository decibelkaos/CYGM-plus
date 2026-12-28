/* Dexcom region walk: see dexcom_walk.h. */
#include "dexcom_walk.h"

#include <stdbool.h>

int dx_walk(int cached, dx_try_fn try_region, void *ctx, int reject, int *winner, int *attempts)
{
    int order[DX_REGIONS] = {0, 1, 2};
    bool have_cache = cached >= 0 && cached < DX_REGIONS;
    if (cached == 1) {
        order[0] = 1;
        order[1] = 0;
    } else if (cached == 2) {
        order[0] = 2;
        order[1] = 0;
        order[2] = 1;
    }

    int first = 0;          // the cached region's own answer
    int outage = 0;         // the last answer that was neither a sign-in nor a refusal
    int tried = 0;
    for (int i = 0; i < DX_REGIONS; i++) {
        int err = try_region(ctx, order[i]);
        tried++;
        if (attempts) *attempts = tried;
        if (err == 0) {
            if (winner) *winner = order[i];
            return 0;
        }
        if (i == 0) first = err;
        if (err != reject) outage = err;
        if (have_cache && i == 0 && err == reject) return reject;
    }
    // An account lives in one region, so the other regions refuse it as unknown. With a cached
    // region its own answer is the truth; without one, a refusal counts only when every region
    // answered with one, because a region that was down may be the account's home.
    if (have_cache) return first;
    return outage ? outage : reject;
}
