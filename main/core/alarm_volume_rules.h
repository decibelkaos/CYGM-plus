/*
 * The volume a stored alarm blob may load with (spec D.1: every audible tier 10-100 %, the sound
 * switch being how a tier is muted). A stored 0 would be a silent alarm with its sound switched on.
 * Header-only and pure, for nvs_config.c's loaders and the host tests.
 */
#pragma once

#include <stdint.h>

#define ALARM_VOLUME_MIN 10
#define ALARM_VOLUME_MAX 100

/* A tier's stored volume: over 100 is not a value anything wrote, so the tier's default; under
 * 10 is raised to 10. */
static inline uint8_t alarm_volume_load_tier(uint8_t stored, uint8_t def)
{
    if (stored > ALARM_VOLUME_MAX) return def;
    return stored < ALARM_VOLUME_MIN ? ALARM_VOLUME_MIN : stored;
}

/* The data-gap alert's stored volume, clamped to 10-100. */
static inline uint8_t alarm_volume_load_gap(uint8_t stored)
{
    if (stored < ALARM_VOLUME_MIN) return ALARM_VOLUME_MIN;
    return stored > ALARM_VOLUME_MAX ? ALARM_VOLUME_MAX : stored;
}
