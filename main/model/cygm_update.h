/*
 * The firmware update service (W8): a new image from https://cygm.me/firmware/plus/, pulled by
 * the UI like every other core service (spec D.11).
 *
 * Rules, all of them load-bearing:
 *  - Pure C data. No LVGL, no FreeRTOS handles. The UI polls cygm_update_status() on its timer and
 *    never receives a callback.
 *  - Commands return at once. The core checks and installs on its own tasks and reports here.
 *  - The automatic check reads only the public manifest. The beta manifest is read only by a
 *    manual check with beta = true (the owner's rule: a beta is found, never pushed).
 *  - An install is always the user's action (the "Ask me" default). The core refuses it while an
 *    alarm is active or sounding, while a sign-in or reset is running, or without a valid clock.
 *  - This file is a contract, changed only on purpose; two tracks build against it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CYGM_UPD_IDLE = 0,          /* no check has completed yet, or the offer was cancelled */
    CYGM_UPD_CHECKING,          /* a manifest is being fetched */
    CYGM_UPD_UP_TO_DATE,        /* the last check found nothing newer; checked_at says when */
    CYGM_UPD_AVAILABLE,         /* a newer image is offered: version, stage, date, channel */
    CYGM_UPD_DOWNLOADING,       /* the app image: percent valid */
    CYGM_UPD_WRITING_VOICE,     /* the voice bank: percent valid */
    CYGM_UPD_READY,             /* written and verified; the unit restarts within a few seconds */
    CYGM_UPD_FAILED,            /* reason valid; the next check clears it */
} cygm_update_state_t;

typedef enum {                  /* append-only */
    CYGM_UPD_R_NONE = 0,
    CYGM_UPD_R_NO_NETWORK,      /* Wi-Fi down or the network lock not obtained */
    CYGM_UPD_R_NO_TIME,         /* clock not set, so TLS cannot check a certificate */
    CYGM_UPD_R_BUSY,            /* alarm active, a sign-in or reset running, or an update already running */
    CYGM_UPD_R_MANIFEST,        /* the manifest could not be fetched (not HTTP 200, timeout, TLS) */
    CYGM_UPD_R_MANIFEST_BAD,    /* fetched but not understood, or over the size limit */
    CYGM_UPD_R_URL_REFUSED,     /* a URL outside https://cygm.me/firmware/plus/ or containing ".." */
    CYGM_UPD_R_DOWNLOAD,        /* the image download failed after its retries */
    CYGM_UPD_R_IMAGE_BAD,       /* the image did not verify, is another project, or is not newer */
    CYGM_UPD_R_VOICE,           /* the voice bank download or write failed */
    CYGM_UPD_R_FLASH,           /* esp_ota_begin/write/end or the boot switch failed */
    CYGM_UPD_R_MEMORY,          /* the memory gate refused the download */
} cygm_update_reason_t;

typedef struct {
    uint32_t seq;               /* increases on every visible change */
    uint8_t  state;             /* cygm_update_state_t */
    uint8_t  reason;            /* cygm_update_reason_t, valid in FAILED */
    uint8_t  percent;           /* 0..100 in DOWNLOADING and WRITING_VOICE */
    uint8_t  channel;           /* 0 public, 1 beta: the manifest the offer came from */
    char     version[16];       /* the offered image, "2.0.16"; empty unless AVAILABLE or later */
    char     stage[12];         /* "Beta" or "Release", display only */
    char     date[12];          /* "2026-11-08", display only */
    time_t   checked_at;        /* UTC epoch of the last completed check, 0 if none */
    bool     rollback_pending;  /* this boot runs a new image that is not yet confirmed */
    bool     voice_included;    /* the offer also carries a voice bank that differs from the unit's */
} cygm_update_status_t;

bool     cygm_update_status(cygm_update_status_t *out);   /* a copy of the cache; <= 2 ms; false on lock miss */
uint32_t cygm_update_seq(void);                           /* lock-free */

/* Commands. Each returns at once: true if accepted, false if refused (an update already running,
 * or an install without an offer). The refusal reason is not reported; the UI shows its own text. */
bool cygm_update_check(bool beta);     /* fetch the public manifest, and the beta one too when beta is true */
bool cygm_update_install(void);        /* install the offered image; refused unless AVAILABLE and the guards pass */
bool cygm_update_cancel(void);         /* drop the offer (back to IDLE); a download in progress is not interrupted */

#ifdef __cplusplus
}
#endif
