/*
 * The firmware update service's rules, pure (no IDF) and host-tested in tests/host/test_update_rules.c:
 * the manifest, version order, the URL rule, the command guards, the state machine, the automatic
 * schedule, the rollback self-test and the download checks. The service is core_update.c; the HTTP,
 * flash and hash work is net/ota_client.c.
 *
 * The manifest (owned by CYGM+, published by tools/publish_plus.py), ASCII, flat, under 384 bytes:
 *   {"version":"2.0.16","stage":"Beta","date":"2026-11-08",
 *    "firmware_url":"https://cygm.me/firmware/plus/v2.0.16/cygm-plus-app.bin",
 *    "voice_url":"https://cygm.me/firmware/plus/v2.0.16/voice-bank.bin",
 *    "voice_size":628190,"voice_sha256":"<64 lowercase hex>"}
 * version and firmware_url are required; the three voice keys come together or not at all; stage and
 * date are display only; unknown keys are ignored.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_update.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UPD_URL_PREFIX        "https://cygm.me/firmware/plus/"
#define UPD_PUBLIC_URL        UPD_URL_PREFIX "version.json"
#define UPD_BETA_URL          UPD_URL_PREFIX "beta/channel.json"
#define UPD_MANIFEST_MAX      1024        /* the fetch buffer; a document that fills it is MANIFEST_BAD */
#define UPD_URL_MAX           128         /* a URL is shorter than this */
#define UPD_VOICE_MAX         0x200000u   /* the voice partition */
#define UPD_SHA_BYTES         32

#define UPD_FIRST_DELAY_MS    (90LL * 1000)              /* after the boot's first good glucose fetch */
#define UPD_PERIOD_MS         (24LL * 3600 * 1000)       /* then once a day */
#define UPD_RETRY_MS          (60LL * 60 * 1000)         /* after an automatic check that failed */
#define UPD_SELFTEST_UPTIME_MS (120LL * 1000)            /* a new image is kept once it has run this long */
#define UPD_SELFTEST_LIMIT_MS (10LL * 60 * 1000)         /* and never confirmed from here on */

typedef struct {
    int major, minor, patch;
} upd_ver_t;

/* "M.m.p", each field 1 to 3 digits. With `suffix`, a '.' and anything after it may follow (the app
 * descriptor's "2.0.16.2026-11-08.Beta"); without it nothing may. */
bool upd_version_parse(const char *s, bool suffix, upd_ver_t *out);

/* <0, 0, >0 as a is older than, the same as, newer than b. */
int upd_version_cmp(const upd_ver_t *a, const upd_ver_t *b);

/* A URL the service may fetch: UPD_URL_PREFIX, then 1 or more of A-Z a-z 0-9 - _ . /, no "..",
 * shorter than UPD_URL_MAX. Percent signs, queries, fragments and backslashes are refused, so no
 * encoding can carry a ".." past the check (the server resolves one before it looks at the path). */
bool upd_url_ok(const char *url);

typedef struct {
    char      version[16];
    upd_ver_t ver;
    char      stage[12];
    char      date[12];
    char      firmware_url[UPD_URL_MAX];
    bool      has_voice;
    char      voice_url[UPD_URL_MAX];
    uint32_t  voice_size;
    uint8_t   voice_sha[UPD_SHA_BYTES];
} upd_manifest_t;

/* `len` bytes of a manifest; `truncated` when the body did not fit the fetch buffer. Returns
 * CYGM_UPD_R_NONE with *out filled; CYGM_UPD_R_MANIFEST_BAD for a truncated or malformed document, a
 * missing or unparsable version, a missing firmware_url, a known key of the wrong type, a stage or
 * date that is not 1-11 printable ASCII characters, or an incomplete or invalid voice set;
 * CYGM_UPD_R_URL_REFUSED when either URL fails upd_url_ok() (one longer than the buffer included). */
cygm_update_reason_t upd_manifest_parse(const char *body, size_t len, bool truncated, upd_manifest_t *out);

/* 64 lowercase hex characters to 32 bytes. */
bool upd_hex_sha(const char *hex, uint8_t out[UPD_SHA_BYTES]);

/* The offer from a check: 0 the public manifest, 1 the beta one, -1 none. A manifest is NULL when
 * it was not read. The newer of the two wins if it is newer than `running`; a tie goes to public. */
int upd_pick_offer(const upd_ver_t *running, const upd_manifest_t *pub, const upd_manifest_t *beta);

/* A check's end state: AVAILABLE with an offer; else FAILED with the public manifest's reason, then the
 * beta one's (*reason set); else UP_TO_DATE. A reason is CYGM_UPD_R_NONE for a manifest read and parsed,
 * or one not asked for. */
cygm_update_state_t upd_check_end(int offer, cygm_update_reason_t pub, cygm_update_reason_t beta,
                                  cygm_update_reason_t *reason);

/* What the guards look at, taken when the command arrives. */
typedef struct {
    uint8_t state;            /* cygm_update_state_t */
    bool alarm_active;        /* an alarm up or sounding */
    bool op_running;          /* a sign-in or a reset */
    bool time_valid;
    bool wifi_up;
    bool rollback_pending;    /* this image is not yet confirmed: the IDF refuses to write the other slot */
} upd_guard_in_t;

/* cygm_update_check(): refused (false, nothing changes) while a check or an install runs. */
bool upd_check_accepted(uint8_t state);

/* Before a check's fetch: NONE, NO_NETWORK (Wi-Fi down) or NO_TIME (clock unset). */
cygm_update_reason_t upd_check_guard(const upd_guard_in_t *in);

typedef enum {
    UPD_INSTALL_START = 0,    /* accepted: the download begins */
    UPD_INSTALL_NO_OFFER,     /* refused, nothing changes: not AVAILABLE (an install already running included) */
    UPD_INSTALL_REFUSED,      /* refused: FAILED with *reason (BUSY, NO_TIME or NO_NETWORK) */
} upd_install_t;

/* cygm_update_install()'s decision. Order: no offer; an alarm, a sign-in or reset, an unconfirmed
 * image (BUSY); the clock (NO_TIME); Wi-Fi (NO_NETWORK). */
upd_install_t upd_install_decide(const upd_guard_in_t *in, cygm_update_reason_t *reason);

/* cygm_update_cancel(): only an offer can be dropped. */
bool upd_cancel_accepted(uint8_t state);

/* The service's legal state changes; anything else is a bug the service refuses to apply. A state may
 * "change" to itself only in DOWNLOADING and WRITING_VOICE (the percent). */
bool upd_transition_ok(uint8_t from, uint8_t to);

/* The automatic check. next_ms 0: not scheduled (no good glucose fetch yet this boot). */
typedef struct {
    int64_t now_ms;
    int64_t next_ms;
    uint8_t state;
    bool wifi_up;
    bool time_valid;
    bool alarm_active;
} upd_auto_in_t;

typedef enum {
    UPD_AUTO_WAIT = 0,        /* not due, or due and held by Wi-Fi, the clock or an alarm: ask again next pass */
    UPD_AUTO_RUN,             /* check now (public manifest only) */
    UPD_AUTO_SKIP,            /* due, but an offer is waiting or a check or an install runs: start the period again */
} upd_auto_t;

upd_auto_t upd_auto_decide(const upd_auto_in_t *in);

/* When the next automatic check is due after one at now_ms that ended ok (or not). */
int64_t upd_auto_next(int64_t now_ms, bool ok);

/* The rollback self-test of an image booted for the first time. */
typedef enum {
    UPD_ST_NONE = 0,          /* nothing pending */
    UPD_ST_WAIT,              /* not yet */
    UPD_ST_MARK,              /* passed: mark the image valid */
    UPD_ST_EXPIRED,           /* 10 minutes passed unconfirmed: do nothing, the next reset rolls back */
} upd_selftest_t;

/* MARK once a glucose or weather fetch succeeded or UPD_SELFTEST_UPTIME_MS of uptime passed, if that
 * is before UPD_SELFTEST_LIMIT_MS. */
upd_selftest_t upd_selftest(bool pending, bool fetch_ok, int64_t uptime_ms);

/* Percent of done over total, 0..100, rounded down; 0 for a total of 0. */
uint8_t upd_percent(uint64_t done, uint64_t total);

/* A first response's Content-Length for the app image: 1 byte up to the target slot. */
bool upd_app_length_ok(int64_t len, uint32_t slot_size);

/* A resumed response: the Content-Range value must be "bytes <offset>-<total-1>/<total>". */
bool upd_content_range_ok(const char *value, uint32_t offset, uint32_t total);

/* The written image's descriptor against the running one: the same project name and a version that
 * parses (descriptor form, upd_version_parse with suffix) strictly newer than `running`. NONE or
 * IMAGE_BAD. */
cygm_update_reason_t upd_image_check(const char *new_project, const char *new_version, const char *run_project,
                                     const upd_ver_t *running);

/* Console names: "idle", "checking", ... and "none", "no_network", ...; "?" past the table. */
const char *upd_state_name(uint8_t state);
const char *upd_reason_name(uint8_t reason);

#ifdef __cplusplus
}
#endif
