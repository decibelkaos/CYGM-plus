/*
 * W13 LIVE: what the cygm.me tools page asks a connected unit over the USB cable, and the banner it asks for.
 * The replies (format, slices, checksums, the newline rule) are live_rules.c's, host-tested; the card reads
 * are core_sd.c's (real build only). This file holds the wire and the locks.
 *
 *   live                          one frame from the snapshot and the battery (both builds)
 *   sd ls                         the day files on the card (the fake build answers SDLS-ERR no-card)
 *   sd cat NAME [OFFSET [LENGTH]] a day file or a slice of it (the fake build answers SDCAT-ERR NAME no-card)
 *   an empty line                 "CYGM+ <version> ready", at most once a second (console_live_banner(),
 *                                 called by console.c's line reader)
 *
 * `sd ls` and `sd cat` are claimed here before console_sd.c sees the line; the other `sd` words stay there.
 * Product builds answer these too (console.c's allowlist). Every byte of a reply goes out through
 * usb_serial_jtag_write_bytes() in pieces of at most LIVE_BLOCK, each with a timeout and a checked return:
 * printf on this console turns each LF into CR LF and drops bytes when the host reads slowly, which a file
 * body cannot survive. Logging is off for the whole command and stdout is held while a reply is on the wire
 * (after fflush), so no other line lands inside it; the card is listed, and today's file flushed, before
 * stdout is held. A write that times out ends the reply without its END line. console.c prints CMD-DONE
 * after.
 */
#include <stdio.h>
#include <string.h>

#include "console.h"
#include "core_battery.h"
#include "cygm_model.h"
#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "live_rules.h"
#include "sdkconfig.h"
#include "version.h"

#if !CONFIG_CYGM_MODEL_FAKE
#include "core_sd.h"
#endif

#define WRITE_WAIT_MS   1000            /* one piece's wait for room in the driver's TX ring (8 KB) */
#define FLUSH_WAIT_MS   1000            /* the writer's flush before a listing or a read of today's file */
#define LS_MAX          2048            /* day files listed, more than five years; the list is in PSRAM */
#define YIELD_EVERY     4               /* card reads between two one-tick yields */
#define BANNER_GAP_US   (1000 * 1000)   /* one banner a second at most */
#define SNAPSHOT_TRIES  10

static int64_t s_banner_us;   /* when the last banner went out; 0 none yet */

/* Logging off for the whole command: any task's ESP_LOG line is dropped, so none lands inside a reply, and no
 * task (core_net with the card lock, say) waits on stdout while it is held below. */
static void logs_off(void) { esp_log_level_set("*", ESP_LOG_NONE); }

static void logs_on(void)
{
    /* The levels shot.c restores: "*" drops every per-tag level, including the one that keeps the Wi-Fi
     * driver's INFO lines (network name, access-point MAC) out of the log; wifi_manager_init() sets the same. */
    esp_log_level_set("*", ESP_LOG_INFO);
    esp_log_level_set("wifi", ESP_LOG_WARN);
}

/* stdout held while a reply is on the wire: another task's printf waits until it is out. */
static void hold(void)
{
    flockfile(stdout);
    fflush(stdout);
}

static void release(void) { funlockfile(stdout); }

/* live_write_fn: every byte, or false when a piece found no room within WRITE_WAIT_MS. */
static bool wire(void *ctx, const void *buf, size_t n)
{
    (void)ctx;
    const uint8_t *p = buf;
    while (n) {
        const size_t k = n > LIVE_BLOCK ? LIVE_BLOCK : n;
        const int w = usb_serial_jtag_write_bytes(p, k, pdMS_TO_TICKS(WRITE_WAIT_MS));
        if (w <= 0) return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

static void cmd_live(char *buf)
{
    cygm_snapshot_t s;
    bool have = false;
    for (int i = 0; i < SNAPSHOT_TRIES && !(have = cygm_get_snapshot(&s)); i++) vTaskDelay(pdMS_TO_TICKS(2));
    if (!have) return;   // no frame: the page counts one miss and asks again in 10 s
    int mv = 0, pct = 0;
    bool charging = false;
    core_battery_cell(&mv, &pct, &charging);
    live_fields_t f;
    live_fields_from(&s, mv, (uint32_t)(esp_timer_get_time() / 1000000), CYGM_VERSION_STRING, &f);
    const size_t n = live_frame_format(&f, buf, LIVE_BLOCK);
    hold();
    wire(NULL, buf, n);
    release();
}

#if CONFIG_CYGM_MODEL_FAKE

static void cmd_ls(char *buf)
{
    hold();
    wire(NULL, buf, live_ls_err(LIVE_ERR_NO_CARD, buf, LIVE_BLOCK));
    release();
}

static void send_file(const live_cat_req_t *req, char *buf)
{
    hold();
    wire(NULL, buf, live_cat_err(req->name, LIVE_ERR_NO_CARD, buf, LIVE_BLOCK));
    release();
}

#else

/* The whole listing is read before anything is written, so stdout is held only while it goes out. */
static void cmd_ls(char *buf)
{
    live_entry_t *list = heap_caps_malloc(LS_MAX * sizeof(*list), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t count = 0;
    live_err_t e = LIVE_ERR_OPEN_FAILED;
    if (list != NULL) {
        core_sd_flush_wait(FLUSH_WAIT_MS);   // today's size includes the buffered rows
        e = core_sd_list(list, LS_MAX, &count);
    }
    hold();
    if (e == LIVE_OK) {
        live_ls_stream(list, count, buf, wire, NULL);
    } else {
        wire(NULL, buf, live_ls_err(e, buf, LIVE_BLOCK));
    }
    release();
    heap_caps_free(list);
}

/* live_read_fn: one piece under the card lock (core_sd_read()), with a one-tick yield every few pieces. */
static live_err_t card_read(void *ctx, const char *name, uint32_t offset, void *buf, size_t len, size_t *got,
                            uint32_t *size)
{
    int *reads = ctx;
    if (++*reads % YIELD_EVERY == 0) vTaskDelay(1);
    return core_sd_read(name, offset, buf, len, got, size);
}

/* The pieces are read while stdout is held: each goes out before the next is read. */
static void send_file(const live_cat_req_t *req, char *buf)
{
    if (core_sd_is_today(req->name)) core_sd_flush_wait(FLUSH_WAIT_MS);   // the size sent is the size read
    int reads = 0;
    hold();
    live_cat_stream(req, buf, card_read, wire, &reads);
    release();
}

#endif /* CONFIG_CYGM_MODEL_FAKE */

static void cmd_cat(const char *args, char *buf)
{
    live_cat_req_t req;
    if (live_cat_parse(args, &req)) {
        send_file(&req, buf);
    } else {
        hold();
        wire(NULL, buf, live_cat_err(req.shown, LIVE_ERR_BAD_NAME, buf, LIVE_BLOCK));
        release();
    }
}

bool console_live_cmd(char *line)
{
    if (!strcmp(line, "help")) {
        printf("live: live | sd ls | sd cat <GYYMMDD.CSV> [offset [length]] (the cygm.me tools page; an empty "
               "line answers \"CYGM+ <version> ready\")\n");
        return false;
    }
    const char *args = "";
    const live_cmd_t kind = live_cmd_kind(line, &args);
    if (kind == LIVE_CMD_NONE) return false;
    char *buf = heap_caps_malloc(LIVE_BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        printf("LIVE no memory for the reply buffer\n");
        return true;
    }
    logs_off();
    if (kind == LIVE_CMD_LIVE) {
        cmd_live(buf);
    } else if (kind == LIVE_CMD_SD_LS) {
        cmd_ls(buf);
    } else {
        cmd_cat(args, buf);
    }
    // console.c's CMD-DONE goes out through printf, which drops a byte it cannot place within 50 ms: let a
    // large reply drain first, so that line keeps its end and the next frame starts a line of its own.
    usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(WRITE_WAIT_MS));
    logs_on();
    heap_caps_free(buf);
    return true;
}

/* One line, stdout held: a log line waits and comes after it. */
void console_live_banner(void)
{
    const int64_t now = esp_timer_get_time();
    if (s_banner_us != 0 && now - s_banner_us < BANNER_GAP_US) return;
    s_banner_us = now;
    char line[LIVE_LINE_MAX];
    const size_t n = live_banner(CYGM_VERSION_STRING, line, sizeof(line));
    hold();
    wire(NULL, line, n);
    release();
}
