/* Device side of the glucose history: see core_history.h and history_ring.h. */
#include "core_history.h"

#include <stdio.h>

#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "history_ring.h"

static const char *TAG = "HISTORY";

static history_ring_t s_ring;
static uint8_t *s_scratch;          /* serialized image, PSRAM */
static size_t s_scratch_len;
static SemaphoreHandle_t s_lock;     /* the ring */
static SemaphoreHandle_t s_flush;    /* the scratch buffer and the file */
static bool s_ready;
static bool s_mounted;
static bool s_dirty;
static int64_t s_last_flush_ms;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static bool mount_storage(void)
{
    esp_vfs_littlefs_conf_t conf = {
        .base_path = CORE_HISTORY_BASE,
        .partition_label = "storage",
        // A filesystem that will not mount is reformatted: the history is the only thing on
        // it, and an empty history is the documented recovery.
        .format_if_mount_failed = true,
        .dont_mount = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "littlefs mount failed: %s; history stays in RAM only", esp_err_to_name(err));
        return false;
    }
    size_t total = 0, used = 0;
    esp_littlefs_info("storage", &total, &used);
    ESP_LOGI(TAG, "littlefs mounted: %u of %u bytes used", (unsigned)used, (unsigned)total);
    return true;
}

static void shutdown_flush(void)
{
    core_history_maybe_flush(true);
}

esp_err_t core_history_init(void)
{
    if (s_ready) return ESP_OK;
    s_lock = xSemaphoreCreateMutex();
    s_flush = xSemaphoreCreateMutex();
    cygm_point_t *pts = heap_caps_calloc(HISTORY_CAPACITY, sizeof(cygm_point_t), MALLOC_CAP_SPIRAM);
    s_scratch_len = HISTORY_FILE_SIZE(HISTORY_CAPACITY);
    s_scratch = heap_caps_malloc(s_scratch_len, MALLOC_CAP_SPIRAM);
    if (s_lock == NULL || s_flush == NULL || pts == NULL || s_scratch == NULL) {
        ESP_LOGE(TAG, "No memory for the history ring");
        return ESP_ERR_NO_MEM;
    }
    hr_init(&s_ring, pts, HISTORY_CAPACITY);

    s_mounted = mount_storage();
    if (s_mounted) {
        hr_result_t res = hr_load_file(&s_ring, CORE_HISTORY_PATH, s_scratch, s_scratch_len);
        if (res == HR_OK) {
            ESP_LOGI(TAG, "Loaded %u readings", (unsigned)hr_count(&s_ring));
        } else if (res == HR_ERR_IO) {
            ESP_LOGI(TAG, "No history file yet, starting empty");
        } else {
            // Kept for inspection rather than deleted; the next save writes a fresh file.
            ESP_LOGW(TAG, "History file unusable (code %d), starting empty", res);
            remove(CORE_HISTORY_PATH ".bad");
            rename(CORE_HISTORY_PATH, CORE_HISTORY_PATH ".bad");
        }
    }
    s_last_flush_ms = now_ms();
    s_ready = true;
    esp_register_shutdown_handler(shutdown_flush);
    return ESP_OK;
}

static bool lock(uint32_t ms) { return s_ready && xSemaphoreTake(s_lock, pdMS_TO_TICKS(ms)) == pdTRUE; }
static void unlock(void) { xSemaphoreGive(s_lock); }

bool core_history_add(time_t t, int mgdl)
{
    if (!lock(1000)) return false;
    bool ok = hr_add(&s_ring, t, mgdl);
    s_dirty |= ok;
    unlock();
    return ok;
}

bool core_history_insert(time_t t, int mgdl)
{
    if (!lock(1000)) return false;
    bool ok = hr_insert(&s_ring, t, mgdl);
    s_dirty |= ok;
    unlock();
    return ok;
}

time_t core_history_newest_time(void)
{
    if (!lock(1000)) return 0;
    time_t t = hr_newest_time(&s_ring);
    unlock();
    return t;
}

uint32_t core_history_count(void)
{
    if (!lock(50)) return 0;
    uint32_t n = hr_count(&s_ring);
    unlock();
    return n;
}

size_t core_history_copy(cygm_point_t *out, size_t max, uint32_t window_s, time_t now)
{
    if (!lock(50)) return 0;
    size_t n = hr_copy_window(&s_ring, now, window_s, out, max);
    unlock();
    return n;
}

time_t core_history_oldest_time(void)
{
    if (!lock(50)) return 0;
    time_t t = hr_oldest_time(&s_ring);
    unlock();
    return t;
}

bool core_history_copy_range(cygm_point_t *out, size_t max, time_t from, time_t to, uint32_t wait_ms, size_t *n)
{
    *n = 0;
    if (!lock(wait_ms)) return false;
    *n = hr_copy_range(&s_ring, out, max, from, to);
    unlock();
    return true;
}

bool core_history_days_present(const time_t *bounds, size_t n, uint8_t *present)
{
    if (!lock(1000)) return false;
    hr_days_present(&s_ring, bounds, n, present);
    unlock();
    return true;
}

int core_history_recent(cygm_point_t *out, int n)
{
    if (!lock(1000)) return 0;
    int got = hr_recent(&s_ring, out, n);
    unlock();
    return got;
}

void core_history_maybe_flush(bool force)
{
    if (!s_ready || !s_mounted) return;
    if (!s_dirty) return;
    if (!force && now_ms() - s_last_flush_ms < CORE_HISTORY_FLUSH_MS) return;
    if (xSemaphoreTake(s_flush, pdMS_TO_TICKS(2000)) != pdTRUE) return;

    // Serialize under the ring lock (a memory copy), write the file without it.
    size_t n = 0;
    if (lock(1000)) {
        n = hr_serialize(&s_ring, s_scratch, s_scratch_len);
        s_dirty = false;
        unlock();
    }
    if (n > 0) {
        int64_t t0 = now_ms();
        if (hr_write_file(CORE_HISTORY_PATH, s_scratch, n) == HR_OK) {
            ESP_LOGI(TAG, "History saved: %u bytes in %d ms", (unsigned)n, (int)(now_ms() - t0));
        } else {
            ESP_LOGE(TAG, "History save failed; retrying at the next interval");
            s_dirty = true;
        }
    }
    s_last_flush_ms = now_ms();
    xSemaphoreGive(s_flush);
}

void core_history_clear(void)
{
    if (!s_ready) return;
    const bool held = xSemaphoreTake(s_flush, pdMS_TO_TICKS(2000)) == pdTRUE;
    if (!held) ESP_LOGE(TAG, "History clear: the save is busy, the file is removed anyway");
    if (lock(1000)) {
        hr_clear(&s_ring);
        s_dirty = false;
        unlock();
    }
    if (s_mounted) {
        remove(CORE_HISTORY_PATH);
        remove(CORE_HISTORY_PATH ".bad");
    }
    if (held) xSemaphoreGive(s_flush);
    ESP_LOGI(TAG, "History cleared");
}
