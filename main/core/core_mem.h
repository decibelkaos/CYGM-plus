/* Free-memory sanity check before network work: skip a cycle rather than crash. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Measured, not guessed (MEM-M1, 2026-11-05, docs/development/RAM_BUDGET.md): mbedTLS allocates in PSRAM
 * on this board (MBEDTLS_EXTERNAL_MEM_ALLOC), a Nightscout fetch over verified TLS dips internal free by at
 * most 816 B, and 160 cycles ran with no failure down to 4,431 B free and a 1,536 B largest block. Rule R3:
 * the gate is the lowest failure-free start plus 8 KB, rounded up. Dexcom and LibreLinkUp were not measured
 * (no accounts); the 8 KB margin is for their larger responses. */
#define CORE_MEM_MIN_FREE_INTERNAL   (16 * 1024)
#define CORE_MEM_MIN_BLOCK_INTERNAL  (10 * 1024)

/* True when there is room for a TLS session. False logs one warning naming `what`, a fixed
 * description and never user data; the caller treats it as "try next cycle". */
bool core_mem_ok(const char *what);

/* One log line with the internal and PSRAM heap figures; `where` is a fixed label. */
void core_mem_log(const char *where);

/* Bench hooks for MEM-M1 (spec D.6 R3), driven by console_mem.c; nothing else calls them.
 *  - core_mem_gate_override(): while on, a low reading is logged and core_mem_ok() still says yes,
 *    so a fetch can run below the gate and show whether it fails.
 *  - core_mem_record(): while on, every glucose cycle writes one record: internal free and largest
 *    block before it, the lowest internal free while it ran (a local minimum, not the since-boot
 *    one), and how it ended. The last CORE_MEM_RECORDS are kept, oldest overwritten. */
#define CORE_MEM_RECORDS 40
typedef enum { CORE_MEM_CYCLE_OK, CORE_MEM_CYCLE_FAILED, CORE_MEM_CYCLE_SKIPPED } core_mem_outcome_t;
typedef struct {
    uint32_t n;                 /* cycle number since recording started, from 1 */
    uint32_t free_before, largest_before, min_during;
    core_mem_outcome_t outcome;
} core_mem_cycle_t;
void core_mem_gate_override(bool on);
bool core_mem_gate_overridden(void);
void core_mem_record(bool on);
void core_mem_cycle_begin(void);                 /* core_net, at the top of a glucose cycle */
void core_mem_cycle_end(bool failed);            /* core_net, when the cycle returns */
uint32_t core_mem_cycle_count(void);             /* cycles recorded since recording started */
bool core_mem_cycle_get(uint32_t n, core_mem_cycle_t *out);   /* false if n is no longer kept */

#ifdef __cplusplus
}
#endif
