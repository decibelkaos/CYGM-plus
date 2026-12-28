#include "core_mem.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "CORE_MEM";

#define INTERNAL_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

static volatile bool s_override;
static volatile uint32_t s_skips;
static bool s_recording, s_open;
static uint32_t s_n, s_free_before, s_block_before, s_skips_before;
static core_mem_cycle_t s_ring[CORE_MEM_RECORDS];

bool core_mem_ok(const char *what)
{
    size_t free_b = heap_caps_get_free_size(INTERNAL_CAPS);
    size_t block = heap_caps_get_largest_free_block(INTERNAL_CAPS);
    if (free_b >= CORE_MEM_MIN_FREE_INTERNAL && block >= CORE_MEM_MIN_BLOCK_INTERNAL) return true;
    if (s_override) {
        ESP_LOGW(TAG, "Gate overridden for %s: internal free %u, largest block %u", what, (unsigned)free_b,
                 (unsigned)block);
        return true;
    }
    s_skips++;
    ESP_LOGW(TAG, "Skipping %s: internal free %u, largest block %u", what, (unsigned)free_b,
             (unsigned)block);
    return false;
}

void core_mem_gate_override(bool on) { s_override = on; }
bool core_mem_gate_overridden(void) { return s_override; }

void core_mem_record(bool on)
{
    if (on && !s_recording) {
        s_n = 0;
        s_open = false;
    }
    if (!on && s_open) {
        heap_caps_monitor_local_minimum_free_size_stop();
        s_open = false;
    }
    s_recording = on;
}

void core_mem_cycle_begin(void)
{
    if (!s_recording) return;
    s_free_before = heap_caps_get_free_size(INTERNAL_CAPS);
    s_block_before = heap_caps_get_largest_free_block(INTERNAL_CAPS);
    s_skips_before = s_skips;
    s_open = heap_caps_monitor_local_minimum_free_size_start() == ESP_OK;
}

void core_mem_cycle_end(bool failed)
{
    if (!s_recording || !s_open) return;
    core_mem_cycle_t r = {.n = s_n + 1, .free_before = s_free_before, .largest_before = s_block_before};
    r.min_during = (uint32_t)heap_caps_get_minimum_free_size(INTERNAL_CAPS);
    r.outcome = s_skips != s_skips_before ? CORE_MEM_CYCLE_SKIPPED
                                          : (failed ? CORE_MEM_CYCLE_FAILED : CORE_MEM_CYCLE_OK);
    heap_caps_monitor_local_minimum_free_size_stop();
    s_open = false;
    s_ring[s_n % CORE_MEM_RECORDS] = r;
    s_n++;
}

uint32_t core_mem_cycle_count(void) { return s_n; }

bool core_mem_cycle_get(uint32_t n, core_mem_cycle_t *out)
{
    if (n == 0 || n > s_n || s_n - n >= CORE_MEM_RECORDS) return false;
    *out = s_ring[(n - 1) % CORE_MEM_RECORDS];
    return true;
}

void core_mem_log(const char *where)
{
    ESP_LOGI(TAG, "Heap at %s: internal free %u, largest block %u, minimum %u; PSRAM free %u", where,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
