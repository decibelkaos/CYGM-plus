/* KIT_HOLD_FIRE's rule: see kit_hold_fire.h. */
#include "kit_hold_fire.h"

bool kit_hold_fire_step(kit_hold_sm_t *h, uint32_t now)
{
    if (h->state != KIT_HS_FILLING && h->state != KIT_HS_FULL) {
        return false;
    }
    if (kit_hold_fill(h, now) < 1000) {
        return false;
    }
    kit_hold_cancel(h);
    return true;
}
