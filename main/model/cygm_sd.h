/*
 * The memory card service (W11): readings saved to a microSD card as day files the cygm.me card
 * viewer opens, pulled by the UI like every other core service.
 *
 * Rules, all of them load-bearing:
 *  - Pure C data. No LVGL, no FreeRTOS handles. The UI polls cygm_sd_status() on its timer and never
 *    receives a callback; it never opens a file on the card itself.
 *  - The files are the 2.8-inch unit's: one per local day in the card root, "GYYMMDD.CSV", the frozen
 *    14-column header, LF line ends (main/core/sd_rules.h). Nothing identifying is ever written: no
 *    network name, address, device id, coordinates, place name or account detail.
 *  - Logging follows the setting system.sd_logging (505, default on) and needs a set clock.
 *  - The card has no detect pin: the core finds a card by trying to mount it, and a removed card by a
 *    failed write.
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
    CYGM_SD_NONE = 0,       /* no card answers (or none has been looked for yet) */
    CYGM_SD_MOUNTED,        /* mounted and writable: rows are saved when logging is on */
    CYGM_SD_NEEDS_FORMAT,   /* a card answers but holds no FAT file system this unit reads */
    CYGM_SD_UNUSABLE,       /* a card answers but will not start up */
    CYGM_SD_SUSPENDED,      /* was mounted; writes failed five times in a row (removed, full or
                               write-protected): the core keeps probing and resumes by itself */
    CYGM_SD_FORMATTING,     /* cygm_sd_format() is running: the card is being erased and given a new
                               FAT32 file system; ends in MOUNTED, or in the state the failure left */
} cygm_sd_state_t;

typedef enum {              /* the last cygm_sd_format() since boot */
    CYGM_SD_FMT_NONE = 0,   /* none asked for */
    CYGM_SD_FMT_OK,         /* done: the card is empty and mounted */
    CYGM_SD_FMT_FAILED,     /* the card refused it (locked, worn out, removed) */
} cygm_sd_format_result_t;

typedef struct {
    uint32_t seq;            /* increases on every visible change */
    uint8_t  state;          /* cygm_sd_state_t */
    bool     logging;        /* the setting is on (rows are saved whenever state is MOUNTED) */
    uint32_t total_mb;       /* card size, 0 unless MOUNTED */
    uint32_t free_mb;        /* free space at the last flush, 0 unless MOUNTED */
    uint32_t rows_saved;     /* rows written to the card since boot */
    uint32_t rows_lost;      /* rows dropped since boot (no clock, buffer full, write failed) */
    uint16_t day_files;      /* GYYMMDD.CSV files on the card at the last look, 0 unless MOUNTED */
    time_t   last_save;      /* UTC epoch of the last successful flush, 0 if none this boot */
    uint8_t  format_result;  /* cygm_sd_format_result_t */
} cygm_sd_status_t;

bool     cygm_sd_status(cygm_sd_status_t *out);   /* a copy of the cache; <= 2 ms; false on lock miss */
uint32_t cygm_sd_seq(void);                       /* lock-free */

/* Erase the card and give it a new FAT32 file system. Everything on it is lost: the day files and
 * anything else the user kept there. Returns at once: true if accepted (the state goes to FORMATTING
 * within a second), false if refused. Accepted only while the state is MOUNTED or NEEDS_FORMAT, and
 * never while a format is already running. The work runs on the core's own task and can take up to a
 * minute; readings wait meanwhile, alarms do not. The UI asks only after a deliberate hold. */
bool     cygm_sd_format(void);

#ifdef __cplusplus
}
#endif
