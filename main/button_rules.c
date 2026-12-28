/* BOOT key decisions: see button_rules.h. */
#include "button_rules.h"

button_action_t button_action(uint32_t ms, bool got, bool alarm_active, int attempt)
{
    if (ms >= BUTTON_SHORT_MS) return BUTTON_HOLD;
    if (!got) return attempt + 1 < BUTTON_SNAPSHOT_TRIES ? BUTTON_RETRY : BUTTON_ACTIVITY;
    return alarm_active ? BUTTON_SNOOZE : BUTTON_ACTIVITY;
}
