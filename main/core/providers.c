/* Provider dispatch, from the shipped firmware's cgm_* helpers in main.c and the login tasks in
 * ui/cgm_screens.c. */
#include "providers.h"

#include <stdio.h>
#include <string.h>

#include "dexcom_api.h"
#include "esp_log.h"
#include "libre_api.h"
#include "net_lock.h"
#include "nightscout_api.h"
#include "nvs_config.h"
#include "ops_rules.h"
#include "provider_switch.h"

static const char *TAG = "PROVIDER";

static const char *const k_names[CGM_PROVIDER_COUNT] = {"dexcom", "libre", "nightscout"};

cgm_provider_t prov_from_name(const char *name)
{
    for (int i = 0; i < CGM_PROVIDER_COUNT; i++) {
        if (name != NULL && strcmp(name, k_names[i]) == 0) return (cgm_provider_t)i;
    }
    return CGM_PROVIDER_DEXCOM;
}

const char *prov_name(cgm_provider_t p)
{
    return (p >= 0 && p < CGM_PROVIDER_COUNT) ? k_names[p] : "?";
}

cgm_provider_t prov_load_selected(void)
{
    char type[MAX_CGM_TYPE_LEN] = "dexcom";
    nvs_load_cgm_type(type, sizeof(type));
    return prov_from_name(type);
}

bool prov_has_credentials(cgm_provider_t p)
{
    switch (p) {
    case CGM_PROVIDER_LIBRE:      return nvs_has_libre_credentials();
    case CGM_PROVIDER_NIGHTSCOUT: return nvs_has_nightscout_credentials();
    default:                      return nvs_has_dexcom_credentials();
    }
}

void prov_init_all(void)
{
    NET_LOCK_ASSERT();
    dexcom_api_init();
}

bool prov_is_authenticated(cgm_provider_t p)
{
    if (p == CGM_PROVIDER_NIGHTSCOUT) return nightscout_is_authenticated();
    if (p == CGM_PROVIDER_LIBRE) return libre_is_authenticated();
    return dexcom_is_authenticated();
}

bool prov_needs_refresh(cgm_provider_t p)
{
    if (p == CGM_PROVIDER_NIGHTSCOUT) return nightscout_session_needs_refresh();
    if (p == CGM_PROVIDER_LIBRE) return libre_session_needs_refresh();
    return dexcom_session_needs_refresh();
}

bool prov_uses_tls(cgm_provider_t p)
{
    if (p == CGM_PROVIDER_NIGHTSCOUT) return nightscout_uses_https();
    return true;   // Dexcom and LibreLinkUp are HTTPS only
}

static esp_err_t authenticate_with(cgm_provider_t p, const prov_creds_t *c)
{
    if (p == CGM_PROVIDER_NIGHTSCOUT) return nightscout_authenticate(c->a, c->b);
    if (p == CGM_PROVIDER_LIBRE) return libre_authenticate(c->a, c->b);
    return dexcom_authenticate(c->a, c->b);
}

esp_err_t prov_authenticate_stored(cgm_provider_t p)
{
    NET_LOCK_ASSERT();
    prov_creds_t cred;
    memset(&cred, 0, sizeof(cred));
    esp_err_t err;
    if (p == CGM_PROVIDER_NIGHTSCOUT) err = nvs_get_nightscout_credentials(cred.a, sizeof(cred.a), cred.b, sizeof(cred.b));
    else if (p == CGM_PROVIDER_LIBRE) err = nvs_get_libre_credentials(cred.a, sizeof(cred.a), cred.b, sizeof(cred.b));
    else err = nvs_get_dexcom_credentials(cred.a, sizeof(cred.a), cred.b, sizeof(cred.b));
    if (err == ESP_OK) {
        err = authenticate_with(p, &cred);
    } else {
        err = ESP_ERR_NOT_FOUND;
    }
    ops_wipe(&cred, sizeof(cred));
    return err;
}

esp_err_t prov_fetch(cgm_provider_t p, cgm_glucose_t *g)
{
    if (p == CGM_PROVIDER_NIGHTSCOUT) return nightscout_fetch_glucose(g);
    if (p == CGM_PROVIDER_LIBRE) return libre_fetch_glucose(g);
    return dexcom_fetch_glucose(g);
}

void prov_close(cgm_provider_t p)
{
    if (p == CGM_PROVIDER_NIGHTSCOUT) nightscout_close_client();
    else if (p == CGM_PROVIDER_LIBRE) libre_close_client();
    else dexcom_close_client();
}

bool prov_err_is_rejection(esp_err_t err) { return ops_err_is_rejection((int)err); }

void prov_account(cgm_provider_t p, char *out, size_t n)
{
    if (out == NULL || n == 0) return;
    out[0] = '\0';
    prov_creds_t cred;
    memset(&cred, 0, sizeof(cred));
    esp_err_t err;
    if (p == CGM_PROVIDER_NIGHTSCOUT) err = nvs_get_nightscout_credentials(cred.a, sizeof(cred.a), cred.b, sizeof(cred.b));
    else if (p == CGM_PROVIDER_LIBRE) err = nvs_get_libre_credentials(cred.a, sizeof(cred.a), cred.b, sizeof(cred.b));
    else err = nvs_get_dexcom_credentials(cred.a, sizeof(cred.a), cred.b, sizeof(cred.b));
    if (err == ESP_OK) snprintf(out, n, "%s", cred.a);
    ops_wipe(&cred, sizeof(cred));
}

/* ---- provider_switch.c operations ---- */

static int op_authenticate(void *ctx, int p, const void *creds)
{
    (void)ctx;
    return (int)authenticate_with((cgm_provider_t)p, (const prov_creds_t *)creds);
}

static void op_close(void *ctx, int p) { (void)ctx; prov_close((cgm_provider_t)p); }

static int op_save_credentials(void *ctx, int p, const void *creds)
{
    (void)ctx;
    const prov_creds_t *c = creds;
    if (p == CGM_PROVIDER_NIGHTSCOUT) return nvs_set_nightscout_credentials(c->a, c->b);
    if (p == CGM_PROVIDER_LIBRE) return nvs_set_libre_credentials(c->a, c->b);
    return nvs_set_dexcom_credentials(c->a, c->b);
}

static int op_save_provider(void *ctx, int p) { (void)ctx; return nvs_save_cgm_type(prov_name((cgm_provider_t)p)); }

// A provider's session and its stored credentials, whether or not it is signed in right now: a
// source the device has left must not keep a password or token in NVS. The Libre and Nightscout
// logouts clear only their session (and Nightscout's only RAM), so their credential keys are
// cleared here; dexcom_logout() clears its own.
static void op_logout(void *ctx, int p)
{
    (void)ctx;
    if (p == CGM_PROVIDER_NIGHTSCOUT) {
        nightscout_logout();
        nvs_clear_nightscout_credentials();
    } else if (p == CGM_PROVIDER_LIBRE) {
        libre_logout();
        nvs_clear_libre_credentials();
    } else {
        dexcom_logout();
    }
}

void prov_signout(void)
{
    NET_LOCK_ASSERT();
    static const ps_ops_t ops = {NULL, NULL, op_close, NULL, NULL, op_logout};
    ps_signout_all(&ops, CGM_PROVIDER_COUNT);
    ESP_LOGI(TAG, "Signed out of every source");
}

esp_err_t prov_switch(cgm_provider_t next, const prov_creds_t *creds)
{
    NET_LOCK_ASSERT();
    static const ps_ops_t ops = {NULL, op_authenticate, op_close, op_save_credentials,
                                 op_save_provider, op_logout};
    ESP_LOGI(TAG, "Signing in to %s", prov_name(next));
    int rc = ps_switch(&ops, (int)next, creds, CGM_PROVIDER_COUNT);
    if (rc != 0) {
        ESP_LOGW(TAG, "Sign-in to %s failed (%s); the previous provider is untouched", prov_name(next),
                 esp_err_to_name((esp_err_t)rc));
    }
    return (esp_err_t)rc;
}
