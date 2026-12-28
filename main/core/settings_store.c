/*
 * The NVS side of the settings service (settings_store.h). Namespace "cygm"; the key names are the
 * ones the firmware always used (nvs_config.c, tools/make_nvs_image.py), plus "schema",
 * "wifi_list" and "chart_range" from schema v2.
 */
#include "sdkconfig.h"

#if !CONFIG_CYGM_MODEL_FAKE

#include <stddef.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_config.h"
#include "settings_migrate.h"
#include "settings_store.h"

static const char *TAG = "SET";
static const char *NS = "cygm";

#define KEY_ALARMS   "cgm_alarms"   /* nvs_config.c NVS_ALARMS_KEY */
#define KEY_DST      "dst_enabled"  /* nvs_config.c NVS_DST_KEY, written with the zone and the clock */
#define KEY_SCHEMA   "schema"

_Static_assert(sizeof(cygm_wifi_entry_t) == SM_WIFI_ENTRY, "settings_migrate.h wifi entry size");
_Static_assert(offsetof(cygm_wifi_entry_t, pass) == SM_WIFI_SSID, "settings_migrate.h wifi pass offset");
_Static_assert(offsetof(cygm_wifi_entry_t, flags) == SM_WIFI_SSID + SM_WIFI_PASS, "settings_migrate.h flags offset");
_Static_assert(sizeof(cygm_wifi_list_t) == SM_WIFI_BLOB, "settings_migrate.h wifi_list size");
_Static_assert(CYGM_WIFI_F_AUTO_JOIN == SM_WIFI_AUTO_JOIN && CYGM_WIFI_LIST_MAX == SM_WIFI_MAX, "wifi flags");

static volatile bool s_fail;

void settings_store_fail(bool on) { s_fail = on; }

/* ---------------- migration ---------------- */

/* Legacy passphrases pass through these buffers; nothing may be left behind (security review). */
static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

static void read_v1(nvs_handle_t h, sm_map_t *in)
{
    for (int i = 0; SM_V1_KEYS_U8[i]; i++) {
        uint8_t v;
        if (nvs_get_u8(h, SM_V1_KEYS_U8[i], &v) == ESP_OK) sm_put_u(in, SM_V1_KEYS_U8[i], SM_U8, v);
    }
    for (int i = 0; SM_V1_KEYS_STR[i]; i++) {
        char buf[SM_WIFI_PASS];
        size_t len = sizeof(buf);
        if (nvs_get_str(h, SM_V1_KEYS_STR[i], buf, &len) == ESP_OK && len >= 1) {
            sm_put_bytes(in, SM_V1_KEYS_STR[i], SM_STR, buf, len - 1);
        }
        wipe(buf, sizeof(buf));
    }
    uint8_t blob[64];
    size_t len = sizeof(blob);
    if (nvs_get_blob(h, SM_ALARM_EXT_KEY, blob, &len) == ESP_OK) sm_put_bytes(in, SM_ALARM_EXT_KEY, SM_BLOB, blob, len);
    uint8_t carry;
    if (nvs_get_u8(h, SM_SETUP_CARRY, &carry) == ESP_OK) sm_put_u(in, SM_SETUP_CARRY, SM_U8, carry);
    size_t list_len = 0;   /* only whether it exists */
    if (nvs_get_blob(h, SM_WIFI_LIST_KEY, NULL, &list_len) == ESP_OK) sm_put_bytes(in, SM_WIFI_LIST_KEY, SM_BLOB, "", 0);
}

/* Every write and erase of out, in order, each committed before the next. */
static esp_err_t perform(nvs_handle_t h, const sm_map_t *out)
{
    for (size_t i = 0; i < out->n; i++) {
        const sm_kv_t *kv = &out->kv[i];
        esp_err_t err;
        switch (kv->type) {
        case SM_U8:
            err = nvs_set_u8(h, kv->key, (uint8_t)kv->u);
            break;
        case SM_U16:
            err = nvs_set_u16(h, kv->key, (uint16_t)kv->u);
            break;
        case SM_STR: {
            char buf[SM_WIFI_PASS];
            const size_t n = kv->len < sizeof(buf) - 1 ? kv->len : sizeof(buf) - 1;
            memcpy(buf, sm_bytes(out, kv), n);
            buf[n] = '\0';
            err = nvs_set_str(h, kv->key, buf);
            wipe(buf, sizeof(buf));
            break;
        }
        case SM_BLOB:
            err = nvs_set_blob(h, kv->key, sm_bytes(out, kv), kv->len);
            break;
        default:
            err = nvs_erase_key(h, kv->key);
            if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
            break;
        }
        if (err == ESP_OK) err = nvs_commit(h);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "SETTINGS migration stopped at %s: %s", kv->key, esp_err_to_name(err));
            return err;
        }
    }
    return ESP_OK;
}

esp_err_t settings_store_migrate(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SETTINGS schema check skipped: NVS open failed (%s)", esp_err_to_name(err));
        return err;
    }
    uint16_t schema = 0;
    const bool have = nvs_get_u16(h, KEY_SCHEMA, &schema) == ESP_OK;
    sm_map_t *maps = heap_caps_malloc(2 * sizeof(sm_map_t), MALLOC_CAP_SPIRAM);
    if (maps == NULL) {
        nvs_close(h);
        ESP_LOGE(TAG, "SETTINGS schema check skipped: out of memory");
        return ESP_ERR_NO_MEM;
    }
    sm_map_t *in = &maps[0], *out = &maps[1];
    sm_init(in);
    read_v1(h, in);

    if (have && schema >= 2) {
        if (schema > 2) ESP_LOGW(TAG, "SETTINGS store schema %u is newer than this firmware's 2", (unsigned)schema);
        if (sm_finish_v2(in, out)) {
            err = perform(h, out);
            ESP_LOGW(TAG, "SETTINGS schema 2: finished an interrupted migration (%u steps): %s",
                     (unsigned)out->n, esp_err_to_name(err));
        }
    } else {
        sm_report_t rep;
        if (!sm_migrate_v1_v2(in, out, &rep)) {
            err = ESP_ERR_NO_MEM;
            ESP_LOGE(TAG, "SETTINGS migration 1->2 not attempted (no room); the v1 settings are kept");
        } else {
            err = perform(h, out);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "SETTINGS migrated schema 1->2: %d networks (%d unusable)%s, setup_step %d->%d%s",
                         rep.copied, rep.skipped, rep.kept_list ? ", the stored wifi_list kept" : "",
                         rep.setup_from, rep.setup_to,
                         rep.gap_night_set ? ", gap alarm audible at night after 30 min" : "");
            } else {
                ESP_LOGE(TAG, "SETTINGS migration 1->2 failed (%s); the v1 settings are kept", esp_err_to_name(err));
            }
        }
    }
    wipe(maps, 2 * sizeof(sm_map_t));
    heap_caps_free(maps);
    nvs_close(h);
    return err;
}

/* ---------------- load ---------------- */

/* The rows stored under a key of their own (all of them, or the read-only ones only). */
static void load_keys(ss_values_t *v, bool readonly_only)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        for (int i = 0; i < SS_ROWS; i++) {
            const ss_row_t *r = &ss_rows[i];
            if (readonly_only && !(r->d.flags & CYGM_SF_READONLY)) continue;
            if (r->store == SS_U8 || r->store == SS_WX_MIN) {
                uint8_t x;
                if (nvs_get_u8(h, r->key, &x) != ESP_OK) continue;
                int32_t val = x;
                if (r->store == SS_WX_MIN) val = ss_wx_index(x);
                else if (r->d.type == CYGM_ST_BOOL) val = x != 0;
                else if (r->d.type == CYGM_ST_ENUM && x > r->d.max) val = r->d.def;   /* as the old readers did */
                ss_put_i(v, i, val);
            } else if (r->store == SS_STR) {
                char buf[SS_STR_CAP];
                size_t len = sizeof(buf);
                if (nvs_get_str(h, r->key, buf, &len) == ESP_OK) ss_put_s(v, i, buf);
            }
        }
        nvs_close(h);
    }
}

void settings_store_load_ro(ss_values_t *v)
{
    ss_defaults(v);
    load_keys(v, true);
}

void settings_store_load(ss_values_t *v)
{
    ss_defaults(v);
    nvs_load_alarm_settings(&v->alarms);
    nvs_load_alarm_ext(&v->ext);
    if (cygm_alarm_ext_adopt_predict(&v->ext, &v->alarms)) {
        ESP_LOGI(TAG, "SETTINGS Predicted low takes Low's sound as its own (tone %u, %u%%%s)",
                 (unsigned)v->ext.predict_tone, (unsigned)v->ext.predict_volume, v->ext.predict_muted ? ", muted" : "");
        nvs_save_alarm_ext(&v->ext);
    }
    ss_decode(v);
    load_keys(v, false);

    /* The firmware reads the zone, dst_enabled and format_24hr together or not at all. */
    time_settings_t ts;
    if (nvs_load_time_settings(&ts) == ESP_OK) {
        ss_put_s(v, ss_index(CYGM_SETTING_PLACE_TIMEZONE), ts.timezone);
        ss_put_i(v, ss_index(CYGM_SETTING_DISPLAY_CLOCK_24H), ts.format_24hr ? 1 : 0);
    }
}

/* ---------------- write ---------------- */

esp_err_t settings_store_write(const ss_values_t *w, const ss_batch_t *b, bool dst)
{
    if (s_fail) {
        ESP_LOGW(TAG, "SETTINGS write refused by the bench hook (settings failnvs on)");
        return ESP_FAIL;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    for (int i = 0; i < SS_ROWS && err == ESP_OK; i++) {
        if (!b->row[i]) continue;
        const ss_row_t *r = &ss_rows[i];
        if (r->store == SS_U8) err = nvs_set_u8(h, r->key, (uint8_t)w->i[i]);
        else if (r->store == SS_WX_MIN) err = nvs_set_u8(h, r->key, (uint8_t)ss_wx_minutes(w->i[i]));
        else if (r->store == SS_STR) err = nvs_set_str(h, r->key, ss_get_s(w, i));
    }
    if (err == ESP_OK && b->time) {
        const int tz = ss_index(CYGM_SETTING_PLACE_TIMEZONE), h24 = ss_index(CYGM_SETTING_DISPLAY_CLOCK_24H);
        err = nvs_set_str(h, ss_rows[tz].key, ss_get_s(w, tz));
        if (err == ESP_OK) err = nvs_set_u8(h, KEY_DST, dst ? 1 : 0);
        if (err == ESP_OK) err = nvs_set_u8(h, ss_rows[h24].key, w->i[h24] ? 1 : 0);
    }
    if (err == ESP_OK && b->alarms) err = nvs_set_blob(h, KEY_ALARMS, &w->alarms, sizeof(w->alarms));
    if (err == ESP_OK && b->ext) {
        cygm_alarm_ext_t x = w->ext;
        x.version = CYGM_ALARM_EXT_VERSION;
        x.size = (uint16_t)sizeof(x);
        err = nvs_set_blob(h, CYGM_ALARM_EXT_NVS_KEY, &x, sizeof(x));
    }
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

#endif /* !CONFIG_CYGM_MODEL_FAKE */
