/*
 * The settings service's pure core (settings_schema.h): the table, validation, the blob mapping,
 * the staging queue and the apply sequence. Built into the real core, the fake and the host tests.
 */
#include "settings_schema.h"

#include <string.h>

const ss_row_t ss_rows[SS_ROWS] = {
#define SS_ROW(id, name, type, flags, lo, hi, def, step, len, storage) \
    { id, { name, type, flags, lo, hi, def, step, len }, storage },
#include "settings_rows.h"
#undef SS_ROW
};

int ss_index(cygm_setting_id_t id)
{
    for (int i = 0; i < SS_ROWS; i++) {
        if (ss_rows[i].id == id) return i;
    }
    return -1;
}

int ss_index_by_name(const char *name)
{
    if (name == NULL) return -1;
    for (int i = 0; i < SS_ROWS; i++) {
        if (strcmp(ss_rows[i].d.name, name) == 0) return i;
    }
    return -1;
}

/* Position of a string row among the string rows. */
static int str_slot(int idx)
{
    int slot = 0;
    for (int i = 0; i < idx; i++) {
        if (ss_rows[i].d.type == CYGM_ST_STR) slot++;
    }
    return slot;
}

static cygm_set_err_t check_common(int idx, bool want_str, bool locked)
{
    if (idx < 0 || idx >= SS_ROWS) return CYGM_SET_BAD_ID;
    const cygm_setting_desc_t *d = &ss_rows[idx].d;
    if ((d->type == CYGM_ST_STR) != want_str) return CYGM_SET_BAD_ID;
    if (d->flags & CYGM_SF_READONLY) return CYGM_SET_READONLY;
    if (locked && (d->flags & CYGM_SF_LOCKABLE)) return CYGM_SET_LOCKED;
    return CYGM_SET_OK;
}

cygm_set_err_t ss_check_i(int idx, int32_t v, bool locked)
{
    cygm_set_err_t err = check_common(idx, false, locked);
    if (err != CYGM_SET_OK) return err;
    const ss_row_t *r = &ss_rows[idx];
    if (r->nz_min > 0 && v == 0) return CYGM_SET_OK;
    const int32_t lo = r->nz_min > 0 ? r->nz_min : r->d.min;
    if (v < lo || v > r->d.max) return CYGM_SET_RANGE;
    if (r->d.step > 1 && (v - r->d.min) % r->d.step != 0) return CYGM_SET_RANGE;
    return CYGM_SET_OK;
}

cygm_set_err_t ss_check_s(int idx, const char *v, bool locked)
{
    cygm_set_err_t err = check_common(idx, true, locked);
    if (err != CYGM_SET_OK) return err;
    if (v == NULL) return CYGM_SET_RANGE;
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)v; *p; p++, n++) {
        if (*p < 0x20 || *p == 0x7F) return CYGM_SET_RANGE;
    }
    return n <= ss_rows[idx].d.max_len ? CYGM_SET_OK : CYGM_SET_RANGE;
}

/* ---------------- blob mapping ---------------- */

static const alarm_config_t *tier_c(const cgm_alarms_t *a, int t)
{
    switch (t) {
    case SS_T_URGENT_HIGH: return &a->high_alarm;
    case SS_T_HIGH:        return &a->high_warning;
    case SS_T_LOW:         return &a->low_warning;
    default:               return &a->low_alarm;
    }
}

static alarm_config_t *tier(cgm_alarms_t *a, int t)
{
    return (alarm_config_t *)tier_c(a, t);
}

void ss_urgent_low_put(cgm_alarms_t *a, cygm_alarm_ext_t *x, int32_t mgdl)
{
    /* The floor is a byte the engine and the NVS layer hold to 40-90; above 90 the Low Alarm threshold
     * (on, and the larger of the two) carries the value, and the floor stays the highest it can be. */
    x->urgent_low_floor = (uint8_t)(mgdl > 90 ? 90 : mgdl);
    a->low_alarm.threshold = (int)mgdl;
    a->low_alarm.enabled = true;
}

int32_t ss_urgent_low_get(const cgm_alarms_t *a, const cygm_alarm_ext_t *x)
{
    /* The engine's rule (ae_urgent_low_threshold), so a blob written before G4 reads as what applies. */
    int32_t floor_mgdl = x->urgent_low_floor;
    if (floor_mgdl < 40 || floor_mgdl > 90) floor_mgdl = 55;
    if (!a->low_alarm.enabled) return floor_mgdl;
    return a->low_alarm.threshold > floor_mgdl ? a->low_alarm.threshold : floor_mgdl;
}

static const int WX_MINUTES[] = {15, 30, 60};

int ss_wx_minutes(int32_t index)
{
    return (index >= 0 && index < 3) ? WX_MINUTES[index] : WX_MINUTES[0];
}

int32_t ss_wx_index(int minutes)
{
    if (minutes <= 22) return 0;
    if (minutes <= 45) return 1;
    return 2;
}

static int32_t blob_get(const ss_values_t *v, const ss_row_t *r)
{
    const uint8_t *ext = (const uint8_t *)&v->ext;
    switch (r->store) {
    case SS_TIER: {
        const alarm_config_t *c = tier_c(&v->alarms, r->a);
        switch (r->b) {
        case SS_F_ON:     return c->enabled ? 1 : 0;
        case SS_F_MGDL:   return c->threshold;
        case SS_F_SOUND:  return c->audio_enabled ? 1 : 0;
        case SS_F_TONE:   return (int32_t)c->tone;
        case SS_F_VOLUME: return c->volume;
        default:          return c->visual_enabled ? 1 : 0;
        }
    }
    case SS_EXT:     return ext[r->a];
    case SS_EXT_NOT: return ext[r->a] ? 0 : 1;
    case SS_MASK:    return (v->ext.persistent_mask & r->a) ? 1 : 0;
    case SS_QUIET:   return ext[r->a] * 60 + ext[r->a + 1];
    default:         return ss_urgent_low_get(&v->alarms, &v->ext);
    }
}

static void blob_put(ss_values_t *v, const ss_row_t *r, int32_t x)
{
    uint8_t *ext = (uint8_t *)&v->ext;
    switch (r->store) {
    case SS_TIER: {
        alarm_config_t *c = tier(&v->alarms, r->a);
        switch (r->b) {
        case SS_F_ON:     c->enabled = x != 0; break;
        case SS_F_MGDL:   c->threshold = (int)x; break;
        case SS_F_SOUND:  c->audio_enabled = x != 0; break;
        case SS_F_TONE:   c->tone = (alarm_tone_t)x; break;
        case SS_F_VOLUME: c->volume = (uint8_t)x; break;
        default:          c->visual_enabled = x != 0; break;
        }
        break;
    }
    case SS_EXT:     ext[r->a] = (uint8_t)x; break;
    case SS_EXT_NOT: ext[r->a] = x ? 0 : 1; break;
    case SS_MASK:
        if (x) v->ext.persistent_mask |= r->a;
        else v->ext.persistent_mask &= (uint8_t)~r->a;
        break;
    case SS_QUIET:
        ext[r->a] = (uint8_t)(x / 60);
        ext[r->a + 1] = (uint8_t)(x % 60);
        break;
    default:
        ss_urgent_low_put(&v->alarms, &v->ext, x);
        break;
    }
}

static bool in_blob(const ss_row_t *r)
{
    return r->store >= SS_TIER;
}

/* Which blob a row lives in: 1 cgm_alarms, 2 alarm_ext, 3 both (the urgent low). */
static int blob_of(const ss_row_t *r)
{
    if (r->store == SS_URGENT_LOW) return 3;
    return r->store == SS_TIER ? 1 : 2;
}

void ss_decode(ss_values_t *v)
{
    for (int i = 0; i < SS_ROWS; i++) {
        if (in_blob(&ss_rows[i])) v->i[i] = blob_get(v, &ss_rows[i]);
    }
}

void ss_defaults(ss_values_t *v)
{
    memset(v, 0, sizeof(*v));
    for (int i = 0; i < SS_ROWS; i++) {
        if (ss_rows[i].d.type != CYGM_ST_STR) ss_put_i(v, i, ss_rows[i].d.def);
    }
}

const char *ss_get_s(const ss_values_t *v, int idx)
{
    return v->s[str_slot(idx)];
}

void ss_put_i(ss_values_t *v, int idx, int32_t x)
{
    const ss_row_t *r = &ss_rows[idx];
    if (in_blob(r)) {
        blob_put(v, r, x);
        ss_decode(v);
    } else {
        v->i[idx] = x;
    }
}

void ss_put_s(ss_values_t *v, int idx, const char *s)
{
    char *dst = v->s[str_slot(idx)];
    size_t n = strlen(s);
    if (n > SS_STR_CAP - 1) n = SS_STR_CAP - 1;
    memcpy(dst, s, n);
    dst[n] = '\0';
}

/* ---------------- staging and apply ---------------- */

bool ss_queue_push(ss_queue_t *q, const ss_stage_t *e, size_t n)
{
    if (n > (size_t)(SS_STAGE_MAX - q->n)) return false;
    memcpy(&q->e[q->n], e, n * sizeof(*e));
    q->n = (uint8_t)(q->n + n);
    return true;
}

size_t ss_queue_take(ss_queue_t *q, ss_stage_t *out)
{
    const size_t n = q->n;
    memcpy(out, q->e, n * sizeof(*out));
    q->n = 0;
    return n;
}

int ss_apply(ss_values_t *work, const ss_stage_t *e, size_t n, ss_batch_t *b, const ss_apply_ops_t *ops)
{
    memset(b, 0, sizeof(*b));
    for (size_t k = 0; k < n && k < SS_STAGE_MAX; k++) {
        const int idx = ss_index(e[k].id);
        if (idx < 0) continue;
        const ss_row_t *r = &ss_rows[idx];
        bool changed;
        if (r->d.type == CYGM_ST_STR) {
            const char *cur = ss_get_s(work, idx);
            b->old_v[k] = (int32_t)strlen(cur);
            b->new_v[k] = (int32_t)strlen(e[k].s);
            changed = strcmp(cur, e[k].s) != 0;
            if (changed) ss_put_s(work, idx, e[k].s);
        } else {
            b->old_v[k] = work->i[idx];
            b->new_v[k] = e[k].v;
            changed = work->i[idx] != e[k].v;
            if (changed) ss_put_i(work, idx, e[k].v);
        }
        if (!changed) continue;
        b->row[idx] = 1;
        b->any = true;
        if (in_blob(r)) {
            const int which = blob_of(r);
            if (which & 1) b->alarms = true;
            if (which & 2) b->ext = true;
        }
        if (r->store == SS_TIME) b->time = true;
        if (e[k].id == CYGM_SETTING_PLACE_TIMEZONE || e[k].id == CYGM_SETTING_PLACE_WEATHER_MIN) b->net = true;
    }
    if (!b->any) return 0;
    const int err = ops->write(ops->ctx, work, b);
    if (err != 0) return err;
    if ((b->alarms || b->ext) && ops->engine) ops->engine(ops->ctx, work);
    ops->publish(ops->ctx, work, b);
    return 0;
}

void ss_publish(ss_values_t *cache, const ss_values_t *work, const ss_batch_t *b)
{
    for (int i = 0; i < SS_ROWS; i++) {
        if (!b->row[i]) continue;
        if (ss_rows[i].d.type == CYGM_ST_STR) {
            memcpy(cache->s[str_slot(i)], work->s[str_slot(i)], SS_STR_CAP);
        } else {
            cache->i[i] = work->i[i];
        }
    }
    if (b->alarms || b->ext) {
        cache->alarms = work->alarms;
        cache->ext = work->ext;
        ss_decode(cache);
    }
}

bool ss_take_readonly(ss_values_t *cache, const ss_values_t *fresh)
{
    bool changed = false;
    for (int i = 0; i < SS_ROWS; i++) {
        if (!(ss_rows[i].d.flags & CYGM_SF_READONLY)) continue;
        if (ss_rows[i].d.type == CYGM_ST_STR) {
            char *dst = cache->s[str_slot(i)];
            const char *src = fresh->s[str_slot(i)];
            if (strcmp(dst, src) != 0) {
                memcpy(dst, src, SS_STR_CAP);
                changed = true;
            }
        } else if (cache->i[i] != fresh->i[i]) {
            cache->i[i] = fresh->i[i];
            changed = true;
        }
    }
    return changed;
}
