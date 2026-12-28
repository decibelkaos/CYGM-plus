#include "wifi_manager.h"
#include "nvs_config.h"
#include "tz_rules.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "lwip/netdb.h"
#include "nvs.h"
#include <stddef.h>
#include <string.h>

static const char *TAG = "WIFI_MGR";

// The pure list rules work on a mirror of the stored blob; the two must be the same bytes.
_Static_assert(sizeof(ops_wlist_t) == sizeof(cygm_wifi_list_t), "wifi_list mirror size");
_Static_assert(offsetof(ops_wnet_t, pass) == offsetof(cygm_wifi_entry_t, pass), "wifi_list pass offset");
_Static_assert(offsetof(ops_wnet_t, flags) == offsetof(cygm_wifi_entry_t, flags), "wifi_list flags offset");
_Static_assert(offsetof(ops_wnet_t, priority) == offsetof(cygm_wifi_entry_t, priority), "wifi_list priority offset");
_Static_assert(OPS_WIFI_F_AUTO_JOIN == CYGM_WIFI_F_AUTO_JOIN && OPS_WIFI_F_WPA2_ONLY == CYGM_WIFI_F_WPA2_ONLY,
               "wifi_list flags");
_Static_assert(OPS_WR_AUTH_FAIL == WIFI_REASON_AUTH_FAIL && OPS_WR_NO_AP_FOUND == WIFI_REASON_NO_AP_FOUND &&
               OPS_WR_4WAY_HANDSHAKE_TIMEOUT == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT &&
               OPS_WR_HANDSHAKE_TIMEOUT == WIFI_REASON_HANDSHAKE_TIMEOUT &&
               OPS_WR_NO_AP_COMPATIBLE == WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY &&
               OPS_WR_NO_AP_AUTHMODE == WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD,
               "wifi_err_reason_t values");

// Event group bits
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
#define WIFI_ASSOC_BIT     BIT2

#define ASSOC_WAIT_PER_TRY_MS 15000   // finding the network and the handshake, per driver try
#define IP_WAIT_MS            20000   // associated, waiting for an address

static EventGroupHandle_t wifi_event_group;
// Written from the Wi-Fi event task, read from the core's tasks.
static volatile wifi_status_t current_status = WIFI_STATUS_DISCONNECTED;
static volatile int retry_count = 0;
static volatile int max_retry = 0;   // reconnects the event handler may make; 0 outside an attempt
static volatile bool scan_done = false;
static void (*waker)(void);

// Written from the WiFi event task, read from UI tasks — a byte-wide status
// snapshot, so volatile is sufficient (no lock needed).
static volatile uint8_t last_disconnect_reason = WIFI_MANAGER_REASON_NONE;

void wifi_manager_set_waker(void (*fn)(void)) { waker = fn; }

#define DRIVER_NVS_NAMESPACE "nvs.net80211"

esp_err_t wifi_manager_erase_driver_store(void) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(DRIVER_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;   // nothing was ever stored
    if (err != ESP_OK) return err;
    nvs_close(h);
    err = nvs_open(DRIVER_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGW(TAG, "Driver configuration store not erased: %s", esp_err_to_name(err));
    return err;
}

static void wake(void)
{
    void (*fn)(void) = waker;
    if (fn) fn();
}

// WiFi event handler
static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                                int32_t event_id, void* event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "WiFi started (ready for connection)");
        current_status = WIFI_STATUS_DISCONNECTED;
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        xEventGroupSetBits(wifi_event_group, WIFI_ASSOC_BIT);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        // Keep the reason so the UI can say WHY (wrong password vs no such
        // network) instead of a generic failure.
        const wifi_event_sta_disconnected_t *disc =
            (const wifi_event_sta_disconnected_t *)event_data;
        if (disc != NULL) {
            last_disconnect_reason = disc->reason;
            ESP_LOGI(TAG, "WiFi disconnected, reason=%d", disc->reason);
        }

        if (retry_count < max_retry) {
            esp_wifi_connect();
            retry_count++;
            ESP_LOGI(TAG, "Retrying WiFi connection (%d/%d)", retry_count, max_retry);
            current_status = WIFI_STATUS_CONNECTING;
        } else {
            xEventGroupSetBits(wifi_event_group, WIFI_FAIL_BIT);
            bool was_up = current_status == WIFI_STATUS_CONNECTED;
            current_status = WIFI_STATUS_FAILED;
            if (was_up) wake();   // a drop: the reconnect ladder starts at once
        }
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_SCAN_DONE) {
        scan_done = true;
        wake();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "Connected! IP: " IPSTR, IP2STR(&event->ip_info.ip));
        retry_count = 0;
        last_disconnect_reason = WIFI_MANAGER_REASON_NONE;
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
        current_status = WIFI_STATUS_CONNECTED;
    }
}

// Derive a WiFi regulatory country code from the user's timezone and apply it.
// Without this the ESP32 uses a default channel set that can violate local
// regulations (FCC 1-11 / CE 1-13 / TELEC 1-14). Geocoding only gives a country
// name, not an ISO code, so the IANA timezone prefix stands in as a proxy;
// unknown regions fall back to "01", ESP-IDF's worldwide-safe domain. Must run
// after esp_wifi_start(), and again whenever the timezone changes.
void wifi_manager_apply_country(const char *tz) {
    const char *cc = tz_wifi_country(tz);
    esp_err_t ret = esp_wifi_set_country_code(cc, true);  // ieee80211d on: honor AP's country
    if (ret == ESP_OK) {
        // The timezone is kept: it is the input this derivation is most often wrong about,
        // and a zone name is a region spanning many cities, not a place.
        ESP_LOGI(TAG, "WiFi regulatory domain set to '%s' (from TZ %s)", cc, tz ? tz : "none");
    } else {
        ESP_LOGW(TAG, "esp_wifi_set_country_code('%s') failed: %s", cc, esp_err_to_name(ret));
    }
}

esp_err_t wifi_manager_init(const char *tz) {
    wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    // Create WiFi station interface and set custom hostname
    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();

    // Set hostname for DHCP identification (shows in router's device list)
    ESP_ERROR_CHECK(esp_netif_set_hostname(sta_netif, "CYGM_Monitor"));
    ESP_LOGI(TAG, "WiFi hostname set to: CYGM_Monitor (will appear in DHCP client lists)");

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    // The driver's own INFO lines print the station MAC, the SSID and the
    // BSSID ("wifi:mode : sta (..)", "wifi:connected with .."), which the
    // logging policy forbids in the unattended stream. Warnings and errors
    // from the driver still show.
    esp_log_level_set("wifi", ESP_LOG_WARN);
    // The driver would otherwise write every configuration it is given to its own flash
    // namespace, so the passphrase of a failed join, or of a network since forgotten, would stay
    // stored where neither forget nor a reset looks. The saved list is the only store: the
    // driver's copy lives in RAM, and whatever an older build left there is erased first.
    wifi_manager_erase_driver_store();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler,
                                                        NULL,
                                                        NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT,
                                                        IP_EVENT_STA_GOT_IP,
                                                        &wifi_event_handler,
                                                        NULL,
                                                        NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    // Apply regulatory domain from the (loaded) timezone before any scan/connect
    wifi_manager_apply_country(tz);

    ESP_LOGI(TAG, "WiFi manager initialized");
    return ESP_OK;
}

void wifi_manager_attempt(const char *ssid, const char *pass, int retries, bool wpa2_only, ops_attempt_t *out) {
    memset(out, 0, sizeof(*out));
    if (ssid == NULL || ssid[0] == '\0') return;

    // An SSID names the user's home network; log its length, never the name.
    ESP_LOGI(TAG, "Connecting to network (SSID %d chars)", (int)strlen(ssid));

    // No reconnect while the configuration changes: the disconnect below would otherwise bring
    // the old network straight back ("sta is connected" errors).
    max_retry = 0;
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(200));

    retry_count = 0;
    max_retry = retries < 0 ? 0 : retries;
    last_disconnect_reason = WIFI_MANAGER_REASON_NONE;
    current_status = WIFI_STATUS_CONNECTING;
    xEventGroupClearBits(wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT | WIFI_ASSOC_BIT);

    // The threshold is the weakest security the station will join. OPEN joins any network the
    // name matches, open or secured (WEP, WPA, WPA2, WPA3), as the shipped firmware did. A saved
    // network marked WPA2-only (CYGM_WIFI_F_WPA2_ONLY) with a passphrase raises it to WPA2-PSK, so
    // an access point offering only WEP or WPA under that name is refused (WPA3 still joins).
    const bool secured = pass != NULL && pass[0] != '\0';
    wifi_config_t wifi_config = {
        .sta = {
            .threshold.authmode = (wpa2_only && secured) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN,
            .pmf_cfg = {
                .capable = true,
                .required = false
            },
        },
    };
    // The driver's fields are not NUL-terminated at full length: a 32-octet name and a 64-digit
    // hex key both fill them exactly.
    size_t sl = strnlen(ssid, sizeof(wifi_config.sta.ssid));
    memcpy(wifi_config.sta.ssid, ssid, sl);
    if (pass != NULL) {
        size_t pl = strnlen(pass, sizeof(wifi_config.sta.password));
        memcpy(wifi_config.sta.password, pass, pl);
    }

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    ops_wipe(&wifi_config, sizeof(wifi_config));
    if (err == ESP_OK) err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WiFi connect failed: %s", esp_err_to_name(err));
        max_retry = 0;
        current_status = WIFI_STATUS_FAILED;
        return;
    }

    EventBits_t bits = xEventGroupWaitBits(wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT | WIFI_ASSOC_BIT,
                                           pdFALSE, pdFALSE, pdMS_TO_TICKS(ASSOC_WAIT_PER_TRY_MS * (max_retry + 1)));
    if ((bits & WIFI_ASSOC_BIT) && !(bits & (WIFI_CONNECTED_BIT | WIFI_FAIL_BIT))) {
        bits = xEventGroupWaitBits(wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE,
                                   pdMS_TO_TICKS(IP_WAIT_MS));
    }
    bits = xEventGroupGetBits(wifi_event_group);
    out->got_ip = (bits & WIFI_CONNECTED_BIT) != 0;
    out->associated = (bits & WIFI_ASSOC_BIT) != 0;
    out->disc_reason = last_disconnect_reason;

    // From here on a drop is the reconnect ladder's to handle.
    max_retry = 0;
    if (!out->got_ip) {
        esp_wifi_disconnect();
        current_status = WIFI_STATUS_FAILED;
        ESP_LOGW(TAG, "Not connected (associated=%d, reason=%d)", out->associated, out->disc_reason);
    } else {
        ESP_LOGI(TAG, "Connected");
    }
}

wifi_status_t wifi_manager_get_status(void) {
    return current_status;
}

bool wifi_manager_is_connected(void) {
    return current_status == WIFI_STATUS_CONNECTED;
}

uint8_t wifi_manager_last_disconnect_reason(void) {
    return last_disconnect_reason;
}

void wifi_manager_disconnect(void) {
    max_retry = 0;
    esp_wifi_disconnect();
    current_status = WIFI_STATUS_DISCONNECTED;
    ESP_LOGI(TAG, "WiFi disconnected");
}

int8_t wifi_manager_rssi(void) {
    wifi_ap_record_t ap;
    if (current_status != WIFI_STATUS_CONNECTED || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return 0;
    }
    return ap.rssi;
}

esp_err_t wifi_manager_scan_start(void) {
    wifi_scan_config_t scan_config = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active.min = 100,
        .scan_time.active.max = 300,
    };
    scan_done = false;
    esp_err_t ret = esp_wifi_scan_start(&scan_config, false);
    if (ret != ESP_OK) ESP_LOGE(TAG, "WiFi scan failed to start: %s", esp_err_to_name(ret));
    else ESP_LOGI(TAG, "WiFi scan started");
    return ret;
}

bool wifi_manager_scan_done(void) { return scan_done; }

int wifi_manager_scan_collect(ops_scan_in_t *out, int max) {
    uint16_t found = 0;
    esp_wifi_scan_get_ap_num(&found);
    uint16_t take = found < max ? found : (uint16_t)max;
    wifi_ap_record_t *rec = take ? heap_caps_malloc(take * sizeof(*rec), MALLOC_CAP_SPIRAM) : NULL;
    if (rec == NULL) {
        esp_wifi_clear_ap_list();
        ESP_LOGI(TAG, "Found %d WiFi networks (none read)", (int)found);
        return 0;
    }
    if (esp_wifi_scan_get_ap_records(&take, rec) != ESP_OK) take = 0;   // frees the driver's list
    for (int i = 0; i < take; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        memcpy(out[i].ssid, rec[i].ssid, strnlen((const char *)rec[i].ssid, sizeof(out[i].ssid) - 1));
        out[i].rssi = rec[i].rssi;
        out[i].auth = (uint8_t)rec[i].authmode;
    }
    heap_caps_free(rec);
    ESP_LOGI(TAG, "Found %d WiFi networks (%d records read)", (int)found, (int)take);
    return take;
}

bool wifi_manager_dns_ok(void) {
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *res = NULL;
    int rc = getaddrinfo("pool.ntp.org", NULL, &hints, &res);
    bool ok = rc == 0 && res != NULL;
    if (res) freeaddrinfo(res);
    return ok;
}

// ---------------- saved networks ----------------

esp_err_t wifi_manager_load_list(cygm_wifi_list_t *list) {
    if (nvs_load_wifi_list(list) == ESP_OK) return ESP_OK;
    memset(list, 0, sizeof(*list));
    wifi_credentials_t nets[MAX_SAVED_WIFI_NETWORKS];
    uint8_t count = 0;
    memset(nets, 0, sizeof(nets));
    nvs_get_saved_wifi_networks(nets, &count);
    for (int i = 0; i < count; i++) ops_wl_upsert((ops_wlist_t *)list, nets[i].ssid, nets[i].password);
    ops_wipe(nets, sizeof(nets));
    return ESP_OK;
}

esp_err_t wifi_manager_save_list(const cygm_wifi_list_t *list) {
    esp_err_t err = nvs_save_wifi_list(list);
    if (err != ESP_ERR_NOT_SUPPORTED) return err;
    // The legacy slots hold three networks with passphrases up to 63 characters (they read back
    // into a 64-byte buffer). A list they cannot hold is refused whole, before anything is
    // cleared, so the networks already stored stay and the caller reports "not saved".
    uint8_t order[OPS_WIFI_MAX];
    int n = ops_wl_order((const ops_wlist_t *)list, NULL, order);
    if (n > MAX_SAVED_WIFI_NETWORKS) return ESP_ERR_NO_MEM;
    for (int k = 0; k < n; k++) {
        if (strnlen(list->net[order[k]].pass, CYGM_WIFI_PASS_LEN) >= MAX_PASSWORD_LEN) return ESP_ERR_INVALID_SIZE;
    }
    err = nvs_clear_wifi_credentials();
    for (int k = 0; k < n && err == ESP_OK; k++) {
        err = nvs_add_wifi_network(list->net[order[k]].ssid, list->net[order[k]].pass);
    }
    return err;
}

void wifi_manager_last_good(char *ssid, size_t n) {
    if (ssid == NULL || n == 0) return;
    if (nvs_load_last_wifi_ssid(ssid, n) != ESP_OK) ssid[0] = '\0';
}

esp_err_t wifi_manager_set_last_good(const char *ssid) {
    return nvs_save_last_wifi_ssid(ssid);
}
