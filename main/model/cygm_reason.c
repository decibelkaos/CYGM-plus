/*
 * The sentence for each reason code in cygm_ops.h (decision of 2026-11-05: the OPS track owns this
 * table and its wording; the Wi-Fi and source screens and the home banner only display it).
 *
 * Written for someone with no technical background: what happened, then what to try. The wording
 * of the sign-in rows is the shipped firmware's message table. Nothing here gives treatment
 * advice. Pure C, built into both configurations.
 */
#include "cygm_ops.h"

static const char *const k_text[] = {
    [CYGM_R_NONE]                = "",
    [CYGM_R_WIFI_WRONG_PASSWORD] = "Wrong Wi-Fi password. Re-enter it and try again.",
    [CYGM_R_WIFI_NOT_FOUND]      = "Wi-Fi network not found. Is it a 2.4 GHz network? This device cannot use 5 GHz.",
    [CYGM_R_WIFI_NO_IP]          = "The router gave no address. Try again, or restart the router.",
    [CYGM_R_WIFI_NO_INTERNET]    = "Connected to Wi-Fi, but there is no internet. Check that the router is online.",
    [CYGM_R_WIFI_TIMEOUT]        = "Could not connect to the Wi-Fi network. Check that it is on and in range, then try again.",
    [CYGM_R_SRC_REJECTED]        = "The glucose service rejected the sign-in. Check the password or token, then try again.",
    [CYGM_R_SRC_UNREACHABLE]     = "The glucose service could not be reached. Check the address, and that this device is on the network.",
    [CYGM_R_SRC_TLS]             = "The glucose service could not be reached securely. A self-signed certificate will not work. "
                                   "Check the address, or use http:// on your own network.",
    [CYGM_R_SRC_TIMEOUT]         = "The glucose service did not answer in time. Try again in a moment.",
    [CYGM_R_SRC_ACCOUNT_STEP]    = "The glucose account needs attention first. Open the service's own phone app, accept or verify "
                                   "what it asks, then try again.",
    [CYGM_R_SRC_VERSION]         = "The glucose service no longer accepts this firmware version. A newer version is needed.",
    [CYGM_R_SRC_NO_FOLLOWER]     = "Signed in to the glucose service, but no sensor or shared follower was found on the account. Check the "
                                   "sharing settings in the phone app.",
    [CYGM_R_SRC_LOW_MEMORY]      = "Not enough memory for a secure connection. Restart the device and try again.",
    [CYGM_R_CLOCK_UNSET]         = "The clock is not set yet. Wait a minute for the time to arrive over the internet, "
                                   "then try again.",
    [CYGM_R_PLACE_NONE]          = "No place found with that name. Try a nearby town or a postal code.",
    [CYGM_R_PLACE_FAILED]        = "The place search did not work. Check the internet connection and try again.",
    [CYGM_R_BUSY]                = "Still working on the last request. Wait a moment and try again.",
    [CYGM_R_BAD_INPUT]           = "That entry cannot be used. Check what you typed and try again.",
    [CYGM_R_SRC_SERVICE_ERROR]   = "The glucose service answered with an error. Try again in a few minutes.",
    [CYGM_R_STORAGE]             = "Could not save. Try again; if it keeps failing, restart the device.",
    [CYGM_R_SRC_HTTP_NOT_LOCAL]  = "http works only on your own network; use https for this address.",
};

static const char k_generic[] = "Something went wrong. Try again in a moment.";

const char *cygm_reason_text(uint16_t reason)
{
    if (reason < sizeof(k_text) / sizeof(k_text[0]) && k_text[reason] != 0) return k_text[reason];
    return k_generic;
}
