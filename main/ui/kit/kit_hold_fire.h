/*
 * KIT_HOLD_FIRE's rule, on the hold-to-confirm state machine (kit_logic.h): a hold that acts the moment its
 * fill completes, with the finger still down, and never asks again. Pure C, host-tested
 * (tests/host/test_kit_hold_fire.c); kit_hold.c drives it from its 100 ms fill step.
 *
 * "Still down" is only the absence of a release: the touch driver reports a release after 60 ms with no
 * contact frame, LVGL turns that into RELEASED, and kit_hold_release() on it before hold_ms takes the machine
 * back to IDLE, so the next press fills from 0.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "kit_logic.h"

/* One step of the fill while the finger is down. True exactly once per press: on the first step at which the
 * press has lasted hold_ms or more. The machine is then IDLE, so the release that ends the press is neither
 * "complete" nor "too short" (kit_hold_release() returns false; the holder ignores it). False in every other
 * state, so a step after the fire, or after a release, never fires. */
bool kit_hold_fire_step(kit_hold_sm_t *h, uint32_t now);
