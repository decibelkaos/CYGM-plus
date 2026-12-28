/*
 * The settings service for the real core (cygm_settings.h, settings_internal.h, spec D.1).
 *
 * The cache, the staging queue and the last change live in one PSRAM block behind s_lock, which is
 * only ever held for copies (the UI waits for it 2 ms at most). core_tick drains the queue in
 * settings_apply_staged(): it writes NVS first (settings_store.c, one commit), and only when that
 * succeeded hands alarm rows to the engine and publishes the rows into the cache, the g_core
 * mirrors the snapshot reads, and the seq. A failed write therefore leaves NVS, the engine and the
 * cache on the old values. Lock order: s_store_lock, g_engine_lock, g_core_lock, s_lock.
 */
#include "sdkconfig.h"

#if !CONFIG_CYGM_MODEL_FAKE

#include <stdio.h>
#include <string.h>

#include "core_internal.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "settings_internal.h"
#include "settings_schema.h"
#include "settings_store.h"

static const char *TAG = "SET";

typedef struct {
    ss_values_t           cache;
    ss_values_t           work;
    ss_values_t           undo;   /* the old values, rewritten after a failed write */
    ss_queue_t            queue;
    ss_stage_t            batch[SS_STAGE_MAX];
    ss_batch_t            info;
    cygm_setting_change_t last;
    bool                  have_last;
} settings_mem_t;

static settings_mem_t *s_mem;            /* PSRAM */
static SemaphoreHandle_t s_lock;         /* cache, queue, last change; copies only */
static SemaphoreHandle_t s_store_lock;   /* settings-owned NVS keys (settings_store.h) */
static volatile bool s_ready;
static volatile bool s_staged;           /* the queue may hold something: the tick's cheap check */
static volatile uint32_t s_seq;
static volatile esp_err_t s_last_err = ESP_OK;
static volatile uint32_t s_apply_max_us;

/* ---------------- reading ---------------- */

static bool take(TickType_t wait)
{
    return s_ready && xSemaphoreTake(s_lock, wait) == pdTRUE;
}

static bool get_i(cygm_setting_id_t id, int32_t *out, TickType_t wait)
{
    const int idx = ss_index(id);
    if (idx < 0 || out == NULL || ss_rows[idx].d.type == CYGM_ST_STR || !take(wait)) return false;
    *out = s_mem->cache.i[idx];
    xSemaphoreGive(s_lock);
    return true;
}

static bool get_s(cygm_setting_id_t id, char *out, size_t n, TickType_t wait)
{
    const int idx = ss_index(id);
    if (idx < 0 || out == NULL || n == 0 || ss_rows[idx].d.type != CYGM_ST_STR || !take(wait)) return false;
    const char *s = ss_get_s(&s_mem->cache, idx);
    const size_t len = strlen(s);
    const bool fits = len < n;
    if (fits) memcpy(out, s, len + 1);
    xSemaphoreGive(s_lock);
    if (!fits) out[0] = '\0';
    return fits;
}

const cygm_setting_desc_t *cygm_setting_desc(cygm_setting_id_t id)
{
    const int idx = ss_index(id);
    return idx < 0 ? NULL : &ss_rows[idx].d;
}

uint32_t cygm_settings_seq(void) { return s_seq; }

bool cygm_setting_get_i(cygm_setting_id_t id, int32_t *out) { return get_i(id, out, pdMS_TO_TICKS(2)); }

bool cygm_setting_get_s(cygm_setting_id_t id, char *out, size_t n) { return get_s(id, out, n, pdMS_TO_TICKS(2)); }

bool settings_cache_i(cygm_setting_id_t id, int32_t *out) { return get_i(id, out, portMAX_DELAY); }

bool settings_cache_s(cygm_setting_id_t id, char *out, size_t n) { return get_s(id, out, n, portMAX_DELAY); }

bool cygm_setting_last_change(cygm_setting_change_t *out)
{
    if (out == NULL || !take(pdMS_TO_TICKS(2))) return false;
    const bool have = s_mem->have_last;
    if (have) *out = s_mem->last;
    xSemaphoreGive(s_lock);
    return have;
}

esp_err_t settings_last_error(void) { return s_last_err; }

bool settings_ready(void) { return s_ready; }

uint32_t settings_apply_max_us(void) { return s_apply_max_us; }

bool settings_fail_writes(bool on)
{
    settings_store_fail(on);
    return true;
}

size_t cygm_settings_export(char *buf, size_t n)
{
    if (!s_ready) {
        if (buf && n) buf[0] = '\0';
        return 0;
    }
    /* Copy first: the serializer is too slow to run under the lock the UI waits on. */
    ss_values_t *v = heap_caps_malloc(sizeof(*v), MALLOC_CAP_SPIRAM);
    if (v == NULL || !take(pdMS_TO_TICKS(50))) {
        heap_caps_free(v);
        if (buf && n) buf[0] = '\0';
        return 0;
    }
    *v = s_mem->cache;
    xSemaphoreGive(s_lock);
    const size_t len = ss_export(v, buf, n);
    heap_caps_free(v);
    return len;
}

/* ---------------- staging ---------------- */

static cygm_set_err_t stage(const ss_stage_t *e, size_t n)
{
    if (!s_ready || xSemaphoreTake(s_lock, pdMS_TO_TICKS(2)) != pdTRUE) return CYGM_SET_BUSY;
    const bool ok = ss_queue_push(&s_mem->queue, e, n);
    if (ok) s_staged = true;
    xSemaphoreGive(s_lock);
    if (!ok) return CYGM_SET_BUSY;
    core_tick_wake();
    return CYGM_SET_OK;
}

cygm_set_err_t settings_set_i_from(cygm_setting_id_t id, int32_t v, uint8_t origin)
{
    const cygm_set_err_t err = ss_check_i(ss_index(id), v, false);
    if (err != CYGM_SET_OK) return err;
    ss_stage_t e;
    memset(&e, 0, sizeof(e));
    e.id = id;
    e.origin = origin;
    e.v = v;
    return stage(&e, 1);
}

cygm_set_err_t settings_set_s_from(cygm_setting_id_t id, const char *v, uint8_t origin)
{
    const cygm_set_err_t err = ss_check_s(ss_index(id), v, false);
    if (err != CYGM_SET_OK) return err;
    ss_stage_t e;
    memset(&e, 0, sizeof(e));
    e.id = id;
    e.origin = origin;
    snprintf(e.s, sizeof(e.s), "%s", v);
    return stage(&e, 1);
}

cygm_set_err_t cygm_setting_set_i(cygm_setting_id_t id, int32_t v) { return settings_set_i_from(id, v, SS_ORIGIN_SCREEN); }

cygm_set_err_t cygm_setting_set_s(cygm_setting_id_t id, const char *v) { return settings_set_s_from(id, v, SS_ORIGIN_SCREEN); }

cygm_set_err_t cygm_settings_set_group(const cygm_setting_id_t *ids, const int32_t *vals, size_t n)
{
    if (n == 0) return CYGM_SET_OK;
    if (ids == NULL || vals == NULL || n > SS_STAGE_MAX) return CYGM_SET_RANGE;
    for (size_t k = 0; k < n; k++) {
        const cygm_set_err_t err = ss_check_i(ss_index(ids[k]), vals[k], false);
        if (err != CYGM_SET_OK) return err;
    }
    /* Pushed one by one under the lock once the room is known, so no stack array of entries. */
    if (!s_ready || xSemaphoreTake(s_lock, pdMS_TO_TICKS(2)) != pdTRUE) return CYGM_SET_BUSY;
    const bool room = (size_t)(SS_STAGE_MAX - s_mem->queue.n) >= n;
    for (size_t k = 0; room && k < n; k++) {
        ss_stage_t *e = &s_mem->queue.e[s_mem->queue.n++];
        memset(e, 0, sizeof(*e));
        e->id = ids[k];
        e->origin = SS_ORIGIN_SCREEN;
        e->v = vals[k];
    }
    if (room) s_staged = true;
    xSemaphoreGive(s_lock);
    if (!room) return CYGM_SET_BUSY;
    core_tick_wake();
    return CYGM_SET_OK;
}

void cygm_settings_restore_defaults(uint32_t group_mask)
{
    (void)group_mask;   /* W2 (SET-3) */
}

/* ---------------- apply ---------------- */

typedef struct {
    bool              thr_valid;
    cygm_thresholds_t thr;
    bool              tz_filled;   /* op_write put the zone in use into the set; it is not the user's */
    esp_err_t         err;
    const ss_stage_t *e;
    size_t            n;
} apply_ctx_t;

static void record_last(const apply_ctx_t *c, const ss_batch_t *b, bool saved)
{
    /* s_lock held. */
    const size_t k = c->n - 1;
    s_mem->last.id = c->e[k].id;
    s_mem->last.old_i = b->old_v[k];
    s_mem->last.new_i = b->new_v[k];
    s_mem->last.origin = c->e[k].origin;
    s_mem->last.seq = ++s_seq;
    s_mem->last.saved = saved;
    s_mem->have_last = true;
}

static int op_write(void *ctx, ss_values_t *work, ss_batch_t *b)
{
    apply_ctx_t *c = ctx;
    CORE_LOCK();
    const bool dst = g_core.dst;
    char tz[MAX_TIMEZONE_LEN];
    snprintf(tz, sizeof(tz), "%s", g_core.tz);
    xSemaphoreGive(g_core_lock);
    const int tzi = ss_index(CYGM_SETTING_PLACE_TIMEZONE);
    if (b->time && !b->row[tzi]) {
        /* The clock alone changed: the set is written with the zone in use (the core may have
         * geocoded a new one since boot), and the cache learns it too. */
        ss_put_s(work, tzi, tz);
        b->row[tzi] = 1;
        c->tz_filled = true;
    }
    c->err = settings_store_write(work, b, dst);
    if (c->err != ESP_OK) {
        /* nvs_commit() does not group keys (a no-op in IDF 5.5): every key written before the
         * failure has landed. Put the old values back over the same keys, best effort; the zone
         * of the time set stays the one in use. */
        ss_values_t *undo = &s_mem->undo;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        *undo = s_mem->cache;
        xSemaphoreGive(s_lock);
        if (b->time) ss_put_s(undo, tzi, tz);
        const esp_err_t r = settings_store_write(undo, b, dst);
        if (r != ESP_OK) ESP_LOGE(TAG, "SETTINGS rollback of the failed write failed too (%s)", esp_err_to_name(r));
    }
    return c->err;
}

static void op_engine(void *ctx, const ss_values_t *work)
{
    apply_ctx_t *c = ctx;
    cygm_alarm_ext_t ext = work->ext;
    /* As the boot load in core_net.c: the contract cannot show a rate alert yet. */
    ext.rate_enabled = 0;
    xSemaphoreTake(g_engine_lock, portMAX_DELAY);
    ae_set_settings(&g_engine, &work->alarms, &ext);
    c->thr = core_thresholds_from(&g_engine);
    xSemaphoreGive(g_engine_lock);
    c->thr_valid = true;
}

static void op_publish(void *ctx, const ss_values_t *work, const ss_batch_t *b)
{
    apply_ctx_t *c = ctx;
    const int mmol = ss_index(CYGM_SETTING_DISPLAY_UNITS_MMOL), h24 = ss_index(CYGM_SETTING_DISPLAY_CLOCK_24H),
              dmy = ss_index(CYGM_SETTING_DISPLAY_DATE_DMY), cel = ss_index(CYGM_SETTING_DISPLAY_TEMP_C),
              tz = ss_index(CYGM_SETTING_PLACE_TIMEZONE);
    CORE_LOCK();
    if (b->row[mmol]) g_core.mmol = work->i[mmol] != 0;
    if (b->row[h24]) g_core.hour24 = work->i[h24] != 0;
    if (b->row[dmy]) g_core.dmy = work->i[dmy] != 0;
    if (b->row[cel]) g_core.celsius = work->i[cel] != 0;
    /* Only a zone the user set: one op_write copied from g_core may be older than what the core
     * geocoded meanwhile. */
    if (b->row[tz] && !c->tz_filled) snprintf(g_core.tz, sizeof(g_core.tz), "%s", ss_get_s(work, tz));
    if (c->thr_valid) g_core.thresholds = c->thr;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    ss_publish(&s_mem->cache, work, b);
    record_last(c, b, true);
    xSemaphoreGive(s_lock);
    CORE_UNLOCK();   /* bumps the snapshot seq */
}

static void log_batch(const apply_ctx_t *c, const ss_batch_t *b, bool saved, uint32_t seq)
{
    for (size_t k = 0; k < c->n; k++) {
        const int idx = ss_index(c->e[k].id);
        if (idx < 0) continue;
        const bool str = ss_rows[idx].d.type == CYGM_ST_STR;
        if (saved) {
            ESP_LOGI(TAG, "SETTINGS applied %s %s%ld->%ld seq=%lu", ss_rows[idx].d.name, str ? "len " : "",
                     (long)b->old_v[k], (long)b->new_v[k], (unsigned long)seq);
        } else {
            ESP_LOGE(TAG, "SETTINGS not saved %s %s%ld->%ld (%s): kept %ld seq=%lu", ss_rows[idx].d.name,
                     str ? "len " : "", (long)b->old_v[k], (long)b->new_v[k], esp_err_to_name(c->err),
                     (long)b->old_v[k], (unsigned long)seq);
        }
    }
}

void settings_apply_staged(void)
{
    if (!s_ready || !s_staged) return;
    settings_mem_t *m = s_mem;
    /* core_net holds this across its own NVS write; the alarm tick never waits for it, the batch
     * goes on the next pass. */
    if (xSemaphoreTake(s_store_lock, 0) != pdTRUE) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const size_t n = ss_queue_take(&m->queue, m->batch);
    s_staged = false;
    m->work = m->cache;
    xSemaphoreGive(s_lock);
    if (n == 0) {
        xSemaphoreGive(s_store_lock);
        return;
    }

    apply_ctx_t c = {.err = ESP_OK, .e = m->batch, .n = n};
    const ss_apply_ops_t ops = {op_write, op_engine, op_publish, &c};
    const int64_t t0 = esp_timer_get_time();
    const int err = ss_apply(&m->work, m->batch, n, &m->info, &ops);
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    xSemaphoreGive(s_store_lock);
    if (us > s_apply_max_us) s_apply_max_us = us;

    if (err != ESP_OK || !m->info.any) {
        /* Failed, or nothing changed: the cache is as it was; the seq still moves so a screen
         * waiting on this change redraws (and says "Could not save" when saved is false). */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        record_last(&c, &m->info, err == ESP_OK);
        xSemaphoreGive(s_lock);
    }
    if (err != ESP_OK || m->info.any) s_last_err = err;
    log_batch(&c, &m->info, err == ESP_OK, s_seq);
    if (m->info.any) {
        ESP_LOGI(TAG, "SETTINGS batch entries=%u %s apply_us=%lu max_us=%lu", (unsigned)n,
                 err == ESP_OK ? "saved" : "failed", (unsigned long)us, (unsigned long)s_apply_max_us);
    }
    if (err == ESP_OK && m->info.net && g_net_task) xTaskNotify(g_net_task, NET_EVT_SETTINGS, eSetBits);
}

/* ---------------- boot and the core's own writes ---------------- */

void settings_boot_load(void)
{
    if (s_mem != NULL) return;
    s_mem = heap_caps_calloc(1, sizeof(*s_mem), MALLOC_CAP_SPIRAM);
    s_lock = xSemaphoreCreateMutex();
    s_store_lock = xSemaphoreCreateMutex();
    if (s_mem == NULL || s_lock == NULL || s_store_lock == NULL) {
        ESP_LOGE(TAG, "SETTINGS not started: out of memory");
        return;
    }
    const esp_err_t mig = settings_store_migrate();
    if (mig != ESP_OK) s_last_err = mig;
    settings_store_load(&s_mem->cache);
    /* The zone and DST the time set is written with, as load_settings() in core_net.c sets them
     * moments later (after the history mount, which can take seconds): a clock change applied in
     * between must not write an empty zone. */
    time_settings_t ts;
    const bool have_ts = nvs_load_time_settings(&ts) == ESP_OK;
    CORE_LOCK();
    snprintf(g_core.tz, sizeof(g_core.tz), "%s", have_ts ? ts.timezone : "America/New_York");
    g_core.dst = have_ts ? ts.dst_enabled : true;
    xSemaphoreGive(g_core_lock);
    s_ready = true;
    ESP_LOGI(TAG, "SETTINGS loaded %d rows (%u bytes in PSRAM)", SS_ROWS, (unsigned)sizeof(*s_mem));
}

void settings_store_lock(void)
{
    if (s_store_lock) xSemaphoreTake(s_store_lock, portMAX_DELAY);
}

void settings_store_unlock(void)
{
    if (s_store_lock) xSemaphoreGive(s_store_lock);
}

static void note(int idx, const char *s, int32_t v)
{
    if (!s_ready) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s) ss_put_s(&s_mem->cache, idx, s);
    else ss_put_i(&s_mem->cache, idx, v);
    s_seq++;
    xSemaphoreGive(s_lock);
}

void settings_note_time(const char *tz, bool hour24)
{
    if (tz && ss_check_s(ss_index(CYGM_SETTING_PLACE_TIMEZONE), tz, false) == CYGM_SET_OK) {
        note(ss_index(CYGM_SETTING_PLACE_TIMEZONE), tz, 0);
    }
    note(ss_index(CYGM_SETTING_DISPLAY_CLOCK_24H), NULL, hour24 ? 1 : 0);
}

void settings_owned_time(bool *hour24)
{
    int32_t v;
    if (get_i(CYGM_SETTING_DISPLAY_CLOCK_24H, &v, portMAX_DELAY)) *hour24 = v != 0;
}

void settings_owned_weather(bool *celsius, uint8_t *minutes)
{
    int32_t v;
    if (get_i(CYGM_SETTING_DISPLAY_TEMP_C, &v, portMAX_DELAY)) *celsius = v != 0;
    if (get_i(CYGM_SETTING_PLACE_WEATHER_MIN, &v, portMAX_DELAY)) *minutes = (uint8_t)ss_wx_minutes(v);
}

void settings_note_place_name(const char *name)
{
    char buf[SS_STR_CAP];
    snprintf(buf, sizeof(buf), "%s", name ? name : "");
    note(ss_index(CYGM_SETTING_PLACE_NAME), buf, 0);
}

void settings_reload_ro(void)
{
    if (!s_ready) return;
    /* The undo copy is scratch here: only op_write() uses it, and both run under the store lock. */
    xSemaphoreTake(s_store_lock, portMAX_DELAY);
    ss_values_t *fresh = &s_mem->undo;
    settings_store_load_ro(fresh);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool changed = ss_take_readonly(&s_mem->cache, fresh);
    if (changed) s_seq++;
    const uint32_t seq = s_seq;
    xSemaphoreGive(s_lock);
    xSemaphoreGive(s_store_lock);
    ESP_LOGI(TAG, "SETTINGS reloaded the read-only rows: %s seq=%lu", changed ? "changed" : "unchanged",
             (unsigned long)seq);
}

#endif /* !CONFIG_CYGM_MODEL_FAKE */
