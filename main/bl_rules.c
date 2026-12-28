#include "bl_rules.h"

#define LEVEL_MIN 5
#define LEVEL_MAX 100

static int clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

int bl_target(const bl_inputs_t *in, const char **reason)
{
    const char *why;
    int level;
    if (in->boost) {
        level = 100;
        why = "alarm boost";
    } else if (in->preview >= 0) {
        level = clamp(in->preview, LEVEL_MIN, LEVEL_MAX);
        why = "preview";
    } else if (in->held >= 0) {
        level = clamp(in->held, LEVEL_MIN, LEVEL_MAX);
        why = "preview released, waiting for the setting";
    } else if (!in->day_set) {
        level = 0;
        why = "day level";
    } else if (in->night && in->home) {
        level = clamp(in->night_level, LEVEL_MIN, LEVEL_MAX);
        why = "night level";
    } else {
        level = clamp(in->day, 0, LEVEL_MAX);
        why = in->night ? "day level (page open at night)" : "day level";
    }
    if (reason) {
        *reason = why;
    }
    return level;
}
