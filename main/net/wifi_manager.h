#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "esp_err.h"
#include "esp_wifi.h"
#include "nvs_config.h"
#include "ops_rules.h"
#include <stdbool.h>
#include <stddef.h>

// The Wi-Fi station, driven by the core's network task only: one connection attempt at a time,
// no retries of its own outside an attempt (the reconnect ladder lives in core_net.c).

// WiFi connection status
typedef enum {
    WIFI_STATUS_DISCONNECTED,
    WIFI_STATUS_CONNECTING,
    WIFI_STATUS_CONNECTED,
    WIFI_STATUS_FAILED
} wifi_status_t;

// Initialize WiFi manager. tz: the IANA timezone the regulatory domain is derived from.
esp_err_t wifi_manager_init(const char *tz);

// Called from the Wi-Fi event task when a scan finishes or the link drops, so the network task
// does not wait for its next pass. Must only notify.
void wifi_manager_set_waker(void (*fn)(void));

// One attempt: connect with these credentials (the name is probed directly, so a hidden network
// is found too), let the driver reconnect `retries` times after a refusal, and wait up to 20 s
// for an address once associated. Fills *out for ops_wifi_reason(). The SSID is never logged.
// wpa2_only: refuse an access point that offers less than WPA2 under that name (the saved entry's
// CYGM_WIFI_F_WPA2_ONLY; it applies only with a passphrase).
void wifi_manager_attempt(const char *ssid, const char *pass, int retries, bool wpa2_only, ops_attempt_t *out);

// Signal strength of the current access point in dBm, 0 when not connected.
int8_t wifi_manager_rssi(void);

// Get current WiFi status
wifi_status_t wifi_manager_get_status(void);

// Check if WiFi is connected
bool wifi_manager_is_connected(void);

// Disconnect from WiFi
void wifi_manager_disconnect(void);

// Scan without blocking: start, poll done, collect (which frees the driver's list). Hidden
// networks are not listed.
esp_err_t wifi_manager_scan_start(void);
bool wifi_manager_scan_done(void);
int wifi_manager_scan_collect(ops_scan_in_t *out, int max);

// The router hands out a working name server: a public name resolves.
bool wifi_manager_dns_ok(void);

// The saved networks: the schema-v2 wifi_list, or the three legacy slots while that store does
// not exist yet (before the settings track's migration, or after one that failed). Saving falls
// back to the legacy slots the same way, which hold up to three networks with passphrases of up to
// 63 characters: a list they cannot hold is refused (ESP_ERR_NO_MEM, ESP_ERR_INVALID_SIZE) and
// the stored one is left as it was.
esp_err_t wifi_manager_load_list(cygm_wifi_list_t *list);
esp_err_t wifi_manager_save_list(const cygm_wifi_list_t *list);

// Erase the Wi-Fi driver's own configuration namespace (the last SSID and passphrase it was
// given, when it kept them in flash). The driver keeps its configuration in RAM in this build.
esp_err_t wifi_manager_erase_driver_store(void);

// The last network that obtained an address (boot tries it first). "" when none.
void wifi_manager_last_good(char *ssid, size_t n);
esp_err_t wifi_manager_set_last_good(const char *ssid);

// Apply the WiFi regulatory country code derived from the user's timezone.
// Call after esp_wifi_start(), and again whenever the timezone changes.
void wifi_manager_apply_country(const char *tz);

// No disconnect has been observed since the current attempt started.
#define WIFI_MANAGER_REASON_NONE 0

// wifi_err_reason_t from the most recent WIFI_EVENT_STA_DISCONNECTED. Cleared to
// WIFI_MANAGER_REASON_NONE on a new attempt and on IP acquisition, so the UI can
// tell "no reason recorded" from a real failure.
uint8_t wifi_manager_last_disconnect_reason(void);

#endif // WIFI_MANAGER_H
