/* Plain-http rule for Nightscout addresses: see url_rules.h. */
#include "url_rules.h"

#include <string.h>

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_hex(char c) { return is_digit(c) || (lower(c) >= 'a' && lower(c) <= 'f'); }

static bool ends_with_ci(const char *s, size_t len, const char *suffix)
{
    size_t n = strlen(suffix);
    if (len <= n) return false;   // the suffix alone is not a name
    for (size_t i = 0; i < n; i++) {
        if (lower(s[len - n + i]) != suffix[i]) return false;
    }
    return true;
}

/* Every label is decimal digits or 0x-hex: the network stack would parse it as an address. */
static bool looks_numeric(const char *h, size_t len)
{
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        if (i + 1 < len && h[i] == '0' && lower(h[i + 1]) == 'x') {
            i += 2;
            while (i < len && is_hex(h[i])) i++;
        } else {
            while (i < len && is_digit(h[i])) i++;
            if (i == start) return false;
        }
        if (i < len && h[i] != '.') return false;
        i++;   // past the dot
    }
    return true;
}

/* A strict dotted quad: four decimal parts 0-255, no leading zeros. */
static bool parse_quad(const char *h, size_t len, unsigned o[4])
{
    size_t i = 0;
    for (int part = 0; part < 4; part++) {
        size_t start = i;
        unsigned v = 0;
        while (i < len && is_digit(h[i]) && i - start < 3) v = v * 10 + (unsigned)(h[i++] - '0');
        size_t digits = i - start;
        if (digits == 0 || v > 255 || (digits > 1 && h[start] == '0')) return false;
        o[part] = v;
        if (part < 3) {
            if (i >= len || h[i] != '.') return false;
            i++;
        }
    }
    return i == len;
}

static bool ipv6_local(const char *h, size_t len)
{
    // h is the text between the brackets.
    if (len == 3 && memcmp(h, "::1", 3) == 0) return true;
    for (size_t i = 0; i < len; i++) {
        if (!is_hex(h[i]) && h[i] != ':') return false;   // no zone ids, no embedded IPv4
    }
    unsigned v = 0;
    size_t i = 0;
    while (i < len && i < 4 && is_hex(h[i])) {
        char c = lower(h[i++]);
        v = v * 16 + (unsigned)(is_digit(c) ? c - '0' : c - 'a' + 10);
    }
    if (i == 0 || i >= len || h[i] != ':') return false;
    return (v >= 0xfe80 && v <= 0xfebf) || (v >= 0xfc00 && v <= 0xfdff);
}

bool url_host_is_local(const char *host, size_t len)
{
    if (host == NULL || len == 0) return false;
    if (host[0] == '[') return len > 2 && host[len - 1] == ']' && ipv6_local(host + 1, len - 2);
    if (len > 1 && host[len - 1] == '.') len--;   // one trailing dot: the same name
    if (looks_numeric(host, len)) {
        unsigned o[4];
        if (!parse_quad(host, len, o)) return false;
        return o[0] == 10 || o[0] == 127 || (o[0] == 172 && o[1] >= 16 && o[1] <= 31) ||
               (o[0] == 192 && o[1] == 168) || (o[0] == 169 && o[1] == 254);
    }
    bool dot = false;
    for (size_t i = 0; i < len; i++) {
        char c = host[i];
        bool ok = is_digit(c) || (lower(c) >= 'a' && lower(c) <= 'z') || c == '-' || c == '_' || c == '.';
        if (!ok) return false;
        if (c == '.') {
            if (i == 0 || host[i - 1] == '.' || i == len - 1) return false;   // an empty label
            dot = true;
        }
    }
    // "localhost" has no dot, so the single-label rule already covers it.
    return !dot || ends_with_ci(host, len, ".local") || ends_with_ci(host, len, ".lan");
}

url_scheme_check_t url_check_nightscout(const char *url)
{
    if (url == NULL) return URL_SCHEME_OK;
    static const char http[] = "http://";
    for (size_t i = 0; i < sizeof(http) - 1; i++) {
        if (lower(url[i]) != http[i]) return URL_SCHEME_OK;   // https://, or no scheme (https is added)
    }
    const char *a = url + sizeof(http) - 1;
    size_t n = strcspn(a, "/?#");
    if (n == 0 || memchr(a, '@', n) != NULL) return URL_HTTP_NOT_LOCAL;
    size_t host_len = n;
    if (a[0] == '[') {
        const char *close = memchr(a, ']', n);
        if (close == NULL) return URL_HTTP_NOT_LOCAL;
        host_len = (size_t)(close - a) + 1;
    } else {
        const char *colon = memchr(a, ':', n);
        if (colon != NULL) host_len = (size_t)(colon - a);
    }
    if (host_len < n) {
        // A port: one colon and 1-5 digits.
        if (a[host_len] != ':' || n - host_len - 1 == 0 || n - host_len - 1 > 5) return URL_HTTP_NOT_LOCAL;
        for (size_t i = host_len + 1; i < n; i++) {
            if (!is_digit(a[i])) return URL_HTTP_NOT_LOCAL;
        }
    }
    return url_host_is_local(a, host_len) ? URL_SCHEME_OK : URL_HTTP_NOT_LOCAL;
}
