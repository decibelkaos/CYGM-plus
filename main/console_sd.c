/*
 * Bench console for the memory card service (cygm_sd.h), both builds:
 *
 *   sd status    every field of cygm_sd_status_t as key=value; the real build adds a second line: the
 *                mount's internals (card name, bus width, clock, size), the internal heap before and after
 *                the last mount, the last mount result, the probe schedule and the buffer; then this task's
 *                stack high-water mark (probe and flush print the same after their own line)
 *   sd probe     look for a card now (the drivers' own log lines left on), then flush; waits for core_net
 *   sd flush     write the buffered rows now; waits for core_net
 *   sd tail      the last 5 lines of today's day file, read on this task (at most 512 B from the end, under
 *                the card lock), then this task's stack high-water mark
 *   sd prune     one pass of the 365-day rule now (W14): the oldest day files over SD_KEEP_DAYS deleted, at
 *                most SD_PRUNE_MAX; waits for core_net
 *   sd format confirm
 *                erase the card and give it a new file system (cygm_sd_format()): returns once accepted;
 *                `sd status` shows formatting, then the result. Without the word confirm nothing happens.
 *
 * Only "sd" or "sd <subcommand>" is this file's: `sdfake` (console_ops.c) and any other word that merely
 * starts with "sd" is left for its owner. `live`, `sd ls` and `sd cat` are console_live.c's (W13), which
 * claims them before this file sees the line.
 * Bench builds only: the product console answers help, info, status and W13's three alone.
 */
#include <stdio.h>
#include <string.h>

#include "console.h"
#include "cygm_sd.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sd_rules.h"
#include "sdkconfig.h"

#if CONFIG_CYGM_MODEL_FAKE
/* The fake build's service is model/sd_fake.c (the UI track's). Weak references let this file link in a
 * tree without it; with it, they resolve to it (a weak reference never replaces a definition). */
extern bool cygm_sd_status(cygm_sd_status_t *out) __attribute__((weak));
extern uint32_t cygm_sd_seq(void) __attribute__((weak));
extern bool cygm_sd_format(void) __attribute__((weak));
#define SERVICE_LINKED() (cygm_sd_status != NULL && cygm_sd_seq != NULL && cygm_sd_format != NULL)
#define PRUNED() 0u   /* the fake keeps no files */
#else
#include "core_sd.h"
#define SERVICE_LINKED() true
#define PRUNED() core_sd_pruned()
#endif

#define WAIT_MS    10000   /* a probe of an answering card, the free-space read and a flush */
#define TAIL_BYTES 512
#define TAIL_LINES 5

/* The card is read on this task (`sd tail`, and W13's `sd ls` and `sd cat`, console_live.c), so its margin
 * is the figure that says whether the console stack is big enough. */
static void print_stack(void)
{
    printf("SD console_stack_free=%u (high-water mark since boot, bytes)\n",
           (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
}

static void print_status(void)
{
    cygm_sd_status_t s;
    if (!cygm_sd_status(&s)) {
        printf("SD status unavailable\n");
        print_stack();
        return;
    }
    printf("SD seq=%lu state=%s logging=%d total_mb=%lu free_mb=%lu rows_saved=%lu rows_lost=%lu day_files=%u "
           "last_save=%lld format=%s keep_days=%d pruned=%lu\n",
           (unsigned long)s.seq, sd_state_name(s.state), s.logging ? 1 : 0, (unsigned long)s.total_mb,
           (unsigned long)s.free_mb, (unsigned long)s.rows_saved, (unsigned long)s.rows_lost, (unsigned)s.day_files,
           (long long)s.last_save, sd_format_result_name(s.format_result), SD_KEEP_DAYS, (unsigned long)PRUNED());
#if !CONFIG_CYGM_MODEL_FAKE
    char line[384];
    core_sd_describe(line, sizeof(line));
    printf("SD %s\n", line);
#endif
    print_stack();
}

#if !CONFIG_CYGM_MODEL_FAKE
static void cmd_tail(void)
{
    // The read buffer is in PSRAM, so the stack figure below is FATFS's and the driver's depth alone.
    char *buf = heap_caps_malloc(TAIL_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        printf("SD tail: no memory for the read buffer\n");
        return;
    }
    size_t len = 0;
    bool from_start = false;
    char name[13];
    const char *why = "";
    if (!core_sd_read_tail(buf, TAIL_BYTES, &len, &from_start, name, &why)) {
        printf("SD tail %s: %s\n", name[0] ? name : "-", why);
    } else {
        const size_t s = sd_tail_start(buf, len, TAIL_LINES, from_start);
        printf("SD tail %s: %u bytes read%s, the last whole lines:\n", name, (unsigned)len,
               from_start ? " (the whole file)" : "");
        fwrite(buf + s, 1, len - s, stdout);
        if (len > s && buf[len - 1] != '\n') printf("\n");
    }
    heap_caps_free(buf);
    printf("SD tail console_stack_free=%u (high-water mark since boot, bytes)\n",
           (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
}
#endif

/* Both builds: the fake's cygm_sd_format() walks its states without a card. */
static void cmd_format(const char *arg)
{
    if (strcmp(arg, "confirm") != 0) {
        printf("SD format erases everything on the card. To go ahead: sd format confirm\n");
        return;
    }
    if (cygm_sd_format()) {
        printf("SD format accepted: the card is being erased; sd status shows formatting, then the result\n");
    } else {
        printf("SD format refused: only a mounted card or one that needs formatting, one format at a time\n");
    }
    print_status();
}

bool console_sd_cmd(char *line)
{
    if (!strcmp(line, "help")) {
        printf("sd: sd status | sd probe | sd flush | sd tail | sd prune | sd format confirm\n");
        return false;
    }
    if (!sd_console_line(line)) return false;
    const char *sub = line + 2;
    while (*sub == ' ') sub++;
    if (!SERVICE_LINKED()) {
        printf("SD service not linked in this build (model/sd_fake.c is missing)\n");
        return true;
    }
    if (!sub[0] || !strcmp(sub, "status")) {
        print_status();
    } else if (!strcmp(sub, "format") || !strncmp(sub, "format ", 7)) {
        const char *arg = sub + 6;
        while (*arg == ' ') arg++;
        cmd_format(arg);
#if !CONFIG_CYGM_MODEL_FAKE
    } else if (!strcmp(sub, "probe")) {
        printf("SD probe %s\n", core_sd_probe_wait(WAIT_MS) ? "done" : "not served (core_net is busy or formatting)");
        print_status();
    } else if (!strcmp(sub, "flush")) {
        printf("SD flush %s\n", core_sd_flush_wait(WAIT_MS) ? "done" : "not served (core_net is busy or formatting)");
        print_status();
    } else if (!strcmp(sub, "prune")) {
        printf("SD prune %s\n", core_sd_prune_wait(WAIT_MS) ? "done" : "not served (core_net is busy or formatting)");
        print_status();
    } else if (!strcmp(sub, "tail")) {
        cmd_tail();
#else
    } else if (!strcmp(sub, "probe") || !strcmp(sub, "flush") || !strcmp(sub, "tail") || !strcmp(sub, "prune")) {
        printf("SD %s: the fake build has no card (sdfake sets its status)\n", sub);
#endif
    } else {
        printf("usage: sd status | sd probe | sd flush | sd tail | sd prune | sd format confirm\n");
    }
    return true;
}
