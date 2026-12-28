/*
 * What a BOOT key press does (button.c), as a pure function, so the host tests check it and the
 * press handler can retry an unread snapshot without blocking the esp_timer task.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BUTTON_SHORT_MS        1000   /* shorter is a press, longer a hold */
#define BUTTON_SNAPSHOT_TRIES  3      /* reads of the snapshot before the press counts as activity */

typedef enum {
    BUTTON_HOLD,       /* no action yet (hold actions are W2) */
    BUTTON_SNOOZE,     /* an alarm stands: snooze it */
    BUTTON_ACTIVITY,   /* no alarm, or the state could not be read after every try: activity only */
    BUTTON_RETRY,      /* the snapshot was not read: try again shortly */
} button_action_t;

/* A press of `ms`; `got` and `alarm_active` from the snapshot read on try `attempt` (0 first). A
 * snooze is never sent on an unread snapshot: with no alarm standing it would pre-snooze the next. */
button_action_t button_action(uint32_t ms, bool got, bool alarm_active, int attempt);
