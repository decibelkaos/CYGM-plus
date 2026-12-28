/*
 * MEM-M1 console commands (spec D.6 R3): find how much internal RAM a TLS fetch really needs.
 *
 *   memhog [<KB>]        hold <KB> of internal RAM in 2 KB blocks (replacing what was held); 0 releases
 *                        everything; no argument reports
 *   memhog big <KB>      also hold one contiguous block of <KB>: the largest free block shrinks, which
 *                        the 2 KB blocks (best fit takes the small gaps first) may not do
 *   m1gate on|off|show   off = the fetch gate (CORE_MEM_MIN_* in core_mem.h) only logs and never skips
 *   m1 run <cycles> [gap_s]   drive that many fetch cycles, gap_s apart (default 3 s), and print one
 *                        M1C line per cycle plus an M1 summary; the gate override is on for the run
 *   m1 show              print the records again
 *
 * The hogged blocks are chained through their own first word, so the tool itself holds no static
 * RAM beyond one pointer. Nothing here runs unless a console command is typed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "core_internal.h"
#include "core_mem.h"
#include "console.h"
#include "cygm_model.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BLOCK_BYTES 2048
#define CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

static void *s_hog;          /* head of the chain; each block's first word points to the next */
static uint32_t s_blocks;    /* 2 KB blocks held */
static uint32_t s_big_bytes; /* bytes held in blocks from `memhog big` */

static uint32_t held_bytes(void) { return s_blocks * BLOCK_BYTES + s_big_bytes; }

static void print_heap(const char *tag)
{
    printf("%s held=%u KB free=%u largest=%u\n", tag, (unsigned)(held_bytes() / 1024),
           (unsigned)heap_caps_get_free_size(CAPS), (unsigned)heap_caps_get_largest_free_block(CAPS));
}

static void hog_release(void)
{
    while (s_hog != NULL) {
        void *b = s_hog;
        s_hog = *(void **)b;
        heap_caps_free(b);
    }
    s_blocks = 0;
    s_big_bytes = 0;
}

static void hog_big(uint32_t kb)
{
    void *b = heap_caps_malloc(kb * 1024, CAPS);
    if (b == NULL) {
        printf("MEMHOG short: no contiguous block of %u KB\n", (unsigned)kb);
        return;
    }
    *(void **)b = s_hog;
    s_hog = b;
    s_big_bytes += kb * 1024;
}

static void hog_to(uint32_t kb)
{
    hog_release();
    const uint32_t want = kb * 1024 / BLOCK_BYTES;
    while (s_blocks < want) {
        void *b = heap_caps_malloc(BLOCK_BYTES, CAPS);
        if (b == NULL) {
            printf("MEMHOG short: only %u KB could be held\n", (unsigned)(s_blocks * BLOCK_BYTES / 1024));
            break;
        }
        *(void **)b = s_hog;
        s_hog = b;
        s_blocks++;
    }
}

static const char *outcome_name(core_mem_outcome_t o)
{
    return o == CORE_MEM_CYCLE_OK ? "ok" : (o == CORE_MEM_CYCLE_FAILED ? "failed" : "skipped");
}

static void show_records(void)
{
    const uint32_t total = core_mem_cycle_count();
    uint32_t ok = 0, failed = 0, skipped = 0, kept = 0;
    uint32_t free_lo = UINT32_MAX, block_lo = UINT32_MAX, min_lo = UINT32_MAX;
    for (uint32_t n = 1; n <= total; n++) {
        core_mem_cycle_t r;
        if (!core_mem_cycle_get(n, &r)) continue;
        kept++;
        printf("M1C n=%u free_before=%u largest_before=%u min_during=%u outcome=%s\n", (unsigned)r.n,
               (unsigned)r.free_before, (unsigned)r.largest_before, (unsigned)r.min_during, outcome_name(r.outcome));
        if (r.outcome == CORE_MEM_CYCLE_OK) ok++;
        else if (r.outcome == CORE_MEM_CYCLE_FAILED) failed++;
        else skipped++;
        if (r.free_before < free_lo) free_lo = r.free_before;
        if (r.largest_before < block_lo) block_lo = r.largest_before;
        if (r.min_during < min_lo) min_lo = r.min_during;
    }
    printf("M1 hog=%u KB cycles=%u (kept %u) ok=%u failed=%u skipped=%u free_before_min=%u largest_before_min=%u "
           "min_during_min=%u\n",
           (unsigned)(held_bytes() / 1024), (unsigned)total, (unsigned)kept, (unsigned)ok, (unsigned)failed,
           (unsigned)skipped, (unsigned)(kept ? free_lo : 0), (unsigned)(kept ? block_lo : 0),
           (unsigned)(kept ? min_lo : 0));
}

/* core_net.c, and with it the fetch gap, exists only in the real-core build. */
static void set_fetch_gap(uint32_t ms)
{
#if !CONFIG_CYGM_MODEL_FAKE
    core_net_set_fetch_gap(ms);
#else
    (void)ms;
#endif
}

static void run_cycles(uint32_t cycles, uint32_t gap_s)
{
    if (cycles == 0 || cycles > CORE_MEM_RECORDS) {
        printf("M1 run: 1 to %d cycles\n", CORE_MEM_RECORDS);
        return;
    }
    const bool was_overridden = core_mem_gate_overridden();
    core_mem_gate_override(true);
    set_fetch_gap(gap_s * 1000);
    core_mem_record(true);
    for (uint32_t i = 1; i <= cycles; i++) {
        cygm_fetch_now();
        for (int waited = 0; core_mem_cycle_count() < i && waited < 600; waited++) vTaskDelay(pdMS_TO_TICKS(100));
        if (core_mem_cycle_count() < i) {
            printf("M1 run: cycle %u did not finish in 60 s, stopping\n", (unsigned)i);
            break;
        }
    }
    core_mem_record(false);
    set_fetch_gap(0);
    core_mem_gate_override(was_overridden);
    show_records();
}

bool console_mem_cmd(char *line)
{
    if (strcmp(line, "help") == 0) {
        printf("  memhog [KB] | m1gate on|off|show | m1 run <cycles> [gap_s] | m1 show   (internal-RAM gate bench, D.6 R3)\n");
        return false;
    }
    if (strncmp(line, "memhog", 6) == 0 && (line[6] == '\0' || line[6] == ' ')) {
        if (strncmp(line + 6, " big ", 5) == 0) hog_big((uint32_t)atoi(line + 11));
        else if (line[6] != '\0' && line[7] != '\0') hog_to((uint32_t)atoi(line + 7));
        print_heap("MEMHOG");
        return true;
    }
    if (strncmp(line, "m1gate", 6) == 0 && (line[6] == '\0' || line[6] == ' ')) {
        const char *a = line[6] ? line + 7 : "";
        if (strcmp(a, "off") == 0) core_mem_gate_override(true);
        else if (strcmp(a, "on") == 0) core_mem_gate_override(false);
        printf("M1GATE %s\n", core_mem_gate_overridden() ? "off (overridden)" : "on");
        return true;
    }
    if (strncmp(line, "m1 ", 3) == 0) {
        const char *a = line + 3;
        if (strncmp(a, "run ", 4) == 0) {
            unsigned cycles = 0, gap = 3;
            if (sscanf(a + 4, "%u %u", &cycles, &gap) >= 1) run_cycles(cycles, gap ? gap : 3);
            else printf("M1 run <cycles> [gap_s]\n");
            return true;
        }
        if (strcmp(a, "show") == 0) {
            show_records();
            return true;
        }
    }
    return false;
}
