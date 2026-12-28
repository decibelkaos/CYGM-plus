/* The heartbeat's request URL and schedule: see heartbeat_url.h. */
#include "heartbeat_url.h"

#include <stdio.h>
#include <string.h>

static const char k_hex_lower[] = "0123456789abcdef";

void hb_id_hex(const uint8_t id[HB_ID_BYTES], char out[HB_ID_CHARS + 1])
{
    for (int i = 0; i < HB_ID_BYTES; i++) {
        out[2 * i] = k_hex_lower[id[i] >> 4];
        out[2 * i + 1] = k_hex_lower[id[i] & 0x0F];
    }
    out[HB_ID_CHARS] = '\0';
}

bool hb_id_valid(const char *id)
{
    if (id == NULL) return false;
    for (int i = 0; i < HB_ID_CHARS; i++) {
        char c = id[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;   // also stops at the NUL
    }
    return id[HB_ID_CHARS] == '\0';
}

int hb_version(char *out, size_t size, int major, int minor, int patch)
{
    if (out == NULL || size == 0) return -1;
    out[0] = '\0';
    if (major < 0 || major > 999 || minor < 0 || minor > 999 || patch < 0 || patch > 999) return -1;
    int n = snprintf(out, size, "%d.%d.%d", major, minor, patch);
    if (n < 0 || (size_t)n >= size) {
        out[0] = '\0';
        return -1;
    }
    return n;
}

/* One code point of well-formed UTF-8 from s, its byte length in *len; *len is 0 when malformed
 * (a stray continuation byte, an overlong form, a surrogate, past U+10FFFF, or cut short). */
static uint32_t utf8_next(const unsigned char *s, int *len)
{
    unsigned c = s[0];
    if (c < 0x80) {
        *len = 1;
        return c;
    }
    int n;
    uint32_t cp, min;
    if (c >= 0xC2 && c <= 0xDF) {
        n = 2, cp = c & 0x1F, min = 0x80;
    } else if (c >= 0xE0 && c <= 0xEF) {
        n = 3, cp = c & 0x0F, min = 0x800;
    } else if (c >= 0xF0 && c <= 0xF4) {
        n = 4, cp = c & 0x07, min = 0x10000;
    } else {
        *len = 0;
        return 0;
    }
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) {   // also stops at the NUL
            *len = 0;
            return 0;
        }
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        *len = 0;
        return 0;
    }
    *len = n;
    return cp;
}

static bool ascii_ok(uint32_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' || c == ',' ||
           c == '.' || c == '(' || c == ')' || c == '/' || c == '\'' || c == '-';
}

/* A letter, mark or digit outside ASCII, approximately: whole blocks of punctuation and symbols are
 * refused, everything else is taken as a letter. */
static bool wide_ok(uint32_t cp)
{
    if (cp == 0x2019) return true;                         // the typographic apostrophe
    if (cp < 0xC0) return false;                           // C1 controls, Latin-1 punctuation and signs
    if (cp == 0xD7 || cp == 0xF7) return false;            // multiplication and division signs
    if (cp >= 0x2000 && cp <= 0x2BFF) return false;        // general punctuation to miscellaneous symbols
    if (cp >= 0x3000 && cp <= 0x303F) return cp >= 0x3005 && cp <= 0x3007;   // CJK punctuation; three letters
    if (cp >= 0xE000 && cp <= 0xF8FF) return false;        // private use
    if (cp >= 0xFE10 && cp <= 0xFE1F) return false;        // vertical forms
    if (cp >= 0xFE30 && cp <= 0xFE6F) return false;        // compatibility and small forms
    if (cp == 0xFEFF) return false;                        // byte order mark
    if ((cp >= 0xFF00 && cp <= 0xFF0F) || (cp >= 0xFF1A && cp <= 0xFF20) || (cp >= 0xFF3B && cp <= 0xFF40) ||
        (cp >= 0xFF5B && cp <= 0xFF65) || (cp >= 0xFFE0 && cp <= 0xFFFF)) {
        return false;                                      // fullwidth punctuation and signs, specials
    }
    if (cp >= 0x1F000 && cp <= 0x1FFFF) return false;      // pictographs and emoji
    if (cp >= 0xE0000) return false;                       // tags, private use planes
    return true;
}

bool hb_city_valid(const char *city)
{
    if (city == NULL) return false;
    const unsigned char *p = (const unsigned char *)city;
    int chars = 0;
    bool visible = false;
    while (*p) {
        int len;
        uint32_t cp = utf8_next(p, &len);
        if (len == 0) return false;
        if (cp < 0x80 ? !ascii_ok(cp) : !wide_ok(cp)) return false;
        if (++chars > HB_CITY_MAX_CHARS) return false;
        if (cp != ' ') visible = true;
        p += len;
    }
    return visible;
}

int hb_url_encode(const char *in, char *out, size_t size)
{
    static const char hex[] = "0123456789ABCDEF";
    if (in == NULL || out == NULL || size == 0) return -1;
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        unsigned char c = *p;
        bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
                    c == '_' || c == '.' || c == '~';
        if (o + (safe ? 1 : 3) >= size) {
            out[0] = '\0';
            return -1;
        }
        if (safe) {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0x0F];
        }
    }
    out[o] = '\0';
    return (int)o;
}

long hb_centi(float v)
{
    double x = (double)v * 100.0;
    if (!(x > -1e9 && x < 1e9)) return 0;   // NaN or nothing like a coordinate
    return (long)(x < 0 ? x - 0.5 : x + 0.5);
}

int hb_fmt_centi(long centi, char *out, size_t size)
{
    if (out == NULL || size == 0) return -1;
    unsigned long a = centi < 0 ? (unsigned long)(-(centi + 1)) + 1u : (unsigned long)centi;
    int n = snprintf(out, size, "%s%lu.%02lu", centi < 0 ? "-" : "", a / 100u, a % 100u);
    if (n < 0 || (size_t)n >= size) {
        out[0] = '\0';
        return -1;
    }
    return n;
}

bool hb_place_usable(const hb_place_t *place)
{
    if (place == NULL || !place->set) return false;
    // Written so that NaN fails: every comparison with it is false.
    if (!(place->lat >= -90.0f && place->lat <= 90.0f) || !(place->lon >= -180.0f && place->lon <= 180.0f)) {
        return false;
    }
    if (hb_centi(place->lat) == 0 && hb_centi(place->lon) == 0) return false;   // the server's "no place"
    return hb_city_valid(place->city);
}

int hb_build_url(char *out, size_t size, const char *id, int major, int minor, int patch,
                 const hb_place_t *place, bool *located)
{
    if (located) *located = false;
    if (out == NULL || size == 0) return -1;
    out[0] = '\0';
    char ver[12];
    if (!hb_id_valid(id) || hb_version(ver, sizeof(ver), major, minor, patch) < 0) return -1;
    int n = snprintf(out, size, HB_URL_BASE "?id=%s&v=%s&m=" HB_MODEL, id, ver);
    if (n < 0 || (size_t)n >= size) {
        out[0] = '\0';
        return -1;
    }
    if (!hb_place_usable(place)) return n;

    char lat[12], lon[12];
    hb_fmt_centi(hb_centi(place->lat), lat, sizeof(lat));
    hb_fmt_centi(hb_centi(place->lon), lon, sizeof(lon));
    size_t o = (size_t)n;
    int m = snprintf(out + o, size - o, "&lat=%s&lon=%s&loc=", lat, lon);
    if (m < 0 || (size_t)m >= size - o) {
        out[o] = '\0';
        return n;
    }
    int e = hb_url_encode(place->city, out + o + (size_t)m, size - o - (size_t)m);
    if (e < 0) {
        out[o] = '\0';   // all three or none
        return n;
    }
    if (located) *located = true;
    return (int)(o + (size_t)m + (size_t)e);
}

bool heartbeat_due(int64_t now_ms, int64_t last_ms, bool wifi_up, bool wifi_edge, uint32_t period_ms)
{
    if (!wifi_up) return false;
    if (last_ms == 0) return true;
    int64_t since = now_ms - last_ms;
    if (since < 0) return false;
    uint32_t need = (wifi_edge && HB_EDGE_GAP_MS < period_ms) ? HB_EDGE_GAP_MS : period_ms;
    return since >= (int64_t)need;
}

uint32_t heartbeat_period_ms(uint32_t r)
{
    return HB_PERIOD_MS - HB_JITTER_MS + r % (2u * HB_JITTER_MS + 1u);
}

const char *hb_result_name(hb_result_t r)
{
    static const char *const names[] = {"none", "ok", "http", "net", "busy", "mem", "clock", "offline", "error"};
    _Static_assert(sizeof(names) / sizeof(names[0]) == HB_RESULT_COUNT, "a name for every result");
    return ((unsigned)r < HB_RESULT_COUNT) ? names[r] : "?";
}
