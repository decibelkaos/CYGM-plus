/*
 * W13 LIVE: the rules behind the three console commands the cygm.me tools page sends over the USB cable
 * (console_live.c answers them), pure (no IDF) and host-tested in tests/host/test_live_rules.c. The page's
 * parser is the contract (website/tools/viewer.js in the site repo); these replies match the 2.8-inch unit's
 * line for line, with one key added to `live`:
 *
 *   live              LIVE-BEGIN, valid= value= trend= age_s= age_known= units= batt_pct= batt_v= charging=
 *                     wifi= rssi= uptime_s= fw= model=plus, LIVE-END; every key always present, in that order
 *   sd ls             SDLS-BEGIN, one "<NAME> <size>" line per day file, SDLS-END count=<n>; or SDLS-ERR <word>
 *   sd cat NAME [OFFSET [LENGTH]]
 *                     SDCAT-BEGIN <NAME> <size>[ <offset>], the file's bytes as they are on the card (a '\n'
 *                     added when the last byte sent is not one), SDCAT-END <NAME> <bytes> crc32=<8 hex>; or
 *                     SDCAT-ERR <NAME> <word>. <size> is always the whole file's; a slice (an OFFSET given)
 *                     adds the offset asked for; LENGTH 0 or missing is "to the end"
 *
 * Every frame line ends in CR LF; a file body goes out byte for byte (day files have LF line ends and never a
 * CR, sd_rules.h). The words: no-card, suspended, bad-name, not-found, read-failed, open-failed.
 * Nothing identifying is ever put in a frame: no network name, address, device id, coordinates, place or
 * account.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_model.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LIVE_FRAME_MAX 320    /* above the longest frame live_frame_format() can make */
#define LIVE_LINE_MAX  80     /* above the longest single line any other formatter here makes */
#define LIVE_FW_MAX    48     /* fw= carries at most this many characters (the page keeps 48) */
#define LIVE_BLOCK     2048   /* bytes per card read and per USB write */
#define LIVE_NAME_SIZE 12     /* "GYYMMDD.CSV" and its NUL */
#define LIVE_ECHO_MAX  32     /* a refused name is echoed cut to this many characters */
#define LIVE_LS_BEGIN  "SDLS-BEGIN\r\n"

typedef enum {
    LIVE_CMD_NONE = 0,
    LIVE_CMD_LIVE,     /* "live" */
    LIVE_CMD_SD_LS,    /* "sd ls" */
    LIVE_CMD_SD_CAT,   /* "sd cat" and its arguments */
} live_cmd_t;

/* Which of the three a console line is (leading spaces already skipped by the console). Spaces may separate
 * and trail the words. For LIVE_CMD_SD_CAT, *args (when args is not NULL) points at what follows "cat". The
 * product console answers these three and nothing else of `sd`. */
live_cmd_t live_cmd_kind(const char *line, const char **args);

typedef enum {
    LIVE_OK = 0,
    LIVE_ERR_NO_CARD,
    LIVE_ERR_SUSPENDED,
    LIVE_ERR_BAD_NAME,
    LIVE_ERR_NOT_FOUND,
    LIVE_ERR_READ_FAILED,
    LIVE_ERR_OPEN_FAILED,
} live_err_t;

/* "no-card" ... "open-failed"; "read-failed" for LIVE_OK or a value past the table. */
const char *live_err_word(live_err_t e);

/* The legacy words for a CYGM_TREND_* value: "Rising quickly" ... "Out of range"; "None" for none and past
 * the table (sd_trend_word(), the same words the day files carry). */
const char *live_trend_word(int trend);

/* One `live` frame's values, as printed. */
typedef struct {
    bool        valid;
    int         mgdl;        /* 0 when not valid */
    int         trend;       /* CYGM_TREND_*; printed only when valid */
    int         age_s;       /* whole minutes x 60 */
    bool        age_known;
    bool        mmol;
    int         batt_pct;    /* 0..100, 0 when unknown */
    int         batt_mv;     /* 0 when no cell; printed as volts with two decimals */
    bool        charging;
    bool        wifi;
    int         rssi;        /* dBm, 0 with no link */
    uint32_t    uptime_s;
    const char *fw;
} live_fields_t;

/* The frame's values from a snapshot. cell_mv is core_battery_cell()'s voltage, used only while the snapshot
 * shows a battery. valid = have_reading; age_s rounded down to whole minutes x 60; age_known = the reading's
 * time is known (reading_time set); batt_pct 0 when unknown or no battery. */
void live_fields_from(const cygm_snapshot_t *s, int cell_mv, uint32_t uptime_s, const char *fw, live_fields_t *out);

/* The whole frame, LIVE-BEGIN to LIVE-END, CR LF after every line, into out. Returns its length, or 0 when
 * out is too small (out then holds no usable frame). Values past a key's range are clamped. */
size_t live_frame_format(const live_fields_t *f, char *out, size_t n);

/* "CYGM+ <fw> ready\r\n": the reply to an empty console line, so the page need not wait for a boot. */
size_t live_banner(const char *fw, char *out, size_t n);

/* How a reply reaches the wire: every byte, or false when the host stopped taking them (the reply ends there,
 * without its END line). console_live.c passes its USB writer. */
typedef bool (*live_write_fn)(void *ctx, const void *buf, size_t n);

/* ---------------- sd ls ---------------- */

typedef struct {
    char     name[LIVE_NAME_SIZE];   /* upper-cased */
    uint32_t size;
} live_entry_t;

size_t live_ls_entry(const char *name, uint32_t size, char *out, size_t n);   /* "G261108.CSV 12345\r\n" */
size_t live_ls_end(uint32_t count, char *out, size_t n);                    /* "SDLS-END count=3\r\n" */
size_t live_ls_err(live_err_t e, char *out, size_t n);                      /* "SDLS-ERR no-card\r\n" */

/* The whole reply for a listing: SDLS-BEGIN, one line per entry, SDLS-END count=<count>, gathered in buf
 * (LIVE_BLOCK bytes) and written each time it fills. false when a write failed. */
bool live_ls_stream(const live_entry_t *list, size_t count, char *buf, live_write_fn wr, void *ctx);

/* ---------------- sd cat ---------------- */

typedef struct {
    char     name[LIVE_NAME_SIZE];       /* upper-cased; valid only when the parse succeeded */
    char     shown[LIVE_ECHO_MAX + 1];   /* what an error line names: the upper-cased name, or the refused
                                            word cut to LIVE_ECHO_MAX, or "-" when there was none */
    bool     ranged;                     /* an OFFSET was given */
    uint32_t offset;
    uint32_t length;                     /* 0: to the end of the file */
} live_cat_req_t;

/* "NAME", "NAME OFFSET" or "NAME OFFSET LENGTH" (what follows "sd cat"). NAME is G, six digits and ".CSV" in
 * any case (sd_day_name_ok()); the numbers are decimal and at most 4294967295. false (bad-name) for any other
 * name, a number that is not one or is too big, or a fourth word; req->shown is set either way. */
bool live_cat_parse(const char *args, live_cat_req_t *req);

/* The bytes a reply carries from a file of `size` bytes: the whole file when not ranged; else from
 * min(offset, size), `length` bytes or to the end when length is 0 or runs past it. A slice past the end is
 * empty, not an error. */
void live_slice(uint32_t size, bool ranged, uint32_t offset, uint32_t length, uint32_t *start, uint32_t *count);

/* CRC-32 as zlib's crc32(): live_crc32(0, ...) starts one, and a running value continues it. */
uint32_t live_crc32(uint32_t crc, const void *buf, size_t len);

/* A '\n' goes after the body before the END (or a late ERR) line: something was sent and its last byte was
 * not a '\n'. An empty body gets none (the page rebuilds it as nothing). */
bool live_needs_newline(uint32_t sent, char last);

size_t live_cat_begin(const char *name, uint32_t size, bool ranged, uint32_t offset, char *out, size_t n);
size_t live_cat_end(const char *name, uint32_t sent, uint32_t crc, char *out, size_t n);
size_t live_cat_err(const char *shown, live_err_t e, char *out, size_t n);

/* How `sd cat` reads the card: up to len bytes of the day file `name` from `offset` into buf, *got the bytes
 * read (fewer than len only at the file's end, 0 at or past it), *size the whole file's size. console_live.c
 * passes core_sd_read(). */
typedef live_err_t (*live_read_fn)(void *ctx, const char *name, uint32_t offset, void *buf, size_t len, size_t *got,
                                   uint32_t *size);

/* The whole reply for a parsed request, reading LIVE_BLOCK bytes at a time into buf and writing each piece
 * before the next read. The first piece is read before BEGIN, so a file that cannot be opened is one ERR line
 * and BEGIN's size comes from the same read as the first bytes; the slice is cut from that size. A read that
 * fails after BEGIN (or finds the file shorter) ends the body with the newline rule and an ERR line. true when
 * the reply was finished (END or ERR written), false when a write failed. */
bool live_cat_stream(const live_cat_req_t *req, char *buf, live_read_fn rd, live_write_fn wr, void *ctx);

#ifdef __cplusplus
}
#endif
