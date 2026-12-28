/* Pure decisions of the operations service: see ops_rules.h. */
#include "ops_rules.h"

#include <string.h>

#include "cygm_model.h"

void ops_wipe(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

/* ---------------- reasons ---------------- */

bool ops_err_is_transport(int err)
{
    return (err >= OPS_E_HTTP_BASE && err < OPS_E_HTTP_BASE + 0x100) ||
           (err >= OPS_E_TLS_BASE && err < OPS_E_TLS_BASE + 0x100);
}

ops_net_class_t ops_net_class(int err, int tls_last, int tls_flags)
{
    if (err == OPS_E_OK) return OPS_NET_NONE;
    // A certificate the device refused sets the verify flags; any other handshake failure
    // (an interrupted or refused negotiation) records the handshake error.
    if (tls_flags != 0 || tls_last == OPS_E_TLS_HANDSHAKE) return OPS_NET_TLS;
    if (tls_last == OPS_E_TLS_CONN_TIMEOUT || tls_last == OPS_E_TLS_HS_TIMEOUT || err == OPS_E_HTTP_EAGAIN ||
        err == OPS_E_HTTP_READ_TIMEOUT || err == OPS_E_TIMEOUT) {
        return OPS_NET_TIMEOUT;
    }
    return OPS_NET_CONNECT;
}

bool ops_err_is_rejection(int err)
{
    return err == OPS_E_INVALID_STATE ||      // credentials or token refused
           err == OPS_E_NOT_ALLOWED ||        // the account needs a step in the vendor's app
           err == OPS_E_INVALID_ARG ||        // a stored address or token that cannot be used
           err == OPS_E_INVALID_RESPONSE;     // the address answers, but is not the service
}

uint16_t ops_src_reason(int err, ops_net_class_t cls)
{
    if (err == OPS_E_OK) return CYGM_R_NONE;
    if (ops_err_is_transport(err)) {
        if (cls == OPS_NET_TLS) return CYGM_R_SRC_TLS;
        if (cls == OPS_NET_TIMEOUT || err == OPS_E_HTTP_EAGAIN || err == OPS_E_HTTP_READ_TIMEOUT) {
            return CYGM_R_SRC_TIMEOUT;
        }
        return CYGM_R_SRC_UNREACHABLE;
    }
    switch (err) {
    case OPS_E_INVALID_STATE:
    case OPS_E_NOT_SUPPORTED:     // a 401 the HTTP client could not answer
        return CYGM_R_SRC_REJECTED;
    case OPS_E_NOT_ALLOWED:       return CYGM_R_SRC_ACCOUNT_STEP;
    case OPS_E_INVALID_VERSION:   return CYGM_R_SRC_VERSION;
    case OPS_E_NOT_FOUND:         return CYGM_R_SRC_NO_FOLLOWER;
    case OPS_E_NO_MEM:            return CYGM_R_SRC_LOW_MEMORY;
    case OPS_E_TIMEOUT:           return CYGM_R_SRC_TIMEOUT;
    case OPS_E_NOT_FINISHED:      return CYGM_R_CLOCK_UNSET;
    case OPS_E_INVALID_ARG:
    case OPS_E_INVALID_SIZE:
    case OPS_E_INVALID_RESPONSE:  return CYGM_R_BAD_INPUT;
    default:
        // The service answered with an error of its own (a 5xx, a lockout, a reply that would
        // not parse).
        return CYGM_R_SRC_SERVICE_ERROR;
    }
}

uint16_t ops_wifi_reason(const ops_attempt_t *a, bool internet)
{
    if (a->got_ip) return internet ? CYGM_R_NONE : CYGM_R_WIFI_NO_INTERNET;
    switch (a->disc_reason) {
    case OPS_WR_AUTH_FAIL:
    case OPS_WR_4WAY_HANDSHAKE_TIMEOUT:
    case OPS_WR_HANDSHAKE_TIMEOUT:
        return CYGM_R_WIFI_WRONG_PASSWORD;
    case OPS_WR_NO_AP_FOUND:
    case OPS_WR_NO_AP_COMPATIBLE:
    case OPS_WR_NO_AP_AUTHMODE:
        return CYGM_R_WIFI_NOT_FOUND;
    default:
        break;
    }
    return a->associated ? CYGM_R_WIFI_NO_IP : CYGM_R_WIFI_TIMEOUT;
}

/* ---------------- automatic sign-in hold ---------------- */

void ops_hold_note(ops_hold_t *h, int err, int64_t now_ms)
{
    if (err == OPS_E_OK) {
        h->held = false;
    } else if (ops_err_is_rejection(err)) {
        h->held = true;
        h->until_ms = now_ms + OPS_AUTH_HOLD_MS;
    }
}

bool ops_hold_allows_auto(const ops_hold_t *h, int64_t now_ms)
{
    return !h->held || now_ms >= h->until_ms;
}

void ops_hold_clear(ops_hold_t *h) { h->held = false; }

/* ---------------- ladder ---------------- */

uint32_t ops_backoff_ms(uint32_t failures, uint32_t rnd)
{
    if (failures == 0) return 0;
    uint32_t base = OPS_BACKOFF_FIRST_MS;
    for (uint32_t i = 1; i < failures && base < OPS_BACKOFF_MAX_MS; i++) base *= 2;
    if (base > OPS_BACKOFF_MAX_MS) base = OPS_BACKOFF_MAX_MS;
    int32_t pct = (int32_t)(rnd % 41u) - 20;
    return (uint32_t)((int64_t)base * (100 + pct) / 100);
}

int ops_backoff_pick(uint32_t failures, int n)
{
    if (n <= 1 || failures < OPS_PREFERRED_TRIES) return 0;
    return (int)((failures - OPS_PREFERRED_TRIES + 1) % (uint32_t)n);
}

/* ---------------- saved networks ---------------- */

static bool used(const ops_wnet_t *e) { return e->ssid[0] != '\0'; }

int ops_wl_find(const ops_wlist_t *l, const char *ssid)
{
    if (ssid == NULL || ssid[0] == '\0') return -1;
    for (int i = 0; i < OPS_WIFI_MAX; i++) {
        if (used(&l->net[i]) && strncmp(l->net[i].ssid, ssid, OPS_SSID_LEN) == 0) return i;
    }
    return -1;
}

int ops_wl_count(const ops_wlist_t *l)
{
    int n = 0;
    for (int i = 0; i < OPS_WIFI_MAX; i++) n += used(&l->net[i]);
    return n;
}

/* Used slots in priority order (ties by slot). Returns the count. */
static int sorted_slots(const ops_wlist_t *l, uint8_t out[OPS_WIFI_MAX])
{
    int n = 0;
    for (int i = 0; i < OPS_WIFI_MAX; i++) {
        if (!used(&l->net[i])) continue;
        int j = n++;
        while (j > 0 && l->net[out[j - 1]].priority > l->net[i].priority) {
            out[j] = out[j - 1];
            j--;
        }
        out[j] = (uint8_t)i;
    }
    return n;
}

void ops_wl_normalize(ops_wlist_t *l)
{
    uint8_t s[OPS_WIFI_MAX];
    int n = sorted_slots(l, s);
    for (int k = 0; k < n; k++) l->net[s[k]].priority = (uint8_t)k;
}

int ops_wl_upsert(ops_wlist_t *l, const char *ssid, const char *pass)
{
    if (ssid == NULL || ssid[0] == '\0' || strlen(ssid) >= OPS_SSID_LEN) return -1;
    ops_wl_normalize(l);
    int i = ops_wl_find(l, ssid);
    if (i < 0) {
        for (int k = 0; k < OPS_WIFI_MAX && i < 0; k++) {
            if (!used(&l->net[k])) i = k;
        }
        if (i < 0) {
            // Full: the network tried last makes room for the one that just worked.
            uint8_t s[OPS_WIFI_MAX];
            int n = sorted_slots(l, s);
            i = s[n - 1];
            ops_wipe(&l->net[i], sizeof(l->net[i]));
        }
        memset(&l->net[i], 0, sizeof(l->net[i]));
        memcpy(l->net[i].ssid, ssid, strlen(ssid));
        l->net[i].flags = OPS_WIFI_F_AUTO_JOIN;
        l->net[i].priority = 0xFF;
    }
    ops_wipe(l->net[i].pass, sizeof(l->net[i].pass));
    if (pass != NULL) {
        size_t n = strlen(pass);
        if (n >= OPS_PASS_LEN) n = OPS_PASS_LEN - 1;
        memcpy(l->net[i].pass, pass, n);
    }
    ops_wl_normalize(l);
    return i;
}

bool ops_wl_forget(ops_wlist_t *l, const char *ssid)
{
    int i = ops_wl_find(l, ssid);
    if (i < 0) return false;
    ops_wipe(&l->net[i], sizeof(l->net[i]));
    ops_wl_normalize(l);
    return true;
}

bool ops_wl_set_priority(ops_wlist_t *l, const char *ssid, uint8_t priority)
{
    int t = ops_wl_find(l, ssid);
    if (t < 0) return false;
    uint8_t s[OPS_WIFI_MAX], rest[OPS_WIFI_MAX];
    int n = sorted_slots(l, s), m = 0;
    for (int k = 0; k < n; k++) {
        if (s[k] != t) rest[m++] = s[k];
    }
    int pos = priority < m ? priority : m;   // m == n - 1: the last place
    uint8_t p = 0;
    for (int k = 0; k <= m; k++) {
        if (k == pos) l->net[t].priority = p++;
        if (k < m) l->net[rest[k]].priority = p++;
    }
    return true;
}

int ops_wl_order(const ops_wlist_t *l, const char *last_good, uint8_t order[OPS_WIFI_MAX])
{
    uint8_t s[OPS_WIFI_MAX];
    int n = sorted_slots(l, s), m = 0;
    int first = ops_wl_find(l, last_good);
    if (first >= 0) order[m++] = (uint8_t)first;
    for (int k = 0; k < n; k++) {
        if (s[k] != first) order[m++] = s[k];
    }
    return m;
}

/* ---------------- scan ---------------- */

size_t ops_scan_collapse(const ops_scan_in_t *in, size_t n, const ops_wlist_t *saved, cygm_ap_t *out, size_t max)
{
    if (n > OPS_SCAN_IN_MAX) n = OPS_SCAN_IN_MAX;
    if (max > OPS_SCAN_MAX) max = OPS_SCAN_MAX;
    // Strongest first, so the first copy of a name kept is its strongest access point.
    uint8_t idx[OPS_SCAN_IN_MAX];
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        size_t j = k++;
        while (j > 0 && in[idx[j - 1]].rssi < in[i].rssi) {
            idx[j] = idx[j - 1];
            j--;
        }
        idx[j] = (uint8_t)i;
    }
    size_t m = 0;
    for (size_t a = 0; a < k && m < max; a++) {
        const ops_scan_in_t *r = &in[idx[a]];
        size_t len = strnlen(r->ssid, OPS_SSID_LEN);
        if (len == 0 || len >= OPS_SSID_LEN) continue;   // hidden, or not a terminated name
        bool dup = false;
        for (size_t b = 0; b < m && !dup; b++) dup = strcmp(out[b].ssid, r->ssid) == 0;
        if (dup) continue;
        memset(&out[m], 0, sizeof(out[m]));
        memcpy(out[m].ssid, r->ssid, len);
        out[m].rssi = r->rssi;
        out[m].auth = r->auth;
        out[m].saved = saved != NULL && ops_wl_find(saved, r->ssid) >= 0;
        m++;
    }
    return m;
}

/* ---------------- join ---------------- */

ops_join_result_t ops_join_run(const ops_join_ops_t *ops, const char *ssid, const char *pass, bool hidden)
{
    ops_join_result_t r = {false, false, CYGM_R_NONE};
    ops_attempt_t a;
    memset(&a, 0, sizeof(a));
    ops->attempt(ops->ctx, ssid, pass, hidden, &a);
    if (!a.got_ip) {
        r.reason = ops_wifi_reason(&a, false);
        ops->rejoin_previous(ops->ctx);
        return r;
    }
    r.connected = true;
    r.saved = ops->save(ops->ctx, ssid, pass);
    r.reason = ops_wifi_reason(&a, ops->internet(ops->ctx));
    // Connected but not kept: the user must not read "saved" (the shipped firmware's silent loss).
    if (!r.saved) r.reason = CYGM_R_STORAGE;
    return r;
}

/* ---------------- account, reset ---------------- */

/* The last dot-separated label of [s, e) when it is 2-6 letters (".com", ".co"), else "". */
static void tld_of(const char *s, const char *e, char *out, size_t n)
{
    out[0] = '\0';
    const char *dot = NULL;
    for (const char *p = s; p < e; p++) {
        if (*p == '.') dot = p;
    }
    if (dot == NULL) return;
    size_t len = (size_t)(e - dot - 1);
    if (len < 2 || len > 6) return;
    for (const char *p = dot + 1; p < e; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))) return;
    }
    if (len + 2 > n) return;
    memcpy(out, dot, len + 1);
    out[len + 1] = '\0';
}

static void append(char *out, size_t n, const char *s, size_t len)
{
    size_t have = strlen(out);
    if (have + 1 >= n) return;
    if (len > n - have - 1) len = n - have - 1;
    memcpy(out + have, s, len);
    out[have + len] = '\0';
}

void ops_mask_account(const char *in, char *out, size_t n)
{
    if (out == NULL || n == 0) return;
    out[0] = '\0';
    if (in == NULL || in[0] == '\0') return;
    char tld[8];
    const char *scheme = strstr(in, "://");
    if (scheme != NULL) {
        const char *host = scheme + 3;
        const char *end = host;
        while (*end && *end != '/' && *end != ':' && *end != '?') end++;
        append(out, n, in, (size_t)(host - in));
        if (end > host) {
            append(out, n, host, 1);
            append(out, n, "***", 3);
            tld_of(host, end, tld, sizeof(tld));
            append(out, n, tld, strlen(tld));
        }
        return;
    }
    const char *at = strchr(in, '@');
    append(out, n, in, 1);
    append(out, n, "***", 3);
    if (at != NULL && at[1] != '\0') {
        const char *dom = at + 1;
        append(out, n, "@", 1);
        append(out, n, dom, 1);
        append(out, n, "***", 3);
        tld_of(dom, dom + strlen(dom), tld, sizeof(tld));
        append(out, n, tld, strlen(tld));
    }
}

bool ops_reset_erases(cygm_reset_level_t level, const char *key)
{
    if (key == NULL) return false;
    bool wifi = strncmp(key, "wifi_", 5) == 0 || strcmp(key, "last_wifi") == 0;
    bool source = strcmp(key, "cgm_type") == 0 || strncmp(key, "dex_", 4) == 0 ||
                  strncmp(key, "libre_", 6) == 0 || strncmp(key, "ns_", 3) == 0;
    bool identity = strcmp(key, "dev_id") == 0 || strcmp(key, "schema") == 0;
    bool progress = strcmp(key, "disclaim_ok") == 0 || strcmp(key, "setup_step") == 0 ||
                    strcmp(key, "welcome_done") == 0 || strcmp(key, "seen_ver") == 0;
    switch (level) {
    case CYGM_RESET_SETTINGS:          return !(wifi || source || identity || progress);
    case CYGM_RESET_SIGNOUT_NETWORKS:  return wifi || source;
    case CYGM_RESET_EVERYTHING:        return true;
    }
    return false;
}

/* ---------------- settings the network task applies ---------------- */

ops_settings_delta_t ops_settings_delta(const char *applied_zone, int applied_wx_min, const char *cached_zone,
                                        int cached_wx_min)
{
    ops_settings_delta_t d = {false, false};
    if (cached_zone != NULL && cached_zone[0] != '\0') {
        d.zone = applied_zone == NULL || strcmp(applied_zone, cached_zone) != 0;
    }
    d.weather = cached_wx_min >= 5 && cached_wx_min <= 90 && cached_wx_min != applied_wx_min;
    return d;
}

/* ---------------- notices ---------------- */

uint8_t ops_skip_count(uint8_t count, bool skipped)
{
    if (!skipped) return 0;
    return count < 255 ? (uint8_t)(count + 1) : count;
}

uint32_t ops_faults_apply(uint32_t faults, const ops_fault_in_t *in)
{
    faults &= ~(uint32_t)(CYGM_FAULT_MEM_SKIP | CYGM_FAULT_CLOCK_UNSET | CYGM_FAULT_STORAGE);
    if (in->mem_skips >= OPS_MEM_SKIP_FAULT) faults |= CYGM_FAULT_MEM_SKIP;
    if (!in->clock_set) faults |= CYGM_FAULT_CLOCK_UNSET;
    if (in->ops_storage_failed || in->settings_failed) faults |= CYGM_FAULT_STORAGE;
    return faults;
}

/* ---------------- console arguments ---------------- */

char *ops_split_word(char *s, char **rest)
{
    static char empty[1];
    *rest = empty;
    if (s == NULL) return NULL;
    while (*s == ' ') s++;
    if (*s == '\0') return NULL;
    char *word = s;
    while (*s && *s != ' ') s++;
    if (*s) {
        *s++ = '\0';
        while (*s == ' ') s++;
    }
    *rest = s;
    return word;
}
