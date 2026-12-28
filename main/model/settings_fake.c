/*
 * The settings service for the synthetic model (CONFIG_CYGM_MODEL_FAKE=y): the same rows and the
 * same validation as the real core (settings_schema.c), a cache in RAM that a set changes at
 * once, the seq and the last change. No NVS: every value is back at its default after a restart.
 */
#include "sdkconfig.h"

#if CONFIG_CYGM_MODEL_FAKE

#include <stdio.h>
#include <string.h>

#include "cygm_settings.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "settings_schema.h"

static const char *TAG = "SET";

typedef struct {
    ss_values_t           v;
    cygm_setting_change_t last;
    bool                  have_last;
} fake_mem_t;

static fake_mem_t *s_mem;   /* PSRAM */
static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t s_seq;

static bool ready(void)
{
    if (s_lock) return true;
    fake_mem_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM);
    SemaphoreHandle_t l = xSemaphoreCreateMutex();
    if (m == NULL || l == NULL) {
        heap_caps_free(m);
        if (l) vSemaphoreDelete(l);
        return false;
    }
    ss_defaults(&m->v);
    bool mine = false;
    taskENTER_CRITICAL(&s_init_mux);
    if (s_lock == NULL) {
        s_mem = m;
        s_lock = l;
        mine = true;
    }
    taskEXIT_CRITICAL(&s_init_mux);
    if (!mine) {
        heap_caps_free(m);
        vSemaphoreDelete(l);
    }
    return true;
}

bool settings_ready(void) { return ready(); }

bool settings_fail_writes(bool on)
{
    (void)on;
    return false;
}

uint32_t settings_apply_max_us(void) { return 0; }

const cygm_setting_desc_t *cygm_setting_desc(cygm_setting_id_t id)
{
    const int idx = ss_index(id);
    return idx < 0 ? NULL : &ss_rows[idx].d;
}

uint32_t cygm_settings_seq(void) { return __atomic_load_n(&s_seq, __ATOMIC_ACQUIRE); }

bool cygm_setting_get_i(cygm_setting_id_t id, int32_t *out)
{
    const int idx = ss_index(id);
    if (idx < 0 || out == NULL || ss_rows[idx].d.type == CYGM_ST_STR || !ready()) return false;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(2)) != pdTRUE) return false;
    *out = s_mem->v.i[idx];
    xSemaphoreGive(s_lock);
    return true;
}

bool cygm_setting_get_s(cygm_setting_id_t id, char *out, size_t n)
{
    const int idx = ss_index(id);
    if (idx < 0 || out == NULL || n == 0 || ss_rows[idx].d.type != CYGM_ST_STR || !ready()) return false;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(2)) != pdTRUE) return false;
    const char *s = ss_get_s(&s_mem->v, idx);
    const bool fits = strlen(s) < n;
    if (fits) memcpy(out, s, strlen(s) + 1);
    xSemaphoreGive(s_lock);
    if (!fits) out[0] = '\0';
    return fits;
}

/* Lock held. Applies one entry and records it; returns the new seq. */
static uint32_t apply(const ss_stage_t *e, int32_t *old_v, int32_t *new_v)
{
    const int idx = ss_index(e->id);
    if (ss_rows[idx].d.type == CYGM_ST_STR) {
        *old_v = (int32_t)strlen(ss_get_s(&s_mem->v, idx));
        *new_v = (int32_t)strlen(e->s);
        ss_put_s(&s_mem->v, idx, e->s);
    } else {
        *old_v = s_mem->v.i[idx];
        *new_v = e->v;
        ss_put_i(&s_mem->v, idx, e->v);
    }
    const uint32_t seq = __atomic_add_fetch(&s_seq, 1, __ATOMIC_ACQ_REL);
    s_mem->last = (cygm_setting_change_t){e->id, *old_v, *new_v, e->origin, seq, true};
    s_mem->have_last = true;
    return seq;
}

static cygm_set_err_t set_one(const ss_stage_t *e)
{
    if (!ready() || xSemaphoreTake(s_lock, pdMS_TO_TICKS(2)) != pdTRUE) return CYGM_SET_BUSY;
    int32_t o, n;
    const uint32_t seq = apply(e, &o, &n);
    xSemaphoreGive(s_lock);
    const cygm_setting_desc_t *d = cygm_setting_desc(e->id);
    ESP_LOGI(TAG, "SETTINGS applied %s %s%ld->%ld seq=%lu", d->name, d->type == CYGM_ST_STR ? "len " : "", (long)o,
             (long)n, (unsigned long)seq);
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
    return set_one(&e);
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
    return set_one(&e);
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
    if (!ready() || xSemaphoreTake(s_lock, pdMS_TO_TICKS(2)) != pdTRUE) return CYGM_SET_BUSY;
    /* One seq bump for the whole group: apply the rows, then move the counter once. */
    int32_t old_v[SS_STAGE_MAX];
    for (size_t k = 0; k < n; k++) {
        const int idx = ss_index(ids[k]);
        old_v[k] = s_mem->v.i[idx];
        ss_put_i(&s_mem->v, idx, vals[k]);
    }
    const uint32_t seq = __atomic_add_fetch(&s_seq, 1, __ATOMIC_ACQ_REL);
    s_mem->last = (cygm_setting_change_t){ids[n - 1], old_v[n - 1], vals[n - 1], SS_ORIGIN_SCREEN, seq, true};
    s_mem->have_last = true;
    xSemaphoreGive(s_lock);
    for (size_t k = 0; k < n; k++) {
        ESP_LOGI(TAG, "SETTINGS applied %s %ld->%ld seq=%lu", cygm_setting_desc(ids[k])->name, (long)old_v[k],
                 (long)vals[k], (unsigned long)seq);
    }
    return CYGM_SET_OK;
}

void cygm_settings_restore_defaults(uint32_t group_mask)
{
    (void)group_mask;   /* W2 (SET-3) */
}

bool cygm_setting_last_change(cygm_setting_change_t *out)
{
    if (out == NULL || !ready() || xSemaphoreTake(s_lock, pdMS_TO_TICKS(2)) != pdTRUE) return false;
    const bool have = s_mem->have_last;
    if (have) *out = s_mem->last;
    xSemaphoreGive(s_lock);
    return have;
}

size_t cygm_settings_export(char *buf, size_t n)
{
    if (!ready()) {
        if (buf && n) buf[0] = '\0';
        return 0;
    }
    ss_values_t *v = heap_caps_malloc(sizeof(*v), MALLOC_CAP_SPIRAM);
    if (v == NULL || xSemaphoreTake(s_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        heap_caps_free(v);
        if (buf && n) buf[0] = '\0';
        return 0;
    }
    *v = s_mem->v;
    xSemaphoreGive(s_lock);
    const size_t len = ss_export(v, buf, n);
    heap_caps_free(v);
    return len;
}

#endif /* CONFIG_CYGM_MODEL_FAKE */
