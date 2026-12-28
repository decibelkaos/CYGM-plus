/* Pure rules of the Wi-Fi screens (scr_wifi_rules.h). No LVGL: the host suite compiles this file. */
#include "scr_wifi_rules.h"

#include <stdio.h>
#include <string.h>

#include "cygm_ops.h"

#if defined(ESP_PLATFORM)
/* The firmware build checks the values netui_auth_kind() is written with against ESP-IDF's own
 * enum; the host build has no ESP-IDF headers. */
#include "esp_wifi_types.h"
_Static_assert(WIFI_AUTH_OPEN == 0 && WIFI_AUTH_OWE == 9, "wifi_auth_mode_t moved: netui_auth_kind()");
_Static_assert(WIFI_AUTH_ENTERPRISE == 5 && WIFI_AUTH_WPA3_ENT_192 == 10 && WIFI_AUTH_DPP == 13,
               "wifi_auth_mode_t moved: netui_auth_kind()");
_Static_assert(WIFI_AUTH_WPA3_ENTERPRISE == 14 && WIFI_AUTH_WPA2_WPA3_ENTERPRISE == 15 &&
                   WIFI_AUTH_WPA_ENTERPRISE == 16,
               "wifi_auth_mode_t moved: netui_auth_kind()");
#endif

netui_sig_t netui_signal(int rssi)
{
    if (rssi > -55) {
        return NETUI_SIG_EXCELLENT;
    }
    if (rssi >= -67) {
        return NETUI_SIG_GOOD;
    }
    if (rssi >= -75) {
        return NETUI_SIG_FAIR;
    }
    return NETUI_SIG_POOR;
}

const char *netui_signal_word(netui_sig_t s)
{
    switch (s) {
    case NETUI_SIG_EXCELLENT: return "Excellent";
    case NETUI_SIG_GOOD: return "Good";
    case NETUI_SIG_FAIR: return "Fair";
    default: return "Poor";
    }
}

int netui_signal_bars(netui_sig_t s)
{
    switch (s) {
    case NETUI_SIG_EXCELLENT: return 3;
    case NETUI_SIG_GOOD: return 2;
    case NETUI_SIG_FAIR: return 1;
    default: return 0;
    }
}

const char *netui_rssi_word(int rssi)
{
    return netui_signal_word(netui_signal(rssi));
}

const char *netui_open_saved_title(void)
{
    return "Open network with a saved name";
}

const char *netui_open_saved_text(bool known_secured)
{
    if (known_secured) {
        return "This network is saved with a password, but the one nearby is open. It may not be yours.";
    }
    return "A network with this name is saved, but the one nearby is open. If you saved it with a password, it "
           "may not be yours. To join it as an open network, forget the saved one first.";
}

const char *netui_auth_word(uint8_t auth)
{
    return netui_auth_kind(auth) == NETUI_AUTH_OPEN ? "open" : "secured";
}

const char *netui_signal_phrase(netui_sig_t s, bool capital)
{
    switch (s) {
    case NETUI_SIG_EXCELLENT: return capital ? "Excellent signal" : "excellent signal";
    case NETUI_SIG_GOOD: return capital ? "Good signal" : "good signal";
    case NETUI_SIG_FAIR: return capital ? "Fair signal" : "fair signal";
    default: return capital ? "Poor signal" : "poor signal";
    }
}

netui_auth_t netui_auth_kind(uint8_t auth)
{
    switch (auth) {
    case 0:    /* WIFI_AUTH_OPEN */
    case 9:    /* WIFI_AUTH_OWE */
        return NETUI_AUTH_OPEN;
    case 5:    /* WIFI_AUTH_ENTERPRISE (= WPA2_ENTERPRISE) */
    case 10:   /* WIFI_AUTH_WPA3_ENT_192 */
    case 13:   /* WIFI_AUTH_DPP */
    case 14:   /* WIFI_AUTH_WPA3_ENTERPRISE */
    case 15:   /* WIFI_AUTH_WPA2_WPA3_ENTERPRISE */
    case 16:   /* WIFI_AUTH_WPA_ENTERPRISE */
        return NETUI_AUTH_UNSUPPORTED;
    default:
        return NETUI_AUTH_PASSWORD;
    }
}

static bool printable(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7E) {
            return false;
        }
    }
    return true;
}

static bool all_hex(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

netui_pass_t netui_pass_check(const char *pass, bool allow_empty)
{
    const size_t n = pass ? strlen(pass) : 0;
    if (n == 0) {
        return allow_empty ? NETUI_PASS_OK : NETUI_PASS_EMPTY;
    }
    if (!printable(pass, n)) {
        return NETUI_PASS_CHAR;
    }
    if (n < NETUI_PASS_MIN) {
        return NETUI_PASS_SHORT;
    }
    if (n <= NETUI_PASS_MAX) {
        return NETUI_PASS_OK;
    }
    if (n == NETUI_PASS_KEY) {
        return all_hex(pass, n) ? NETUI_PASS_OK : NETUI_PASS_HEX;
    }
    return NETUI_PASS_LONG;
}

const char *netui_pass_text(netui_pass_t r)
{
    switch (r) {
    case NETUI_PASS_OK: return "";
    case NETUI_PASS_EMPTY: return "Enter the network's password.";
    case NETUI_PASS_SHORT: return "A Wi-Fi password has at least 8 characters.";
    case NETUI_PASS_HEX: return "A 64-character password can use only 0-9 and a-f.";
    case NETUI_PASS_CHAR: return "Use letters, digits and symbols; no accents.";
    default: return "A Wi-Fi password has at most 63 characters, or exactly 64 of 0-9 and a-f.";
    }
}

netui_ssid_t netui_ssid_check(const char *ssid)
{
    const size_t n = ssid ? strlen(ssid) : 0;
    if (n == 0) {
        return NETUI_SSID_EMPTY;
    }
    if (n > NETUI_SSID_MAX) {
        return NETUI_SSID_LONG;
    }
    return printable(ssid, n) ? NETUI_SSID_OK : NETUI_SSID_CHAR;
}

const char *netui_ssid_text(netui_ssid_t r)
{
    switch (r) {
    case NETUI_SSID_OK: return "";
    case NETUI_SSID_EMPTY: return "Enter the network name.";
    case NETUI_SSID_LONG: return "A network name has at most 32 characters.";
    default: return "Use letters, digits and symbols; no accents.";
    }
}

static bool is_unreachable(uint16_t r)
{
    return r == CYGM_R_SRC_UNREACHABLE || r == CYGM_R_SRC_TLS || r == CYGM_R_SRC_TIMEOUT ||
           r == CYGM_R_SRC_SERVICE_ERROR;
}

static bool is_account(uint16_t r)
{
    return r == CYGM_R_SRC_REJECTED || r == CYGM_R_SRC_ACCOUNT_STEP || r == CYGM_R_SRC_VERSION ||
           r == CYGM_R_SRC_NO_FOLLOWER;
}

netui_status_t netui_net_status_of(bool connected, uint32_t faults, uint16_t last_reason, cygm_data_state_t data,
                                   int saved_n)
{
    netui_status_t st = {NETUI_ST_CONNECTED, CYGM_R_NONE};
    const uint16_t r = last_reason;
    if (!connected || (faults & CYGM_FAULT_WIFI_DOWN)) {
        switch (r) {
        case CYGM_R_WIFI_WRONG_PASSWORD:
            st.state = NETUI_ST_WRONG_PASSWORD;
            st.reason = r;
            break;
        case CYGM_R_WIFI_NOT_FOUND:
            st.state = NETUI_ST_NOT_FOUND;
            st.reason = r;
            break;
        case CYGM_R_WIFI_NO_IP:
        case CYGM_R_WIFI_TIMEOUT:
            st.state = NETUI_ST_CONNECTING;
            st.reason = r;
            break;
        default:
            st.state = saved_n == 0 ? NETUI_ST_NO_NETWORK : NETUI_ST_CONNECTING;
            break;
        }
        return st;
    }
    if ((faults & CYGM_FAULT_NO_INTERNET) || r == CYGM_R_WIFI_NO_INTERNET) {
        st.state = NETUI_ST_NO_INTERNET;
        st.reason = CYGM_R_WIFI_NO_INTERNET;
        return st;
    }
    if ((faults & CYGM_FAULT_MEM_SKIP) || r == CYGM_R_SRC_LOW_MEMORY) {
        st.state = NETUI_ST_LOW_MEMORY;
        st.reason = r == CYGM_R_SRC_LOW_MEMORY ? r : CYGM_R_NONE;
        return st;
    }
    if ((faults & CYGM_FAULT_SERVICE_UNREACHABLE) || is_unreachable(r) || (data == CYGM_DATA_ERROR && r == CYGM_R_NONE)) {
        st.state = NETUI_ST_UNREACHABLE;
        st.reason = is_unreachable(r) ? r : CYGM_R_SRC_UNREACHABLE;
        return st;
    }
    if ((faults & CYGM_FAULT_AUTH) || data == CYGM_DATA_AUTH || is_account(r)) {
        st.state = NETUI_ST_ACCOUNT;
        st.reason = is_account(r) ? r : CYGM_R_SRC_REJECTED;
        return st;
    }
    if (r == CYGM_R_CLOCK_UNSET) {
        st.reason = r;   /* connected, but the readings wait for the time */
    }
    return st;
}

netui_status_t netui_net_status(const cygm_snapshot_t *s, int saved_n)
{
    return netui_net_status_of(s->wifi_connected, s->faults, s->last_reason, s->state, saved_n);
}

const char *netui_state_title(netui_state_t s)
{
    switch (s) {
    case NETUI_ST_CONNECTED: return "Connected";
    case NETUI_ST_CONNECTING: return "Connecting";
    case NETUI_ST_NO_NETWORK: return "No Wi-Fi network saved";
    case NETUI_ST_WRONG_PASSWORD: return "Wrong Wi-Fi password";
    case NETUI_ST_NOT_FOUND: return "Wi-Fi network not found";
    case NETUI_ST_NO_INTERNET: return "No internet";
    case NETUI_ST_LOW_MEMORY: return "Device low on memory";
    case NETUI_ST_UNREACHABLE: return "Glucose service unreachable";
    case NETUI_ST_ACCOUNT: return "Glucose service needs attention";
    default: return "";
    }
}

const char *netui_state_text(netui_state_t s)
{
    switch (s) {
    case NETUI_ST_CONNECTING: return "Looking for a saved network. This can take a minute.";
    case NETUI_ST_NO_NETWORK: return "Choose a network from the Wi-Fi list to connect.";
    case NETUI_ST_LOW_MEMORY: return "Readings are skipped while memory is short. Restart the device if it lasts.";
    default: return "";
    }
}

uint8_t netui_state_level(netui_state_t s)
{
    switch (s) {
    case NETUI_ST_NO_NETWORK:
    case NETUI_ST_WRONG_PASSWORD:
    case NETUI_ST_NOT_FOUND:
    case NETUI_ST_ACCOUNT:
        return NETUI_LEVEL_ALERT;
    case NETUI_ST_NO_INTERNET:
    case NETUI_ST_LOW_MEMORY:
    case NETUI_ST_UNREACHABLE:
        return NETUI_LEVEL_WARN;
    default:
        return NETUI_LEVEL_INFO;
    }
}

/* Where the second sentence of s starts, or NULL when s has one sentence. */
static const char *second_sentence(const char *s)
{
    for (const char *p = s; p[0] && p[1]; p++) {
        if ((p[0] == '.' || p[0] == '?' || p[0] == '!') && p[1] == ' ' && p[2]) {
            return p + 2;
        }
    }
    return NULL;
}

const char *netui_reason_rest(uint16_t reason)
{
    const char *s = cygm_reason_text(reason);
    const char *rest = second_sentence(s);
    return rest ? rest : s;
}

void netui_reason_first(uint16_t reason, char *buf, size_t n)
{
    if (n == 0) {
        return;
    }
    const char *s = cygm_reason_text(reason);
    const char *rest = second_sentence(s);
    size_t len = rest ? (size_t)(rest - s) - 1 : strlen(s);   /* up to and with the full stop */
    if (len > n - 1) {
        len = n - 1;
    }
    memcpy(buf, s, len);
    buf[len] = '\0';
}

const char *netui_status_body(netui_status_t st)
{
    if (st.reason == CYGM_R_NONE) {
        return netui_state_text(st.state);
    }
    switch (st.reason) {
    case CYGM_R_WIFI_WRONG_PASSWORD:   /* their first sentences say what the title says */
    case CYGM_R_WIFI_NOT_FOUND:
    case CYGM_R_WIFI_NO_INTERNET:
    case CYGM_R_SRC_UNREACHABLE:
        return netui_reason_rest(st.reason);
    default:
        return cygm_reason_text(st.reason);
    }
}

const char *netui_join_title(uint16_t reason, bool joined)
{
    if (joined) {
        return reason == CYGM_R_WIFI_NO_INTERNET ? "Connected, no internet" : "Connected";
    }
    switch (reason) {
    case CYGM_R_WIFI_WRONG_PASSWORD: return "Wrong Wi-Fi password";
    case CYGM_R_WIFI_NOT_FOUND: return "Wi-Fi network not found";
    case CYGM_R_WIFI_NO_IP: return "No address from the router";
    case CYGM_R_WIFI_TIMEOUT: return "Could not connect";
    case CYGM_R_BUSY: return "Still working on the last request";
    case CYGM_R_BAD_INPUT: return "Cannot use that entry";
    case CYGM_R_STORAGE: return "Could not save";
    default: return "Not connected";
    }
}

void netui_ordinal(int n, char *buf, size_t len)
{
    const int t = n % 100;
    const char *suf = "th";
    if (t < 11 || t > 13) {
        switch (n % 10) {
        case 1: suf = "st"; break;
        case 2: suf = "nd"; break;
        case 3: suf = "rd"; break;
        default: break;
        }
    }
    snprintf(buf, len, "%d%s", n, suf);
}
