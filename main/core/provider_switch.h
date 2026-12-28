/*
 * The order of a provider sign-in or switch, as a pure function over the provider operations,
 * so the rule from MISTAKES 2026-09-08 is testable: a switch that fails leaves the device
 * exactly as it was. The core's glucose task calls it with the network lock held.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    int  (*authenticate)(void *ctx, int provider, const void *creds);   /* 0 on success */
    void (*close_client)(void *ctx, int provider);
    int  (*save_credentials)(void *ctx, int provider, const void *creds);
    int  (*save_provider)(void *ctx, int provider);                      /* cgm_type in NVS */
    void (*logout)(void *ctx, int provider);   /* the provider's own sign-out, credentials included */
} ps_ops_t;

/* Sign in to `next` with `creds`. Every provider's client is closed first (reversible: a fetch
 * reopens it). Only after `next` has authenticated are its credentials and the provider choice
 * saved, and only then are the other providers signed out. On failure nothing is saved and
 * nothing is signed out. Returns the authenticate result. */
int ps_switch(const ps_ops_t *ops, int next, const void *creds, int provider_count);

/* Sign out of every provider: each client closed, then each provider's logout (its session and its
 * stored credentials), whether or not it was the active one or signed in. Uses close_client and
 * logout only. */
void ps_signout_all(const ps_ops_t *ops, int provider_count);

#ifdef __cplusplus
}
#endif
