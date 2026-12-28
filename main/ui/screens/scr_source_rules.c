/* Pure rules of the glucose-source screens (scr_source_rules.h). No LVGL: the host suite compiles
 * this file. */
#include "scr_source_rules.h"

#include <stdio.h>
#include <string.h>

#include "kit_logic.h"
#include "ui_age.h"
#include "url_rules.h"

const char *netui_source_name(cygm_source_t s)
{
    switch (s) {
    case CYGM_SRC_DEXCOM: return "Dexcom Share";
    case CYGM_SRC_LIBRE: return "LibreLinkUp";
    default: return "Nightscout";
    }
}

const char *netui_account_label(cygm_source_t s)
{
    switch (s) {
    case CYGM_SRC_DEXCOM: return "Username";
    case CYGM_SRC_LIBRE: return "Email";
    default: return "Site address";
    }
}

const char *netui_secret_label(cygm_source_t s)
{
    return s == CYGM_SRC_NIGHTSCOUT ? "Token (empty if none)" : "Password";
}

const char *netui_source_note(cygm_source_t s)
{
    switch (s) {
    case CYGM_SRC_DEXCOM: return "Sign in with the account that shares the readings. Region is found automatically.";
    case CYGM_SRC_LIBRE: return "Use the follower account: the one the readings are shared with.";
    default: return "Your Nightscout site's address, such as name.example.com. Use http:// only for a site on your "
                    "own network.";
    }
}

uint16_t netui_account_max(cygm_source_t s)
{
    return s == CYGM_SRC_NIGHTSCOUT ? NETUI_URL_MAX : NETUI_ACCOUNT_MAX;
}

void netui_secret_limits(cygm_source_t s, uint16_t *min_len, uint16_t *max_len)
{
    *min_len = s == CYGM_SRC_NIGHTSCOUT ? 0 : 1;
    *max_len = NETUI_SECRET_MAX;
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

/* Case-insensitive prefix of an ASCII string. */
static bool has_prefix(const char *s, size_t n, const char *p)
{
    const size_t m = strlen(p);
    if (n < m) {
        return false;
    }
    for (size_t i = 0; i < m; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c != p[i]) {
            return false;
        }
    }
    return true;
}

/* Writes the n bytes at s into out (cap bytes), cut to fit. */
static void put(char *out, size_t cap, const char *s, size_t n)
{
    if (cap == 0) {
        return;
    }
    if (n > cap - 1) {
        n = cap - 1;
    }
    memcpy(out, s, n);
    out[n] = '\0';
}

/* "https:/name", "https//name", "http:name": a scheme typed wrong, as against a host name that only
 * starts with "http" ("https.example.com"). */
static bool bad_scheme(const char *s, size_t n)
{
    if (!has_prefix(s, n, "http")) {
        return false;
    }
    size_t i = 4;
    if (i < n && (s[i] == 's' || s[i] == 'S')) {
        i++;
    }
    return i < n && (s[i] == ':' || s[i] == '/');
}

static netui_field_t url_check(const char *s, size_t n, char *out, size_t cap)
{
    const char *scheme = "https://";
    size_t skip = 0;
    if (has_prefix(s, n, "https://")) {
        skip = 8;
    } else if (has_prefix(s, n, "http://")) {
        scheme = "http://";
        skip = 7;
    } else {
        if (bad_scheme(s, n)) {
            put(out, cap, s, n);
            return NETUI_F_SCHEME;
        }
        for (size_t i = 0; i + 2 < n; i++) {
            if (s[i] == ':' && s[i + 1] == '/' && s[i + 2] == '/') {
                put(out, cap, s, n);
                return NETUI_F_SCHEME;
            }
        }
    }
    const char *rest = s + skip;
    size_t m = n - skip;
    while (m > 0 && rest[m - 1] == '/') {
        m--;
    }
    char buf[NETUI_URL_MAX * 2 + 16];
    const size_t sl = strlen(scheme);
    const size_t keep = m < sizeof(buf) - sl - 1 ? m : sizeof(buf) - sl - 1;
    memcpy(buf, scheme, sl);
    memcpy(buf + sl, rest, keep);
    buf[sl + keep] = '\0';
    put(out, cap, buf, sl + keep);
    if (memchr(rest, ' ', m) != NULL) {
        return NETUI_F_SPACE;
    }
    if (m == 0 || rest[0] == '/') {
        return NETUI_F_NO_HOST;
    }
    if (sl + m > NETUI_URL_MAX) {
        return NETUI_F_LONG;
    }
    if (url_check_nightscout(buf) != URL_SCHEME_OK) {
        return NETUI_F_HTTP_PUBLIC;   /* the token would cross the internet in clear */
    }
    return NETUI_F_OK;
}

netui_field_t netui_account_check(cygm_source_t s, const char *in, char *out, size_t n)
{
    if (n) {
        out[0] = '\0';
    }
    if (!in) {
        return NETUI_F_EMPTY;
    }
    size_t len = strlen(in);
    const char *p = in;
    while (len > 0 && *p == ' ') {
        p++;
        len--;
    }
    while (len > 0 && p[len - 1] == ' ') {
        len--;
    }
    if (len == 0) {
        return NETUI_F_EMPTY;
    }
    if (!printable(p, len)) {
        put(out, n, p, len);
        return NETUI_F_CHAR;
    }
    if (s == CYGM_SRC_NIGHTSCOUT) {
        return url_check(p, len, out, n);
    }
    put(out, n, p, len);
    if (len > NETUI_ACCOUNT_MAX) {
        return NETUI_F_LONG;
    }
    if (s == CYGM_SRC_LIBRE) {
        const char *at = memchr(p, '@', len);
        if (at == NULL || at == p || at == p + len - 1) {
            return NETUI_F_NO_AT;
        }
        if (memchr(p, ' ', len) != NULL) {
            return NETUI_F_SPACE;
        }
    }
    return NETUI_F_OK;
}

const char *netui_field_text(cygm_source_t s, netui_field_t r)
{
    switch (r) {
    case NETUI_F_OK: return "";
    case NETUI_F_EMPTY:
        return s == CYGM_SRC_DEXCOM ? "Enter the username." : s == CYGM_SRC_LIBRE ? "Enter the email address."
                                                                                     : "Enter the site address.";
    case NETUI_F_LONG:
        return s == CYGM_SRC_NIGHTSCOUT ? "The address is too long: 127 characters at most, with https://."
                                        : "Too long: 63 characters at most.";
    case NETUI_F_NO_AT: return "An email address needs an @ with text on both sides.";
    case NETUI_F_SCHEME: return "The address must start with https:// or http://.";
    case NETUI_F_SPACE:
        return s == CYGM_SRC_LIBRE ? "An email address cannot contain spaces." : "An address cannot contain spaces.";
    case NETUI_F_NO_HOST: return "Type the site's name after https://.";
    case NETUI_F_HTTP_PUBLIC: return cygm_reason_text(CYGM_R_SRC_HTTP_NOT_LOCAL);
    default: return "Use letters, digits and symbols; no accents.";
    }
}

void netui_fmt_reading(int mgdl, bool mmol, int age_s, char *buf, size_t n)
{
    char v[12], age[32];
    kit_fmt_glucose(mgdl, mmol, v, sizeof(v));
    ui_fmt_ago(age_s, false, age, sizeof(age));
    snprintf(buf, n, "Latest reading: %s %s, %s", v, mmol ? "mmol/L" : "mg/dL", age);
}

const char *netui_region_text(uint8_t region)
{
    switch (region) {
    case 1: return "United States";
    case 2: return "Outside the US";
    case 3: return "Japan";
    default: return "Found at sign-in";
    }
}
