/* Reading rules: see reading_rules.h. */
#include "reading_rules.h"

rr_verdict_t rr_check(int mgdl, time_t t, bool clock_synced, time_t now, bool have_last, time_t last_t)
{
    // Central plausibility clamp over the per-provider checks: a value outside the
    // physiological range is not a reading, and 0 in particular would be an urgent low.
    if (mgdl < RR_MIN_MGDL || mgdl > RR_MAX_MGDL) return RR_IMPLAUSIBLE;
    // A reading dated in the future would wedge the out-of-order rule against every genuine
    // reading after it.
    if (clock_synced && (int64_t)t > (int64_t)now + RR_FUTURE_SKEW_S) return RR_FUTURE;
    // A repeat, or one that predates the stored reading, must not regress the live number,
    // the history order or the slope.
    if (have_last && t == last_t) return RR_DUPLICATE;
    if (have_last && t < last_t) return RR_OUT_OF_ORDER;
    return RR_ACCEPT;
}

int rr_delta(int mgdl, time_t t, bool have_prev, int prev_mgdl, time_t prev_t)
{
    if (!have_prev || t <= prev_t) return INT16_MIN;
    if ((int64_t)t - (int64_t)prev_t > RR_DELTA_MAX_GAP_S) return INT16_MIN;
    return mgdl - prev_mgdl;
}

int32_t rr_age_at_receipt(time_t reading_t, bool clock_synced, time_t now)
{
    if (!clock_synced || reading_t <= 0) return 0;
    int64_t age = (int64_t)now - (int64_t)reading_t;
    return age > 0 ? (int32_t)(age > INT32_MAX ? INT32_MAX : age) : 0;
}

int32_t rr_age_s(int32_t age_at_receipt_s, int64_t stamp_mono_ms, int64_t now_mono_ms)
{
    int64_t since = (now_mono_ms - stamp_mono_ms) / 1000;
    if (since < 0) since = 0;
    int64_t age = (int64_t)age_at_receipt_s + since;
    return age > INT32_MAX ? INT32_MAX : (int32_t)age;
}

cygm_data_state_t rr_state(const rr_state_in_t *in)
{
    if (!in->configured) return CYGM_DATA_NOT_CONFIGURED;
    if (in->auth_failed) return CYGM_DATA_AUTH;
    if (in->fetch_failed) return CYGM_DATA_ERROR;
    if (!in->ever_received) return CYGM_DATA_NONE;
    if (in->age_s > RR_STALE_AFTER_S) return CYGM_DATA_STALE;
    return CYGM_DATA_OK;
}

int rr_backoff_s(int failures, bool signal_loss)
{
    int s = RR_POLL_S;
    if (failures >= 10) s = 600;
    else if (failures >= 6) s = 300;
    else if (failures >= 3) s = 180;
    // The sensor is offline and the data will not change quickly: no point polling fast.
    if (signal_loss && s < 300) s = 300;
    return s;
}
