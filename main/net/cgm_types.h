/*
 * Provider-agnostic CGM types. The Dexcom definitions double as the common ones, as in the
 * shipped firmware; the alarm-extension blob that used to live here is in core/alarm_types.h.
 */
#ifndef CGM_TYPES_H
#define CGM_TYPES_H

#include <stdint.h>
#include "dexcom_api.h"

typedef dexcom_trend_t   cgm_trend_t;
typedef dexcom_status_t  cgm_status_t;
typedef dexcom_glucose_t cgm_glucose_t;

#define cgm_trend_description dexcom_trend_description

// Active CGM provider. The values index the provider table in core/providers.c.
typedef enum {
    CGM_PROVIDER_DEXCOM = 0,
    CGM_PROVIDER_LIBRE,
    CGM_PROVIDER_NIGHTSCOUT,
    CGM_PROVIDER_COUNT,
} cgm_provider_t;

#endif // CGM_TYPES_H
