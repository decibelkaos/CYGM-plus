/* The update service's rules: see update_rules.h. */
#include "update_rules.h"

#include <string.h>

#include "json_scan.h"

static bool is_digit(char c) { return c >= '0' && c <= '9'; }

/* One field: 1 to 3 digits. *p is moved past them. */
static bool field(const char **p, int *out)
{
    const char *s = *p;
    int v = 0, n = 0;
    while (is_digit(*s)) {
        if (++n > 3) return false;
        v = v * 10 + (*s - '0');
        s++;
    }
    if (n == 0) return false;
    *out = v;
    *p = s;
    return true;
}

bool upd_version_parse(const char *s, bool suffix, upd_ver_t *out)
{
    if (s == NULL || out == NULL) return false;
    upd_ver_t v;
    if (!field(&s, &v.major) || *s++ != '.' || !field(&s, &v.minor) || *s++ != '.' || !field(&s, &v.patch)) {
        return false;
    }
    if (*s != '\0' && !(suffix && *s == '.')) return false;
    *out = v;
    return true;
}

int upd_version_cmp(const upd_ver_t *a, const upd_ver_t *b)
{
    if (a->major != b->major) return a->major < b->major ? -1 : 1;
    if (a->minor != b->minor) return a->minor < b->minor ? -1 : 1;
    if (a->patch != b->patch) return a->patch < b->patch ? -1 : 1;
    return 0;
}

bool upd_url_ok(const char *url)
{
    if (url == NULL) return false;
    const size_t plen = sizeof(UPD_URL_PREFIX) - 1;
    size_t len = strnlen(url, UPD_URL_MAX);
    if (len >= UPD_URL_MAX || len <= plen || strncmp(url, UPD_URL_PREFIX, plen) != 0) return false;
    for (const char *p = url + plen; *p; p++) {
        char c = *p;
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || is_digit(c) || c == '-' || c == '_' ||
                  c == '.' || c == '/';
        if (!ok) return false;
    }
    return strstr(url, "..") == NULL;
}

bool upd_hex_sha(const char *hex, uint8_t out[UPD_SHA_BYTES])
{
    if (hex == NULL) return false;
    uint8_t tmp[UPD_SHA_BYTES];
    for (int i = 0; i < 2 * UPD_SHA_BYTES; i++) {
        char c = hex[i];
        int v;
        if (is_digit(c)) {
            v = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            v = c - 'a' + 10;
        } else {
            return false;   // also stops at the NUL
        }
        if (i % 2 == 0) {
            tmp[i / 2] = (uint8_t)(v << 4);
        } else {
            tmp[i / 2] |= (uint8_t)v;
        }
    }
    if (hex[2 * UPD_SHA_BYTES] != '\0') return false;
    memcpy(out, tmp, sizeof(tmp));
    return true;
}

/* Display text: 1 to size-1 printable ASCII characters. */
static bool printable(const char *s)
{
    if (s[0] == '\0') return false;
    for (; *s; s++) {
        if (*s < 0x20 || *s > 0x7E) return false;
    }
    return true;
}

/* A decimal byte count, 1 to UPD_VOICE_MAX, digits only. */
static bool byte_count(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    int n = 0;
    for (; *s; s++) {
        if (!is_digit(*s) || ++n > 8) return false;
        v = v * 10 + (uint32_t)(*s - '0');
    }
    if (n == 0 || v == 0 || v > UPD_VOICE_MAX) return false;
    *out = v;
    return true;
}

enum { K_VERSION, K_STAGE, K_DATE, K_FIRMWARE, K_VOICE_URL, K_VOICE_SIZE, K_VOICE_SHA, K_COUNT };

cygm_update_reason_t upd_manifest_parse(const char *body, size_t len, bool truncated, upd_manifest_t *out)
{
    if (body == NULL || out == NULL) return CYGM_UPD_R_MANIFEST_BAD;
    memset(out, 0, sizeof(*out));
    if (truncated || len >= UPD_MANIFEST_MAX) return CYGM_UPD_R_MANIFEST_BAD;

    char sha[2 * UPD_SHA_BYTES + 2];
    char size[12];
    json_pick_t p[K_COUNT] = {
        [K_VERSION] = {.path = "version", .out = out->version, .out_size = sizeof(out->version)},
        [K_STAGE] = {.path = "stage", .out = out->stage, .out_size = sizeof(out->stage)},
        [K_DATE] = {.path = "date", .out = out->date, .out_size = sizeof(out->date)},
        [K_FIRMWARE] = {.path = "firmware_url", .out = out->firmware_url, .out_size = sizeof(out->firmware_url)},
        [K_VOICE_URL] = {.path = "voice_url", .out = out->voice_url, .out_size = sizeof(out->voice_url)},
        [K_VOICE_SIZE] = {.path = "voice_size", .out = size, .out_size = sizeof(size)},
        [K_VOICE_SHA] = {.path = "voice_sha256", .out = sha, .out_size = sizeof(sha)},
    };
    json_scan_t scan;
    json_scan_init(&scan, p, K_COUNT);
    json_scan_feed(&scan, body, len);

    cygm_update_reason_t r = CYGM_UPD_R_MANIFEST_BAD;
    if (!json_scan_complete(&scan)) goto bad;
    if (p[K_VERSION].type != JSON_SCAN_STRING || p[K_VERSION].truncated ||
        !upd_version_parse(out->version, false, &out->ver)) {
        goto bad;
    }
    for (int k = K_STAGE; k <= K_DATE; k++) {
        if (p[k].type == JSON_SCAN_NONE) continue;
        if (p[k].type != JSON_SCAN_STRING || p[k].truncated || !printable(p[k].out)) goto bad;
    }
    if (p[K_FIRMWARE].type != JSON_SCAN_STRING) goto bad;

    int voice_keys = (p[K_VOICE_URL].type != JSON_SCAN_NONE) + (p[K_VOICE_SIZE].type != JSON_SCAN_NONE) +
                     (p[K_VOICE_SHA].type != JSON_SCAN_NONE);
    if (voice_keys != 0 && voice_keys != 3) goto bad;
    if (voice_keys == 3) {
        if (p[K_VOICE_URL].type != JSON_SCAN_STRING || p[K_VOICE_SIZE].type != JSON_SCAN_NUMBER ||
            p[K_VOICE_SIZE].truncated || !byte_count(size, &out->voice_size) ||
            p[K_VOICE_SHA].type != JSON_SCAN_STRING || p[K_VOICE_SHA].truncated ||
            !upd_hex_sha(sha, out->voice_sha)) {
            goto bad;
        }
        out->has_voice = true;
    }

    r = CYGM_UPD_R_URL_REFUSED;
    if (p[K_FIRMWARE].truncated || !upd_url_ok(out->firmware_url)) goto bad;
    if (out->has_voice && (p[K_VOICE_URL].truncated || !upd_url_ok(out->voice_url))) goto bad;
    return CYGM_UPD_R_NONE;

bad:
    memset(out, 0, sizeof(*out));
    return r;
}

int upd_pick_offer(const upd_ver_t *running, const upd_manifest_t *pub, const upd_manifest_t *beta)
{
    int best = -1;
    const upd_ver_t *best_ver = running;
    if (pub && upd_version_cmp(&pub->ver, best_ver) > 0) {
        best = 0;
        best_ver = &pub->ver;
    }
    if (beta && upd_version_cmp(&beta->ver, best_ver) > 0) best = 1;
    return best;
}

cygm_update_state_t upd_check_end(int offer, cygm_update_reason_t pub, cygm_update_reason_t beta,
                                  cygm_update_reason_t *reason)
{
    *reason = CYGM_UPD_R_NONE;
    if (offer >= 0) return CYGM_UPD_AVAILABLE;
    if (pub != CYGM_UPD_R_NONE || beta != CYGM_UPD_R_NONE) {
        *reason = pub != CYGM_UPD_R_NONE ? pub : beta;
        return CYGM_UPD_FAILED;
    }
    return CYGM_UPD_UP_TO_DATE;
}

static bool running_state(uint8_t s)
{
    return s == CYGM_UPD_CHECKING || s == CYGM_UPD_DOWNLOADING || s == CYGM_UPD_WRITING_VOICE ||
           s == CYGM_UPD_READY;
}

bool upd_check_accepted(uint8_t state) { return state <= CYGM_UPD_FAILED && !running_state(state); }

cygm_update_reason_t upd_check_guard(const upd_guard_in_t *in)
{
    if (!in->wifi_up) return CYGM_UPD_R_NO_NETWORK;
    if (!in->time_valid) return CYGM_UPD_R_NO_TIME;
    return CYGM_UPD_R_NONE;
}

upd_install_t upd_install_decide(const upd_guard_in_t *in, cygm_update_reason_t *reason)
{
    *reason = CYGM_UPD_R_NONE;
    if (in->state != CYGM_UPD_AVAILABLE) return UPD_INSTALL_NO_OFFER;
    if (in->alarm_active || in->op_running || in->rollback_pending) {
        *reason = CYGM_UPD_R_BUSY;
    } else if (!in->time_valid) {
        *reason = CYGM_UPD_R_NO_TIME;
    } else if (!in->wifi_up) {
        *reason = CYGM_UPD_R_NO_NETWORK;
    }
    return *reason == CYGM_UPD_R_NONE ? UPD_INSTALL_START : UPD_INSTALL_REFUSED;
}

bool upd_cancel_accepted(uint8_t state) { return state == CYGM_UPD_AVAILABLE; }

bool upd_transition_ok(uint8_t from, uint8_t to)
{
    switch (from) {
    case CYGM_UPD_IDLE:
    case CYGM_UPD_UP_TO_DATE:
        return to == CYGM_UPD_CHECKING;
    case CYGM_UPD_FAILED:
        // An install refused by its guards also ends here, from AVAILABLE; FAILED itself only checks again.
        return to == CYGM_UPD_CHECKING;
    case CYGM_UPD_CHECKING:
        return to == CYGM_UPD_UP_TO_DATE || to == CYGM_UPD_AVAILABLE || to == CYGM_UPD_FAILED;
    case CYGM_UPD_AVAILABLE:
        return to == CYGM_UPD_CHECKING || to == CYGM_UPD_DOWNLOADING || to == CYGM_UPD_IDLE ||
               to == CYGM_UPD_FAILED;
    case CYGM_UPD_DOWNLOADING:
        return to == CYGM_UPD_DOWNLOADING || to == CYGM_UPD_WRITING_VOICE || to == CYGM_UPD_READY ||
               to == CYGM_UPD_FAILED;
    case CYGM_UPD_WRITING_VOICE:
        return to == CYGM_UPD_WRITING_VOICE || to == CYGM_UPD_READY || to == CYGM_UPD_FAILED;
    case CYGM_UPD_READY:
    default:
        return false;
    }
}

upd_auto_t upd_auto_decide(const upd_auto_in_t *in)
{
    if (in->next_ms == 0 || in->now_ms < in->next_ms) return UPD_AUTO_WAIT;
    if (in->state == CYGM_UPD_AVAILABLE || running_state(in->state)) return UPD_AUTO_SKIP;
    if (!in->wifi_up || !in->time_valid || in->alarm_active) return UPD_AUTO_WAIT;
    return UPD_AUTO_RUN;
}

int64_t upd_auto_next(int64_t now_ms, bool ok) { return now_ms + (ok ? UPD_PERIOD_MS : UPD_RETRY_MS); }

upd_selftest_t upd_selftest(bool pending, bool fetch_ok, int64_t uptime_ms)
{
    if (!pending) return UPD_ST_NONE;
    if (uptime_ms >= UPD_SELFTEST_LIMIT_MS) return UPD_ST_EXPIRED;
    if (fetch_ok || uptime_ms >= UPD_SELFTEST_UPTIME_MS) return UPD_ST_MARK;
    return UPD_ST_WAIT;
}

uint8_t upd_percent(uint64_t done, uint64_t total)
{
    if (total == 0) return 0;
    if (done >= total) return 100;
    return (uint8_t)(done * 100u / total);
}

bool upd_app_length_ok(int64_t len, uint32_t slot_size) { return len > 0 && len <= (int64_t)slot_size; }

/* A decimal number of at most 10 digits that fits 32 bits; *p is moved past it. */
static bool number_u32(const char **p, uint32_t *out)
{
    const char *s = *p;
    uint64_t v = 0;
    int n = 0;
    while (is_digit(*s)) {
        if (++n > 10) return false;
        v = v * 10 + (uint64_t)(*s - '0');
        s++;
    }
    if (n == 0 || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    *p = s;
    return true;
}

bool upd_content_range_ok(const char *value, uint32_t offset, uint32_t total)
{
    if (value == NULL || total == 0 || offset >= total || strncmp(value, "bytes ", 6) != 0) return false;
    const char *s = value + 6;
    uint32_t first, last, whole;
    if (!number_u32(&s, &first) || *s++ != '-' || !number_u32(&s, &last) || *s++ != '/' ||
        !number_u32(&s, &whole) || *s != '\0') {
        return false;
    }
    return first == offset && last == total - 1 && whole == total;
}

cygm_update_reason_t upd_image_check(const char *new_project, const char *new_version, const char *run_project,
                                     const upd_ver_t *running)
{
    if (new_project == NULL || new_version == NULL || run_project == NULL || running == NULL) {
        return CYGM_UPD_R_IMAGE_BAD;
    }
    if (run_project[0] == '\0' || strcmp(new_project, run_project) != 0) return CYGM_UPD_R_IMAGE_BAD;
    upd_ver_t v;
    if (!upd_version_parse(new_version, true, &v) || upd_version_cmp(&v, running) <= 0) return CYGM_UPD_R_IMAGE_BAD;
    return CYGM_UPD_R_NONE;
}

const char *upd_state_name(uint8_t state)
{
    static const char *const n[] = {"idle", "checking", "up_to_date", "available", "downloading", "writing_voice",
                                    "ready", "failed"};
    _Static_assert(sizeof(n) / sizeof(n[0]) == CYGM_UPD_FAILED + 1, "a name for every state");
    return state < sizeof(n) / sizeof(n[0]) ? n[state] : "?";
}

const char *upd_reason_name(uint8_t reason)
{
    static const char *const n[] = {"none", "no_network", "no_time", "busy", "manifest", "manifest_bad",
                                    "url_refused", "download", "image_bad", "voice", "flash", "memory"};
    _Static_assert(sizeof(n) / sizeof(n[0]) == CYGM_UPD_R_MEMORY + 1, "a name for every reason");
    return reason < sizeof(n) / sizeof(n[0]) ? n[reason] : "?";
}
