/*
 * NVS schema migrations as pure map-in, map-out functions (settings_migrate.h).
 */
#include "settings_migrate.h"

#include <stdio.h>
#include <string.h>

#include "alarm_types.h"

const char *const SM_V1_KEYS_U8[] = {"wifi_count", "setup_step", "chart_range", NULL};
const char *const SM_V1_KEYS_STR[] = {"wifi_0_ssid", "wifi_0_pass", "wifi_1_ssid", "wifi_1_pass",
                                      "wifi_2_ssid", "wifi_2_pass", NULL};

void sm_init(sm_map_t *m)
{
    memset(m, 0, sizeof(*m));
}

static sm_kv_t *slot(sm_map_t *m, const char *key, uint8_t type)
{
    if (m->n >= SM_MAX_KV || strlen(key) >= SM_KEY_LEN) return NULL;
    sm_kv_t *kv = &m->kv[m->n++];
    memset(kv, 0, sizeof(*kv));
    memcpy(kv->key, key, strlen(key));
    kv->type = type;
    return kv;
}

bool sm_put_u(sm_map_t *m, const char *key, uint8_t type, uint32_t v)
{
    sm_kv_t *kv = slot(m, key, type);
    if (kv) kv->u = v;
    return kv != NULL;
}

bool sm_put_bytes(sm_map_t *m, const char *key, uint8_t type, const void *p, size_t len)
{
    if (len > SM_ARENA - m->used) return false;
    sm_kv_t *kv = slot(m, key, type);
    if (kv == NULL) return false;
    kv->off = (uint16_t)m->used;
    kv->len = (uint16_t)len;
    memcpy(&m->arena[m->used], p, len);
    m->used += len;
    return true;
}

bool sm_put_erase(sm_map_t *m, const char *key)
{
    return slot(m, key, SM_ERASE) != NULL;
}

const sm_kv_t *sm_find(const sm_map_t *m, const char *key, uint8_t type)
{
    for (size_t i = 0; i < m->n; i++) {
        if (strcmp(m->kv[i].key, key) == 0) return m->kv[i].type == type ? &m->kv[i] : NULL;
    }
    return NULL;
}

const uint8_t *sm_bytes(const sm_map_t *m, const sm_kv_t *kv)
{
    return &m->arena[kv->off];
}

uint8_t sm_setup_step_v2(uint8_t old_step)
{
    switch (old_step) {
    case 0:   return 0;     /* never started */
    case 1:   return 3;     /* Wi-Fi */
    case 2:   return 4;     /* location */
    case 3:   return 6;     /* CGM */
    case 255: return 255;   /* finished or skipped */
    default:  return 0;     /* v1 never wrote it: start the walkthrough again */
    }
}

/* One legacy slot as the old reader saw it: both keys present, the SSID 1-32 bytes. */
static bool legacy_net(const sm_map_t *in, int i, const sm_kv_t **ssid, const sm_kv_t **pass)
{
    char k[SM_KEY_LEN];
    snprintf(k, sizeof(k), "wifi_%d_ssid", i);
    *ssid = sm_find(in, k, SM_STR);
    snprintf(k, sizeof(k), "wifi_%d_pass", i);
    *pass = sm_find(in, k, SM_STR);
    return *ssid && *pass && (*ssid)->len >= 1 && (*ssid)->len <= SM_WIFI_SSID - 1 &&
           (*pass)->len <= SM_WIFI_PASS - 1;
}

bool sm_migrate_v1_v2(const sm_map_t *in, sm_map_t *out, sm_report_t *rep)
{
    sm_init(out);
    memset(rep, 0, sizeof(*rep));
    rep->setup_from = rep->setup_to = -1;

    uint8_t blob[SM_WIFI_BLOB];
    memset(blob, 0, sizeof(blob));
    const sm_kv_t *count = sm_find(in, "wifi_count", SM_U8);
    const int n = count ? (int)count->u : 0;
    for (int i = 0; i < n && i < SM_LEGACY_WIFI; i++) {
        const sm_kv_t *ssid, *pass;
        if (!legacy_net(in, i, &ssid, &pass)) {
            rep->skipped++;
            continue;
        }
        const uint8_t *name = sm_bytes(in, ssid);
        bool dup = false;
        for (int k = 0; k < rep->copied; k++) {
            const uint8_t *e = &blob[k * SM_WIFI_ENTRY];
            if (strlen((const char *)e) == ssid->len && memcmp(e, name, ssid->len) == 0) dup = true;
        }
        if (dup) {
            rep->skipped++;
            continue;
        }
        uint8_t *e = &blob[rep->copied * SM_WIFI_ENTRY];
        memcpy(e, name, ssid->len);
        memcpy(e + SM_WIFI_SSID, sm_bytes(in, pass), pass->len);
        e[SM_WIFI_SSID + SM_WIFI_PASS] = SM_WIFI_AUTO_JOIN;
        e[SM_WIFI_SSID + SM_WIFI_PASS + 1] = (uint8_t)rep->copied;
        rep->copied++;
    }
    /* A blob already there is an interrupted run's copy of these networks, or networks saved
     * through it since: once present it is the truth, never rebuilt from the old keys. */
    rep->kept_list = sm_find(in, SM_WIFI_LIST_KEY, SM_BLOB) != NULL;
    bool ok = rep->kept_list || sm_put_bytes(out, SM_WIFI_LIST_KEY, SM_BLOB, blob, sizeof(blob));

    const size_t gap_at = offsetof(cygm_alarm_ext_t, gap_night_audible_min);
    const sm_kv_t *ext = sm_find(in, SM_ALARM_EXT_KEY, SM_BLOB);
    if (ext && ext->len > gap_at && ext->len <= 64 && sm_bytes(in, ext)[gap_at] == 0) {
        uint8_t b[64];
        memcpy(b, sm_bytes(in, ext), ext->len);
        b[gap_at] = SM_GAP_NIGHT_DEFAULT;
        ok = ok && sm_put_bytes(out, SM_ALARM_EXT_KEY, SM_BLOB, b, ext->len);
        rep->gap_night_set = true;
    }

    if (sm_find(in, "chart_range", SM_U8) == NULL) ok = ok && sm_put_u(out, "chart_range", SM_U8, 0);

    /* setup_step cannot change in the same write as schema, and remapping it twice is wrong, so the
     * new value rides in SM_SETUP_CARRY across the schema write; sm_finish_v2() completes a cut. */
    const sm_kv_t *step = sm_find(in, "setup_step", SM_U8);
    bool remap = false;
    if (step) {
        rep->setup_from = (int)step->u;
        rep->setup_to = sm_setup_step_v2((uint8_t)step->u);
        remap = rep->setup_to != rep->setup_from;
    }
    if (remap) ok = ok && sm_put_u(out, SM_SETUP_CARRY, SM_U8, (uint32_t)rep->setup_to);
    ok = ok && sm_put_u(out, "schema", SM_U16, 2);
    if (remap) {
        ok = ok && sm_put_u(out, "setup_step", SM_U8, (uint32_t)rep->setup_to);
        ok = ok && sm_put_erase(out, SM_SETUP_CARRY);
    }

    ok = ok && sm_put_erase(out, "wifi_count");
    for (int i = 0; SM_V1_KEYS_STR[i]; i++) ok = ok && sm_put_erase(out, SM_V1_KEYS_STR[i]);

    if (!ok) sm_init(out);
    return ok;
}

static bool present(const sm_map_t *m, const char *key)
{
    for (size_t i = 0; i < m->n; i++) {
        if (strcmp(m->kv[i].key, key) == 0) return true;
    }
    return false;
}

bool sm_finish_v2(const sm_map_t *in, sm_map_t *out)
{
    sm_init(out);
    const sm_kv_t *carry = sm_find(in, SM_SETUP_CARRY, SM_U8);
    if (carry) {
        sm_put_u(out, "setup_step", SM_U8, carry->u);
        sm_put_erase(out, SM_SETUP_CARRY);
    }
    /* Without the blob the old keys are the only copy of the networks (the old-API calls fall
     * back to them), so they stay. */
    if (sm_find(in, SM_WIFI_LIST_KEY, SM_BLOB) == NULL) return out->n > 0;
    if (present(in, "wifi_count")) sm_put_erase(out, "wifi_count");
    for (int i = 0; SM_V1_KEYS_STR[i]; i++) {
        if (present(in, SM_V1_KEYS_STR[i])) sm_put_erase(out, SM_V1_KEYS_STR[i]);
    }
    return out->n > 0;
}
