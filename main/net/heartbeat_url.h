/*
 * The cygm.me device heartbeat's rules, pure (no IDF) and host-tested: the request URL and when a
 * beat is due. The sender is heartbeat.c.
 *
 * The server's contract (the site's api/heartbeat.php):
 *   GET https://cygm.me/api/heartbeat.php?id=<id>&v=<M.m.p>&m=plus[&lat=<lat>&lon=<lon>&loc=<city>]
 *   id   exactly 32 lowercase hex characters (16 random bytes kept in NVS, never the Wi-Fi MAC)
 *   v    digits.digits.digits, one to three digits each: never the date or the stage
 *   m    the device model, HB_MODEL ("plus": this firmware; the 2.4-inch units send none). A server
 *        older than the parameter ignores it.
 *   lat, lon, loc   all three or none. The server drops the whole location when any one is
 *        missing or invalid, and reads 0,0 as "no place set". loc is 1 to 60 characters of
 *        letters, marks, digits, spaces and , . ( ) / ' - (and the typographic apostrophe).
 *
 * Coordinates go to two decimals (about a kilometre), never more.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HB_URL_BASE        "https://cygm.me/api/heartbeat.php"
#define HB_MODEL           "plus"
#define HB_ID_BYTES        16
#define HB_ID_CHARS        (2 * HB_ID_BYTES)
#define HB_CITY_MAX_CHARS  60                    /* characters (code points), the server's limit */
#define HB_URL_MAX         384                   /* id, version and the longest 63-byte city fit */
#define HB_PERIOD_MS       (12u * 60u * 1000u)   /* the server counts a device online for 30 min */
#define HB_JITTER_MS       (60u * 1000u)         /* each period is 11 to 13 minutes */
#define HB_EDGE_GAP_MS     (60u * 1000u)         /* a Wi-Fi link that flaps beats at most once a minute */

/* How the last beat ended, for the console and `status`: codes and counts only, never the id, the
 * coordinates or the city. */
typedef enum {
    HB_RESULT_NONE = 0,    /* no beat yet */
    HB_RESULT_OK,          /* the server answered 200 */
    HB_RESULT_HTTP,        /* it answered with another status (a redirect included: never followed) */
    HB_RESULT_NET,         /* no answer: address lookup, connection, TLS or the timeout */
    HB_RESULT_BUSY,        /* skipped: another network operation held the lock */
    HB_RESULT_MEM,         /* skipped: the TLS memory gate (core_mem_ok) said no */
    HB_RESULT_CLOCK,       /* asked for while the clock was unset: no certificate can be checked */
    HB_RESULT_OFFLINE,     /* asked for while Wi-Fi was down */
    HB_RESULT_ERROR,       /* the request could not be built or the client not created */
    HB_RESULT_COUNT
} hb_result_t;

/* The code's console name ("ok", "mem", ...). */
const char *hb_result_name(hb_result_t r);

/* The weather place, as the weather card holds it. `set` is false when the user has none. */
typedef struct {
    bool set;
    float lat, lon;
    const char *city;      /* the geocoder's label, UTF-8 */
} hb_place_t;

/* The 32 lowercase hex characters of a 16-byte id, NUL-terminated into out[HB_ID_CHARS + 1]. */
void hb_id_hex(const uint8_t id[HB_ID_BYTES], char out[HB_ID_CHARS + 1]);

/* True for exactly 32 lowercase hex characters. */
bool hb_id_valid(const char *id);

/* "M.m.p" from the version fields; the length, or -1 when a field is outside 0-999 or out is short. */
int hb_version(char *out, size_t size, int major, int minor, int patch);

/* True when the server would take `city` as loc: well-formed UTF-8, 1 to 60 characters, at least one
 * that is not a space, and every character a letter, mark, digit, space or one of , . ( ) / ' - ’.
 * Errs strict outside ASCII (a symbol block is refused whole); a refused city only costs the map its
 * name, since the beat then goes without a location. */
bool hb_city_valid(const char *city);

/* Percent-encodes `in` (everything but A-Z a-z 0-9 - _ . ~). The length, or -1 when it does not fit
 * whole: a city is never sent cut short. */
int hb_url_encode(const char *in, char *out, size_t size);

/* `v` in hundredths, rounded half away from zero. */
long hb_centi(float v);

/* Hundredths as "-12.34"; 0 is "0.00", never "-0.00". The length, or -1 when out is short. */
int hb_fmt_centi(long centi, char *out, size_t size);

/* True when the place goes on the beat: set, finite coordinates within +-90 and +-180 that do not
 * both round to 0.00, and a valid city. */
bool hb_place_usable(const hb_place_t *place);

/* The whole URL. The location is added only when hb_place_usable() and it fits whole; *located says
 * whether it was. The length, or -1 (send nothing) when the id or the version is invalid or the
 * base does not fit. */
int hb_build_url(char *out, size_t size, const char *id, int major, int minor, int patch,
                 const hb_place_t *place, bool *located);

/* Whether a beat is due. Never while Wi-Fi is down. `wifi_edge` is a connect not yet answered by a
 * beat: due once HB_EDGE_GAP_MS have passed since the last attempt. Otherwise due when there has
 * been no attempt yet (last_ms 0) or `period_ms` has passed since the last one, whatever its
 * outcome: a failure waits for the next period. */
bool heartbeat_due(int64_t now_ms, int64_t last_ms, bool wifi_up, bool wifi_edge, uint32_t period_ms);

/* The next period from a random word: HB_PERIOD_MS +- HB_JITTER_MS. */
uint32_t heartbeat_period_ms(uint32_t r);

#ifdef __cplusplus
}
#endif
