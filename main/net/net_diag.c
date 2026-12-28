/* Transport record of the last failed provider request: see net_diag.h. */
#include "net_diag.h"

#include "esp_log.h"

static const char *TAG = "NET_DIAG";

static volatile ops_net_class_t s_last = OPS_NET_NONE;

void net_diag_clear(void) { s_last = OPS_NET_NONE; }

void net_diag_note(esp_http_client_handle_t client, esp_err_t err)
{
    if (!ops_err_is_transport(err)) return;   // the server answered; its status says the rest
    int tls_code = 0, flags = 0;
    esp_err_t tls_last = ESP_OK;
    if (client != NULL) tls_last = esp_http_client_get_and_clear_last_tls_error(client, &tls_code, &flags);
    s_last = ops_net_class(err, tls_last, flags);
    static const char *const cls[] = {"none", "connect", "tls", "timeout"};
    ESP_LOGW(TAG, "Request failed: %s; TLS layer %s (-0x%04x), certificate flags 0x%x: %s", esp_err_to_name(err),
             esp_err_to_name(tls_last), (unsigned)(tls_code < 0 ? -tls_code : tls_code), (unsigned)flags,
             cls[s_last]);
}

ops_net_class_t net_diag_last(void) { return s_last; }
