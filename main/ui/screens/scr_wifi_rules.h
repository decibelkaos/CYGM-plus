/*
 * The rules behind the Wi-Fi screens, with no LVGL so the host suite tests them
 * (tests/host/test_netui.c).
 *
 * Shared with the rest of the UI: this file is the one definition of
 *  - the network state the home Wi-Fi icon, the status page and the settings rows name
 *    (netui_net_status(), netui_state_title(), netui_state_text(), netui_state_level()), and
 *  - the signal words (netui_signal(), netui_signal_word(), netui_rssi_word(), netui_signal_phrase()).
 * Any screen may include it; none keeps a copy of these tables.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_model.h"

#define NETUI_SSID_MAX   32   /* bytes, without the NUL */
#define NETUI_PASS_MIN   8
#define NETUI_PASS_MAX   63   /* a passphrase; 64 is the hex form of the key itself */
#define NETUI_PASS_KEY   64   /* exactly this many hex digits */

/* Above -55 dBm excellent, down to -67 good, down to -75 fair, below that poor. */
typedef enum { NETUI_SIG_POOR = 0, NETUI_SIG_FAIR, NETUI_SIG_GOOD, NETUI_SIG_EXCELLENT } netui_sig_t;
netui_sig_t netui_signal(int rssi);
const char *netui_signal_word(netui_sig_t s);   /* "Excellent", "Good", "Fair", "Poor" */
int netui_signal_bars(netui_sig_t s);           /* lit bars of three: 3, 2, 1, 0 */
const char *netui_rssi_word(int rssi);          /* netui_signal_word(netui_signal(rssi)) */
/* The word with "signal", for the middle of a line ("Connected, good signal") or its start ("Good
 * signal, secured"). */
const char *netui_signal_phrase(netui_sig_t s, bool capital);

/* What a scanned network asks for, from cygm_ap_t.auth (ESP-IDF's wifi_auth_mode_t). */
typedef enum {
    NETUI_AUTH_OPEN = 0,      /* no password: open, or OWE (encrypted, no password) */
    NETUI_AUTH_PASSWORD,      /* WEP, WPA, WPA2, WPA3 personal, WAPI */
    NETUI_AUTH_UNSUPPORTED,   /* enterprise (a work or school sign-in) or DPP: no password joins it */
} netui_auth_t;
netui_auth_t netui_auth_kind(uint8_t auth);

typedef enum {
    NETUI_PASS_OK = 0,
    NETUI_PASS_EMPTY,   /* nothing typed where a password is needed */
    NETUI_PASS_SHORT,   /* 1-7 characters */
    NETUI_PASS_LONG,    /* over 64, or 64 that is not all hex */
    NETUI_PASS_HEX,     /* exactly 64, not all hex digits */
    NETUI_PASS_CHAR,    /* a byte outside printable ASCII */
} netui_pass_t;
/* allow_empty: an open network (no password) is acceptable. */
netui_pass_t netui_pass_check(const char *pass, bool allow_empty);
const char *netui_pass_text(netui_pass_t r);

typedef enum { NETUI_SSID_OK = 0, NETUI_SSID_EMPTY, NETUI_SSID_LONG, NETUI_SSID_CHAR } netui_ssid_t;
/* A typed (hidden) network name: 1-32 bytes of printable ASCII, spaces kept as typed. */
netui_ssid_t netui_ssid_check(const char *ssid);
const char *netui_ssid_text(netui_ssid_t r);

/* The network state (NET-3), in the order it is decided (spec D.13's ladder): the link, the
 * internet, the device's own memory, the glucose service, then the account there. */
typedef enum {
    NETUI_ST_CONNECTED = 0,
    NETUI_ST_CONNECTING,       /* not connected, nothing known to be wrong yet */
    NETUI_ST_NO_NETWORK,       /* not connected and nothing saved */
    NETUI_ST_WRONG_PASSWORD,
    NETUI_ST_NOT_FOUND,
    NETUI_ST_NO_INTERNET,
    NETUI_ST_LOW_MEMORY,       /* a device condition: too little memory for the secure connection */
    NETUI_ST_UNREACHABLE,      /* the glucose service cannot be reached */
    NETUI_ST_ACCOUNT,          /* the glucose service refused the sign-in or wants something done there,
                                  no follower included: the person acts at the service */
    NETUI_ST_STATES,
} netui_state_t;

typedef enum { NETUI_LEVEL_INFO = 0, NETUI_LEVEL_WARN, NETUI_LEVEL_ALERT } netui_level_t;

typedef struct {
    netui_state_t state;
    uint16_t reason;   /* the CYGM_R_* whose sentence explains it, 0 for the state's own sentence */
} netui_status_t;

/* The state from the snapshot's parts. data is the snapshot's data state; saved_n how many
 * networks are saved, or -1 when that is not known (then never NETUI_ST_NO_NETWORK). */
netui_status_t netui_net_status_of(bool connected, uint32_t faults, uint16_t last_reason, cygm_data_state_t data,
                                   int saved_n);
netui_status_t netui_net_status(const cygm_snapshot_t *s, int saved_n);
/* One label per state: "Connected", "Wrong Wi-Fi password", "Glucose service unreachable", ... */
const char *netui_state_title(netui_state_t s);
/* The state's own sentence, used when no reason code explains it ("" when the title says it all). */
const char *netui_state_text(netui_state_t s);
uint8_t netui_state_level(netui_state_t s);   /* netui_level_t */
/* The sentence under a state's title: the reason's sentence without a first sentence that only
 * repeats the title, or the state's own sentence when there is no reason. */
const char *netui_status_body(netui_status_t st);

/* The reason table's sentence (cygm_reason_text()) after its first sentence; the whole sentence when
 * it has only one. */
const char *netui_reason_rest(uint16_t reason);
/* The reason table's first sentence, with its full stop, into buf: a toast's one line. */
void netui_reason_first(uint16_t reason, char *buf, size_t n);

/* The title of a join that failed, or of a join that worked with a warning (reason 4). */
const char *netui_join_title(uint16_t reason, bool joined);

/* A saved name seen as an open network. The screens never join a saved name with no password: the
 * core would keep the empty one in place of the stored password, and an open access point can
 * broadcast any name. The saved list does not say whether a password is stored, so only a network
 * marked WPA2-only (known_secured) is known to have one. */
const char *netui_open_saved_title(void);
const char *netui_open_saved_text(bool known_secured);
/* "secured" or "open" for a scan's auth, for the middle of a line. */
const char *netui_auth_word(uint8_t auth);

/* "1st", "2nd", "3rd", "4th" ... for n >= 1. */
void netui_ordinal(int n, char *buf, size_t len);
