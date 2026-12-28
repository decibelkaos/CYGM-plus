/*
 * The transport record of the last provider request that never got an answer, so a sign-in or
 * a fetch can say "the certificate was refused" instead of "could not reach the service". Only
 * core_net calls the providers, one at a time under the network lock, so one record is enough:
 * core_net clears it before a provider call and reads it after.
 */
#pragma once

#include "esp_err.h"
#include "esp_http_client.h"
#include "ops_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

void net_diag_clear(void);

/* A provider's transport-error branch calls this before the client is closed or cleaned up
 * (the TLS record lives in the client). Logs one line: error names and verify flags only. */
void net_diag_note(esp_http_client_handle_t client, esp_err_t err);

ops_net_class_t net_diag_last(void);

#ifdef __cplusplus
}
#endif
