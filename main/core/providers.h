/*
 * The one place that dispatches to the three CGM providers. Only the core's network task
 * calls these, always with the network lock held (each provider entry point checks).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cgm_types.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Credentials for a sign-in: Dexcom user/password, LibreLinkUp email/password, Nightscout
 * URL/token. Wiped by the core after use. */
typedef struct {
    char a[128];
    char b[64];
} prov_creds_t;

cgm_provider_t prov_from_name(const char *name);   /* "dexcom", "libre", "nightscout" */
const char *prov_name(cgm_provider_t p);

/* NVS reads, no network. */
bool prov_has_credentials(cgm_provider_t p);
cgm_provider_t prov_load_selected(void);           /* cgm_type, default dexcom */

/* Network lock held for everything below. */
void prov_init_all(void);
bool prov_is_authenticated(cgm_provider_t p);
bool prov_needs_refresh(cgm_provider_t p);
bool prov_uses_tls(cgm_provider_t p);
esp_err_t prov_authenticate_stored(cgm_provider_t p);   /* ESP_ERR_NOT_FOUND: no credentials */
esp_err_t prov_fetch(cgm_provider_t p, cgm_glucose_t *g);
void prov_close(cgm_provider_t p);

/* Sign in to `next` with `creds` in the order of MISTAKES 2026-09-08 (provider_switch.c):
 * nothing is saved and nobody is signed out unless the new sign-in works. */
esp_err_t prov_switch(cgm_provider_t next, const prov_creds_t *creds);

/* An authenticate result that means the stored credentials (or address) were refused, as
 * opposed to an outage. */
bool prov_err_is_rejection(esp_err_t err);

/* The account `p` signs in with (user name, email or server address) from NVS, "" if none. For
 * the masked view only: never log it. */
void prov_account(cgm_provider_t p, char *out, size_t n);

/* Sign out of every source: every client closed, every session and every stored credential
 * cleared (ps_signout_all()). The provider choice (cgm_type) is kept, as the shipped firmware's
 * sign-out did. Lock held. */
void prov_signout(void);

#ifdef __cplusplus
}
#endif
