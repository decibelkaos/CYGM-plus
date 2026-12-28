/*
 * The memory card service: see core_sd.h for the core's side, cygm_sd.h for the UI's and sd_rules.h for
 * the rules. The status cache is a small struct under a spinlock, copied out whole, with a sequence
 * number, as core_update.c keeps its own. core_net keeps a working copy (s_view) and publishes it.
 *
 * The format (W14) and the SD_KEEP_DAYS pass run on core_net like every other card operation; see
 * format_card() and prune().
 *
 * The slot (board doc, microSD): SDMMC slot 1 through the GPIO matrix, 1-bit, 20 MHz, CLK 12, CMD 11,
 * DAT0 13; DAT3 (GPIO10) is held as an input with its pull-up so the card stays in SD mode; no card
 * detect. If SDMMC does not mount on the bench, the fallback is SDSPI on SPI3_HOST with CS 10, MOSI 11,
 * MISO 13, CLK 12 (not built).
 */
#include "sdkconfig.h"

#if !CONFIG_CYGM_MODEL_FAKE

#include "core_sd.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "core_battery.h"
#include "core_internal.h"
#include "core_mem.h"
#include "cygm_sd.h"
#include "cygm_settings.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sd_rules.h"
#include "sdmmc_cmd.h"
#include "settings_internal.h"
#include "tz_rules.h"

static const char *TAG = "CARD";

#define SD_PIN_CLK   12
#define SD_PIN_CMD   11
#define SD_PIN_D0    13
#define SD_PIN_D3    10
#define SD_SLOT      SDMMC_HOST_SLOT_1
#define SD_MAX_FILES 2           /* the writer, and the reader W13 adds */
#define LOCK_WAIT_MS 500         /* core_net's wait for the card lock; a miss is "next pass", not a failure */
#define TAIL_WAIT_MS 2000        /* the console's (sd tail, ls, cat) */
#define MIB          (1024u * 1024u)
/* The cluster a format writes. The mount config's 0 would give IDF's minimum, one 512 B sector: on an 8 GB card
 * a 60 MB FAT, written twice, one sector at a time (f_mkfs's work buffer is in PSRAM, which the S3 cannot DMA
 * from). 32 KB is the cluster the SD standard's own layout uses from 4 to 32 GB: a FAT of about 1 MB. */
#define FORMAT_AU_BYTES  (32 * 1024)
#define FORMAT_LOCK_MS   5000    /* the format's wait for the card lock: the console's reads hold it briefly */
#define FORMAT_SHOWN_MS  1000    /* FORMATTING stays published at least this long, so a page polling at 250 ms
                                    sees it even when the format fails at once */
#define REQ_FLUSH        (1u << 0)
#define REQ_PROBE        (1u << 1)
#define REQ_PRUNE        (1u << 2)

#define SAME(a, b) ((int)(a) == (int)(b))
_Static_assert(SAME(SD_PROV_DEXCOM, CGM_PROVIDER_DEXCOM) && SAME(SD_PROV_LIBRE, CGM_PROVIDER_LIBRE) &&
                   SAME(SD_PROV_NIGHTSCOUT, CGM_PROVIDER_NIGHTSCOUT), "provider numbering");
_Static_assert(SAME(SD_TREND_NONE, TREND_NONE) && SAME(SD_TREND_DOUBLE_UP, TREND_DOUBLE_UP) &&
                   SAME(SD_TREND_SINGLE_UP, TREND_SINGLE_UP) && SAME(SD_TREND_FORTY_FIVE_UP, TREND_FORTY_FIVE_UP) &&
                   SAME(SD_TREND_FLAT, TREND_FLAT) && SAME(SD_TREND_FORTY_FIVE_DOWN, TREND_FORTY_FIVE_DOWN) &&
                   SAME(SD_TREND_SINGLE_DOWN, TREND_SINGLE_DOWN) && SAME(SD_TREND_DOUBLE_DOWN, TREND_DOUBLE_DOWN) &&
                   SAME(SD_TREND_NOT_COMPUTABLE, TREND_NOT_COMPUTABLE) &&
                   SAME(SD_TREND_RATE_OUT_OF_RANGE, TREND_RATE_OUT_OF_RANGE), "trend numbering");
_Static_assert(SAME(SD_TIER_NONE, AE_TIER_NONE) && SAME(SD_TIER_HIGH_ALARM, AE_TIER_HIGH_ALARM) &&
                   SAME(SD_TIER_HIGH_WARNING, AE_TIER_HIGH_WARNING) && SAME(SD_TIER_LOW_WARNING, AE_TIER_LOW_WARNING) &&
                   SAME(SD_TIER_LOW_ALARM, AE_TIER_LOW_ALARM), "alarm tier numbering");

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
/* Under s_mux. */
static cygm_sd_status_t s_st;
static uint8_t s_req;                   /* REQ_*: asked for off core_net, served by core_net */
static bool s_format_asked;             /* cygm_sd_format() accepted it; core_net clears it when the format ends */

/* core_net only, but where noted. */
static bool s_started;
static cygm_sd_status_t s_view;         /* the working copy publish() copies into s_st */
static sd_machine_t s_m;
static sd_buf_t s_bk;
static char *s_buf;                     /* PSRAM, SD_BUF_SIZE */
static char *s_held;                    /* PSRAM, SD_ROW_MAX: a new day's first row, waiting for the flush */
static size_t s_held_len;
static uint32_t s_held_day;
static int64_t s_free_ms;               /* when free space was last read */
static bool s_write_err_logged;         /* one warning per run of failed flushes */
static bool s_fault_applied;
static sd_prune_sched_t s_prune;
static uint32_t s_pruned;               /* day files deleted since boot (read by the console) */
static SemaphoreHandle_t s_card_lock;   /* every file operation, the mount and the unmount; any task */
static SemaphoreHandle_t s_done;        /* given by core_net when an asked-for flush or probe was served */
static sdmmc_card_t *s_card;            /* under s_card_lock */

/* For `sd status`; written by core_net. */
static esp_err_t s_mount_err = ESP_ERR_INVALID_STATE;   /* no probe yet */
static uint32_t s_probes;
static int64_t s_probe_us;              /* how long the last mount attempt took */
static int64_t s_look_us;               /* after the last mount: the free-space read and the file count */
static size_t s_heap_before, s_heap_after;   /* internal free around the last successful mount */

/* ---------------- the status cache ---------------- */

static bool same(const cygm_sd_status_t *a, const cygm_sd_status_t *b)
{
    return a->state == b->state && a->logging == b->logging && a->total_mb == b->total_mb &&
           a->free_mb == b->free_mb && a->rows_saved == b->rows_saved && a->rows_lost == b->rows_lost &&
           a->day_files == b->day_files && a->last_save == b->last_save && a->format_result == b->format_result;
}

/* Any task: the published state is FORMATTING. */
static bool formatting(void)
{
    taskENTER_CRITICAL(&s_mux);
    const bool f = s_st.state == CYGM_SD_FORMATTING;
    taskEXIT_CRITICAL(&s_mux);
    return f;
}

/* core_net: s_view into the cache, the seq moved only by a visible change. */
static void publish(void)
{
    s_view.state = s_m.state;
    if (s_m.state != CYGM_SD_MOUNTED) {
        s_view.total_mb = 0;
        s_view.free_mb = 0;
        s_view.day_files = 0;
    }
    taskENTER_CRITICAL(&s_mux);
    if (!same(&s_st, &s_view)) {
        s_view.seq = s_st.seq + 1;
        s_st = s_view;
    }
    taskEXIT_CRITICAL(&s_mux);
}

/* core_net: the snapshot's CYGM_FAULT_SD is up while the card is suspended. */
static void sync_fault(void)
{
    const bool want = s_m.state == CYGM_SD_SUSPENDED;
    if (want == s_fault_applied) return;
    CORE_LOCK();
    if (want) {
        g_core.faults |= CYGM_FAULT_SD;
    } else {
        g_core.faults &= ~(uint32_t)CYGM_FAULT_SD;
    }
    CORE_UNLOCK();
    s_fault_applied = want;
}

bool cygm_sd_status(cygm_sd_status_t *out)
{
    if (out == NULL) return false;
    taskENTER_CRITICAL(&s_mux);
    *out = s_st;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

uint32_t cygm_sd_seq(void) { return s_st.seq; }   /* one aligned 32-bit read */

static bool logging_on(void)
{
    int32_t v;
    return settings_cache_i(CYGM_SETTING_SYSTEM_SD_LOGGING, &v) ? v != 0 : true;   // the row's default
}

/* ---------------- the card (core_net, card lock held) ---------------- */

static size_t internal_free(void) { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL); }

/* Every probe of an empty slot fails, and the drivers log each failure as an error: quiet while probing. */
static void quiet_drivers(bool quiet)
{
    static const char *const tags[] = {"sdmmc_cmd",    "sdmmc_common", "sdmmc_init", "sdmmc_sd",
                                       "sdmmc_io",     "sdmmc_mmc",    "sdmmc_periph", "sdmmc_req",
                                       "vfs_fat_sdmmc", "vfs_fat",     "diskio_sdmmc"};
    for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) {
        esp_log_level_set(tags[i], quiet ? ESP_LOG_NONE : (esp_log_level_t)CONFIG_LOG_DEFAULT_LEVEL);
    }
}

static sd_mount_t classify(esp_err_t e)
{
    if (e == ESP_OK) return SD_MOUNT_OK;
    if (e == ESP_FAIL) return SD_MOUNT_NO_FS;          // the card answered; f_mount found no FAT
    if (e == ESP_ERR_TIMEOUT) return SD_MOUNT_NO_CARD;  // nothing answered the card's start-up commands
    if (e == ESP_ERR_NO_MEM) return SD_MOUNT_NO_MEM;
    return SD_MOUNT_BAD_CARD;
}

static void read_free(int64_t now_ms)
{
    uint64_t total = 0, free_b = 0;
    if (esp_vfs_fat_info(SD_MOUNT_POINT, &total, &free_b) == ESP_OK) s_view.free_mb = (uint32_t)(free_b / MIB);
    s_free_ms = now_ms;
}

static uint16_t count_day_files(void)
{
    DIR *d = opendir(SD_MOUNT_POINT);
    if (d == NULL) return 0;
    uint32_t n = 0;
    const struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (sd_day_name_ok(e->d_name)) n++;
    }
    closedir(d);
    return n > UINT16_MAX ? UINT16_MAX : (uint16_t)n;
}

static void unmount(void)
{
    if (s_card == NULL) return;
    esp_err_t e = esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_card);
    s_card = NULL;
    if (e != ESP_OK) ESP_LOGW(TAG, "Unmount: %s", esp_err_to_name(e));
}

static void slot_config(sdmmc_host_t *host, sdmmc_slot_config_t *slot)
{
    *host = (sdmmc_host_t)SDMMC_HOST_DEFAULT();
    // 1-bit only; SDMMC_HOST_FLAG_DEINIT_ARG stays (the host's deinit is called with the slot).
    host->flags &= ~(uint32_t)(SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_8BIT | SDMMC_HOST_FLAG_DDR);
    host->slot = SD_SLOT;
    host->max_freq_khz = SDMMC_FREQ_DEFAULT;
    *slot = (sdmmc_slot_config_t)SDMMC_SLOT_CONFIG_DEFAULT();
    slot->clk = SD_PIN_CLK;
    slot->cmd = SD_PIN_CMD;
    slot->d0 = SD_PIN_D0;
    slot->d1 = slot->d2 = slot->d3 = GPIO_NUM_NC;   // DAT3 is held up by core_sd_start(), not driven
    slot->d4 = slot->d5 = slot->d6 = slot->d7 = GPIO_NUM_NC;
    slot->width = 1;
    slot->flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
}

/* The normal mount never formats. `format`: the format's own config, kept by IDF for that mount and used by
 * esp_vfs_fat_sdcard_format_cfg() too, which takes the whole struct. */
static esp_vfs_fat_mount_config_t mount_config(bool format)
{
    const esp_vfs_fat_mount_config_t c = {
        .format_if_mount_failed = false,
        .max_files = SD_MAX_FILES,
        .allocation_unit_size = format ? FORMAT_AU_BYTES : 0,
    };
    return c;
}

/* One mount attempt with the normal config, card lock held: on success s_card, the size, the free space and the
 * day files, with the heap and the times `sd status` prints. `loud`: the drivers say why a card is refused. */
static esp_err_t mount_and_look(bool loud, int64_t now_ms)
{
    sdmmc_host_t host;
    sdmmc_slot_config_t slot;
    slot_config(&host, &slot);
    const esp_vfs_fat_mount_config_t cfg = mount_config(false);
    sdmmc_card_t *card = NULL;
    const size_t before = internal_free();
    const int64_t t0 = esp_timer_get_time();
    if (!loud) quiet_drivers(true);
    const esp_err_t err = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot, &cfg, &card);
    if (!loud) quiet_drivers(false);
    s_probe_us = esp_timer_get_time() - t0;
    const size_t after = internal_free();
    s_mount_err = err;
    s_probes++;
    if (err == ESP_OK) {
        s_card = card;
        s_heap_before = before;
        s_heap_after = after;
        s_view.total_mb = (uint32_t)((uint64_t)card->csd.capacity * (uint64_t)card->csd.sector_size / MIB);
        read_free(now_ms);   // the page shows the size from the mount on, not after the first flush
        s_view.day_files = count_day_files();
        s_look_us = esp_timer_get_time() - t0 - s_probe_us;
        sd_prune_ask(&s_prune);
    }
    return err;
}

/* One mount attempt. `loud`: asked for on the console, so the drivers say why a card is refused. */
static void probe(bool loud, int64_t now_ms)
{
    if (!core_mem_ok("card probe")) {
        sd_probe_skipped(&s_m, now_ms);
        return;
    }
    if (xSemaphoreTake(s_card_lock, pdMS_TO_TICKS(LOCK_WAIT_MS)) != pdTRUE) {
        sd_probe_skipped(&s_m, now_ms);
        return;
    }
    const uint8_t was = s_m.state;
    const esp_err_t err = mount_and_look(loud, now_ms);
    const uint8_t now_state = sd_after_probe(&s_m, classify(err), now_ms);
    if (err == ESP_OK && now_state != CYGM_SD_MOUNTED) unmount();   // cannot happen: a probe runs only unmounted
    xSemaphoreGive(s_card_lock);

    if (now_state == CYGM_SD_MOUNTED) {
        ESP_LOGI(TAG,
                 "Card mounted%s: %u MB, %u MB free, %u day files; internal heap %u -> %u (%d B); mount %lld ms, "
                 "free space and files %lld ms",
                 was == CYGM_SD_SUSPENDED ? " again" : "", (unsigned)s_view.total_mb, (unsigned)s_view.free_mb,
                 (unsigned)s_view.day_files, (unsigned)s_heap_before, (unsigned)s_heap_after,
                 (int)s_heap_before - (int)s_heap_after, (long long)(s_probe_us / 1000), (long long)(s_look_us / 1000));
    } else if (now_state != was || loud) {
        ESP_LOGI(TAG, "Card probe: %s (%s, %lld ms)", sd_state_name(now_state), esp_err_to_name(err),
                 (long long)(s_probe_us / 1000));
    }
}

/* Drop what is buffered and held, counting it lost: the card was suspended, or is about to be formatted. */
static void drop_rows(void)
{
    const uint32_t n = s_bk.rows + (s_held_len > 0 ? 1u : 0u);
    s_view.rows_lost += n;
    sd_buf_clear(&s_bk);
    s_held_len = 0;
    if (n) ESP_LOGW(TAG, "%u buffered rows not saved", (unsigned)n);
}

/* Write the buffer to its day file. A lock miss leaves everything as it is for the next pass. */
static void flush(int64_t now_ms)
{
    if (s_bk.len == 0 || s_m.state != CYGM_SD_MOUNTED) return;
    if (xSemaphoreTake(s_card_lock, pdMS_TO_TICKS(LOCK_WAIT_MS)) != pdTRUE) return;
    char path[SD_PATH_MAX] = "";
    bool ok = false, fresh = false;
    int err_no = 0;
    if (s_card != NULL && sd_day_path(s_bk.day, path, sizeof(path))) {
        errno = 0;
        FILE *f = fopen(path, "a");
        if (f != NULL) {
            // The position after an "a" open is not relied on: the header goes only into an empty file.
            const long at = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
            size_t want = 0, wrote = 0;
            if (at >= 0) {
                fresh = at == 0;
                if (fresh) {
                    want += sizeof(SD_HEADER) - 1;
                    wrote += fwrite(SD_HEADER, 1, sizeof(SD_HEADER) - 1, f);
                }
                want += s_bk.len;
                wrote += fwrite(s_buf, 1, s_bk.len, f);
            }
            err_no = errno;
            const bool closed = fclose(f) == 0;
            if (err_no == 0) err_no = errno;
            ok = at >= 0 && wrote == want && closed;
        } else {
            err_no = errno;
        }
    }
    if (ok) {
        s_view.rows_saved += s_bk.rows;
        s_view.last_save = time(NULL);
        if (fresh) {
            s_view.day_files = count_day_files();
            sd_prune_ask(&s_prune);   // the first flush of a new day file
        }
        if (now_ms - s_free_ms >= SD_FREE_EVERY_MS) read_free(now_ms);
        sd_buf_clear(&s_bk);
        s_write_err_logged = false;
    } else if (!s_write_err_logged) {
        s_write_err_logged = true;
        // FATFS can fail without an errno; the message must not claim a cause it does not have.
        ESP_LOGW(TAG, "Card write failed (%s): %s; the rows stay buffered",
                 path[0] ? path + sizeof(SD_MOUNT_POINT) : "no file", err_no ? strerror(err_no) : "no cause reported");
    }
    if (sd_after_flush(&s_m, ok, now_ms) == CYGM_SD_SUSPENDED) {
        unmount();
        ESP_LOGW(TAG, "Card suspended after %d failed writes in a row (removed, full or locked); next look in %lld s",
                 SD_SUSPEND_AFTER, (long long)((s_m.next_probe_ms - now_ms) / 1000));
        drop_rows();
    }
    xSemaphoreGive(s_card_lock);
}

/* The new day's held row goes into the buffer once the old day's rows are out. */
static bool take_held(int64_t now_ms)
{
    if (s_held_len == 0 || s_bk.len != 0 || s_m.state != CYGM_SD_MOUNTED) return false;
    memcpy(s_buf, s_held, s_held_len);
    sd_buf_appended(&s_bk, s_held_day, s_held_len, now_ms);
    s_held_len = 0;
    return true;
}

static void flush_all(int64_t now_ms)
{
    flush(now_ms);
    if (take_held(now_ms)) flush(now_ms);
}

/* Today's local date as sd_day() numbers it; 0 while the clock is not set. */
static uint32_t today(void)
{
    const time_t now = time(NULL);
    struct tm lt;
    if (!tz_time_plausible(now) || localtime_r(&now, &lt) == NULL) return 0;
    return sd_day(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
}

/* One pass of the SD_KEEP_DAYS rule (sd_rules.h): a scan of the root, then the oldest day files over the limit
 * deleted, at most SD_PRUNE_MAX. Only names sd_day_name_ok() accepts are ever deleted; today's file and the
 * buffered rows' file never are. `forced`: `sd prune`, whatever the schedule says. */
static void prune(int64_t now_ms, bool forced)
{
    if (s_m.state != CYGM_SD_MOUNTED || !(forced || sd_prune_due(&s_prune, now_ms))) return;
    if (xSemaphoreTake(s_card_lock, pdMS_TO_TICKS(LOCK_WAIT_MS)) != pdTRUE) return;   // asked still: next pass
    const int64_t t0 = esp_timer_get_time();
    sd_prune_t p;
    sd_prune_begin(&p, today(), s_bk.len ? s_bk.day : s_held_len ? s_held_day : 0);
    bool listed = false;
    uint32_t gone = 0, refused = 0;
    if (s_card != NULL) {
        DIR *d = opendir(SD_MOUNT_POINT);
        if (d != NULL) {
            const struct dirent *e;
            while ((e = readdir(d)) != NULL) sd_prune_offer(&p, e->d_name);
            closedir(d);
            listed = true;
        }
    }
    const size_t n = listed ? sd_prune_count(&p, SD_KEEP_DAYS) : 0;
    char first[SD_PATH_MAX] = "";
    for (size_t i = 0; i < n; i++) {
        char path[SD_PATH_MAX];
        if (!sd_day_path(p.oldest[i], path, sizeof(path))) continue;
        if (unlink(path) == 0) {
            if (!gone++) snprintf(first, sizeof(first), "%s", path + sizeof(SD_MOUNT_POINT));
        } else {
            refused++;
        }
    }
    xSemaphoreGive(s_card_lock);
    const uint32_t left = p.total - gone;
    sd_prune_ran(&s_prune, now_ms, listed && left > SD_KEEP_DAYS);
    if (!listed) return;
    s_pruned += gone;
    s_view.day_files = left > UINT16_MAX ? UINT16_MAX : (uint16_t)left;
    if (gone) read_free(now_ms);
    if (gone || refused || forced) {
        ESP_LOGI(TAG, "Card prune: %u of %u day files deleted (oldest %s), %u refused, %u left (keeping %d); %lld ms",
                 (unsigned)gone, (unsigned)p.total, gone ? first : "none", (unsigned)refused, (unsigned)left,
                 SD_KEEP_DAYS, (long long)((esp_timer_get_time() - t0) / 1000));
    }
}

/* ---------------- the format (core_net, card lock held) ---------------- */

/* Format the mounted card where it is: IDF unmounts FATFS, runs f_mkfs (FM_ANY, two FATs, FORMAT_AU_BYTES) and
 * mounts it back. */
static esp_err_t format_in_place(void)
{
    esp_vfs_fat_mount_config_t cfg = mount_config(true);
    return esp_vfs_fat_sdcard_format_cfg(SD_MOUNT_POINT, s_card, &cfg);
}

/* A card that will not mount: one mount that formats when FATFS finds no file system on it (FR_NO_FILESYSTEM or
 * FR_INT_ERR), then mounts it. A card that mounts after all (swapped, or a loose contact at the last probe) is
 * not formatted by that call: when its root holds anything it is formatted in place. */
static esp_err_t format_unmounted(void)
{
    sdmmc_host_t host;
    sdmmc_slot_config_t slot;
    slot_config(&host, &slot);
    esp_vfs_fat_mount_config_t cfg = mount_config(true);
    cfg.format_if_mount_failed = true;
    sdmmc_card_t *card = NULL;
    esp_err_t err = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot, &cfg, &card);
    if (err != ESP_OK) return err;
    s_card = card;
    DIR *d = opendir(SD_MOUNT_POINT);
    const bool empty = d != NULL && readdir(d) == NULL;
    if (d != NULL) closedir(d);
    if (!empty) err = format_in_place();
    return err;
}

/* Leave nothing mounted. When the remount inside esp_vfs_fat_sdcard_format_cfg() fails, IDF has already
 * unmounted the card, freed its struct and unregistered the path (and returns ESP_OK if f_mkfs itself worked):
 * esp_vfs_fat_info() then answers ESP_ERR_INVALID_STATE, and unmounting again would free the card twice. */
static void let_go(void)
{
    if (s_card == NULL) return;
    uint64_t total = 0, free_b = 0;
    if (esp_vfs_fat_info(SD_MOUNT_POINT, &total, &free_b) == ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "Card format: the remount after it failed; the card was released");
        s_card = NULL;
        return;
    }
    unmount();
}

/* The asked-for format, all of it on core_net, which it blocks (readings wait; the alarm engine runs on
 * core_tick). FORMATTING is published first, then the rows waiting for the card are dropped, the card is
 * formatted, released, and mounted once more with the normal config (never formatting), as a probe would. */
static void format_card(void)
{
    const int64_t t0 = core_now_ms();
    const uint8_t was = s_m.state;
    if (!sd_format_begin(&s_m, t0)) {
        s_view.format_result = CYGM_SD_FMT_FAILED;
        ESP_LOGW(TAG, "Card format not started: the card is %s now", sd_state_name(was));
        return;
    }
    s_view.format_result = CYGM_SD_FMT_NONE;
    drop_rows();
    publish();   // the page shows FORMATTING before core_net blocks
    sync_fault();

    esp_err_t err = ESP_ERR_TIMEOUT;
    bool touched = false;
    if (xSemaphoreTake(s_card_lock, pdMS_TO_TICKS(FORMAT_LOCK_MS)) == pdTRUE) {
        touched = true;
        err = was == CYGM_SD_MOUNTED ? (s_card ? format_in_place() : ESP_ERR_INVALID_STATE) : format_unmounted();
        let_go();
        xSemaphoreGive(s_card_lock);
    }
    const int64_t spent = core_now_ms() - t0;
    if (spent < FORMAT_SHOWN_MS) vTaskDelay(pdMS_TO_TICKS(FORMAT_SHOWN_MS - spent));

    const int64_t now_ms = core_now_ms();
    sd_mount_t r = was == CYGM_SD_MOUNTED ? SD_MOUNT_OK : SD_MOUNT_NO_FS;   // the lock was missed: as it was
    const char *mounted = "not tried";
    if (touched) {
        r = SD_MOUNT_NO_MEM;   // and the lock is missed now: no state to report, a probe looks again
        if (xSemaphoreTake(s_card_lock, pdMS_TO_TICKS(FORMAT_LOCK_MS)) == pdTRUE) {
            const esp_err_t m = mount_and_look(true, now_ms);
            xSemaphoreGive(s_card_lock);
            r = classify(m);
            mounted = esp_err_to_name(m);
        }
    }
    const uint8_t now_state = sd_after_format(&s_m, r, now_ms);
    const bool ok = touched && err == ESP_OK && now_state == CYGM_SD_MOUNTED;
    s_view.format_result = ok ? CYGM_SD_FMT_OK : CYGM_SD_FMT_FAILED;
    const long long ms = (long long)(core_now_ms() - t0);
    if (ok) {
        ESP_LOGI(TAG, "Card formatted in %lld ms: %u MB, %u MB free, %u day files", ms, (unsigned)s_view.total_mb,
                 (unsigned)s_view.free_mb, (unsigned)s_view.day_files);
    } else if (touched) {
        ESP_LOGW(TAG, "Card format failed in %lld ms (format %s, the mount after it %s); the card is %s now", ms,
                 esp_err_to_name(err), mounted, sd_state_name(now_state));
    } else {
        ESP_LOGW(TAG, "Card format not started in %lld ms: the card lock was busy; the card is %s", ms,
                 sd_state_name(now_state));
    }
}

/* ---------------- core_net ---------------- */

void core_sd_start(void)
{
    if (s_started) return;
    const gpio_config_t d3 = {
        .pin_bit_mask = 1ULL << SD_PIN_D3,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&d3);
    s_card_lock = xSemaphoreCreateMutex();
    s_done = xSemaphoreCreateBinary();
    s_buf = heap_caps_malloc(SD_BUF_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_held = heap_caps_malloc(SD_ROW_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_card_lock == NULL || s_done == NULL || s_buf == NULL || s_held == NULL) {
        ESP_LOGE(TAG, "No memory for the card service; readings are not saved to a card this boot");
        return;
    }
    const int64_t now_ms = core_now_ms();
    sd_machine_init(&s_m, now_ms);
    s_view.logging = logging_on();
    s_started = true;
    probe(false, now_ms);   // the boot probe: after the history, before Wi-Fi and the first fetch
    publish();
}

void core_sd_log_reading(int mgdl, int trend, time_t reading_t, int provider, int age_min, int rssi, int tier)
{
    if (!s_started) return;
    const bool logging = logging_on();
    const bool card_ok = s_m.state == CYGM_SD_MOUNTED;
    s_view.logging = logging;
    const time_t now = time(NULL);
    const bool clock = tz_time_plausible(now);
    struct tm lt;
    memset(&lt, 0, sizeof(lt));
    if (clock) localtime_r(&now, &lt);
    const uint32_t day = clock ? sd_day(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday) : 0;

    char row[SD_ROW_MAX];
    size_t n = 0;
    if (logging && card_ok && day != 0) {
        sd_row_t r = {
            .year = lt.tm_year + 1900, .mon = lt.tm_mon + 1, .mday = lt.tm_mday,
            .hour = lt.tm_hour, .min = lt.tm_min, .sec = lt.tm_sec,
            .mgdl = mgdl, .trend = trend, .epoch = (long long)reading_t, .provider = provider,
            .age_min = age_min, .rssi = rssi, .tier = tier,
            .heap_free = (uint32_t)internal_free(),
            .uptime_s = (uint32_t)(esp_timer_get_time() / 1000000),
        };
        core_battery_cell(&r.batt_mv, &r.batt_pct, &r.charging);
        n = sd_row_format(&r, row, sizeof(row));
    }
    switch (sd_add_decide(logging, card_ok, clock, &s_bk, s_held_len > 0, day, n)) {
    case SD_ADD_APPEND:
        memcpy(s_buf + s_bk.len, row, n);
        sd_buf_appended(&s_bk, day, n, core_now_ms());
        break;
    case SD_ADD_FLUSH_FIRST:
        memcpy(s_held, row, n);
        s_held_len = n;
        s_held_day = day;
        break;
    case SD_ADD_LOST_CLOCK:
    case SD_ADD_LOST_ROOM:
        s_view.rows_lost++;
        break;
    case SD_ADD_SKIP:
    default:
        break;
    }
    publish();
}

void core_sd_step(int64_t now_ms)
{
    if (!s_started) return;
    s_view.logging = logging_on();
    taskENTER_CRITICAL(&s_mux);
    const uint8_t req = s_req;
    const bool format_req = s_format_asked;
    s_req = 0;
    taskEXIT_CRITICAL(&s_mux);
    const bool flush_req = req & REQ_FLUSH, probe_req = req & REQ_PROBE, prune_req = req & REQ_PRUNE;

    if (format_req) {
        format_card();
        now_ms = core_now_ms();
        taskENTER_CRITICAL(&s_mux);
        s_format_asked = false;
        taskEXIT_CRITICAL(&s_mux);
    }
    if (s_m.state != CYGM_SD_MOUNTED && (probe_req || sd_probe_due(&s_m, now_ms))) probe(probe_req, now_ms);
    if (sd_flush_due(&s_bk, now_ms, s_held_len > 0, flush_req)) flush(now_ms);
    // A requested flush also writes a new day's held row, so a power off loses nothing buffered.
    if (take_held(now_ms) && flush_req) flush(now_ms);
    prune(now_ms, prune_req);
    publish();
    sync_fault();
    if (req) xSemaphoreGive(s_done);
}

/* ---------------- any task ---------------- */

/* REQ_* served by core_net: here at once on core_net, else posted and waited for. While a format holds
 * core_net nothing is posted: the answer is "not served" at once, so a restart or a power off never waits on it. */
static bool ask(uint8_t what, uint32_t timeout_ms)
{
    if (!s_started) return false;
    if (xTaskGetCurrentTaskHandle() == g_net_task) {
        const int64_t now_ms = core_now_ms();
        if ((what & REQ_PROBE) && s_m.state != CYGM_SD_MOUNTED) probe(true, now_ms);
        flush_all(now_ms);
        if (what & REQ_PRUNE) prune(now_ms, true);
        publish();
        sync_fault();
        return true;
    }
    if (formatting()) return false;
    xSemaphoreTake(s_done, 0);   // a give left by an earlier wait that timed out
    taskENTER_CRITICAL(&s_mux);
    s_req |= what;
    taskEXIT_CRITICAL(&s_mux);
    if (g_net_task) xTaskNotify(g_net_task, NET_EVT_SD, eSetBits);
    return xSemaphoreTake(s_done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

bool core_sd_flush_wait(uint32_t timeout_ms)
{
    const int64_t t0 = core_now_ms();
    const bool served = ask(REQ_FLUSH, timeout_ms);
    if (s_started) {
        ESP_LOGI(TAG, "Card flush asked for: %s in %lld ms", served ? "served" : "not served",
                 (long long)(core_now_ms() - t0));
    }
    return served;
}

bool core_sd_probe_wait(uint32_t timeout_ms) { return ask(REQ_FLUSH | REQ_PROBE, timeout_ms); }

bool core_sd_prune_wait(uint32_t timeout_ms) { return ask(REQ_FLUSH | REQ_PRUNE, timeout_ms); }

uint32_t core_sd_pruned(void) { return s_pruned; }

bool cygm_sd_format(void)
{
    if (!s_started) return false;
    taskENTER_CRITICAL(&s_mux);
    const uint8_t state = s_st.state;
    const bool ok = sd_format_ok(state, s_format_asked);
    if (ok) s_format_asked = true;
    taskEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "Card format asked for: %s (the card is %s)", ok ? "accepted" : "refused", sd_state_name(state));
    if (ok && g_net_task) xTaskNotify(g_net_task, NET_EVT_SD, eSetBits);
    return ok;
}

void core_sd_describe(char *out, size_t size)
{
    char card[96] = "card=none";
    if (s_card_lock != NULL && xSemaphoreTake(s_card_lock, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_card != NULL) {
            snprintf(card, sizeof(card), "card=%.8s bus=%u-bit freq_khz=%d size_mb=%u",
                     s_card->cid.name, (unsigned)sdmmc_host_get_slot_width(SD_SLOT), s_card->real_freq_khz,
                     (unsigned)((uint64_t)s_card->csd.capacity * (uint64_t)s_card->csd.sector_size / MIB));
        }
        xSemaphoreGive(s_card_lock);
    } else {
        snprintf(card, sizeof(card), "card=busy");
    }
    const int64_t now_ms = core_now_ms();
    const long long next_s = s_m.state == CYGM_SD_MOUNTED ? -1LL : (long long)((s_m.next_probe_ms - now_ms) / 1000);
    const long long prune_s = !s_prune.ran ? -1LL : (long long)((now_ms - s_prune.last_ms) / 1000);
    snprintf(out, size,
             "%s heap_before=%u heap_after=%u mount_cost=%d last_err=%s probes=%u probe_ms=%lld look_ms=%lld "
             "next_probe_s=%lld fails=%u susp_probes=%u buffered=%u/%u rows_buffered=%u held=%d prune_asked=%d "
             "last_prune_s_ago=%lld",
             card, (unsigned)s_heap_before, (unsigned)s_heap_after, (int)s_heap_before - (int)s_heap_after,
             esp_err_to_name(s_mount_err), (unsigned)s_probes, (long long)(s_probe_us / 1000),
             (long long)(s_look_us / 1000), next_s,
             (unsigned)s_m.fails, (unsigned)s_m.susp_probes, (unsigned)s_bk.len, (unsigned)SD_BUF_SIZE,
             (unsigned)s_bk.rows, s_held_len > 0 ? 1 : 0, s_prune.asked ? 1 : 0, prune_s);
}

/* Today's day file, "/sdcard/GYYMMDD.CSV"; false while the clock is not set. */
static bool today_path(char path[SD_PATH_MAX]) { return sd_day_path(today(), path, SD_PATH_MAX); }

bool core_sd_read_tail(char *buf, size_t cap, size_t *len, bool *from_start, char name[13], const char **why)
{
    *len = 0;
    *from_start = false;
    name[0] = '\0';
    *why = "";
    if (!s_started) {
        *why = "the card service did not start";
        return false;
    }
    char path[SD_PATH_MAX];
    if (!today_path(path)) {
        *why = "the clock is not set";
        return false;
    }
    snprintf(name, 13, "%s", path + sizeof(SD_MOUNT_POINT));
    if (formatting()) {
        *why = "the card is being formatted";
        return false;
    }
    if (xSemaphoreTake(s_card_lock, pdMS_TO_TICKS(TAIL_WAIT_MS)) != pdTRUE) {
        *why = "the card is busy";
        return false;
    }
    bool ok = false;
    if (s_card == NULL) {
        *why = "no card is mounted";
    } else {
        FILE *f = fopen(path, "r");
        if (f == NULL) {
            *why = "no file for today yet";
        } else {
            const long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
            const long start = size > (long)cap ? size - (long)cap : 0;
            if (size < 0 || fseek(f, start, SEEK_SET) != 0) {
                *why = "the file could not be read";
            } else {
                *len = fread(buf, 1, (size_t)(size - start), f);
                *from_start = start == 0;
                ok = *len == (size_t)(size - start);
                if (!ok) *why = "the read stopped short";
            }
            fclose(f);
        }
    }
    xSemaphoreGive(s_card_lock);
    return ok;
}

/* ---------------- the website's reads (W13 LIVE) ---------------- */

/* Card lock held: LIVE_OK while a card is mounted, else why not. A format answers as a suspended card does: the
 * card is there and will be back. */
static live_err_t card_ready(void)
{
    cygm_sd_status_t st;
    cygm_sd_status(&st);
    if (st.state == CYGM_SD_FORMATTING) return LIVE_ERR_SUSPENDED;
    if (s_card != NULL) return LIVE_OK;
    return st.state == CYGM_SD_SUSPENDED ? LIVE_ERR_SUSPENDED : LIVE_ERR_NO_CARD;
}

live_err_t core_sd_list(live_entry_t *out, size_t max, size_t *count)
{
    *count = 0;
    if (!s_started) return LIVE_ERR_NO_CARD;
    if (formatting()) return LIVE_ERR_SUSPENDED;   // core_net holds the lock for the whole format
    if (xSemaphoreTake(s_card_lock, pdMS_TO_TICKS(TAIL_WAIT_MS)) != pdTRUE) return LIVE_ERR_OPEN_FAILED;
    live_err_t e = card_ready();
    DIR *d = e == LIVE_OK ? opendir(SD_MOUNT_POINT) : NULL;
    if (e == LIVE_OK && d == NULL) e = LIVE_ERR_OPEN_FAILED;
    if (d != NULL) {
        const struct dirent *ent;
        while (*count < max && (ent = readdir(d)) != NULL) {
            if (!sd_day_name_ok(ent->d_name)) continue;
            // Asked right after readdir() for the same entry, the FAT driver answers stat() from what readdir()
            // just read: one pass over the directory, not one search per file.
            char path[SD_PATH_MAX];
            snprintf(path, sizeof(path), SD_MOUNT_POINT "/%.11s", ent->d_name);
            struct stat st;
            if (stat(path, &st) != 0 || st.st_size < 0) continue;
            live_entry_t *o = &out[(*count)++];
            for (int i = 0; i < LIVE_NAME_SIZE; i++) {
                const char c = ent->d_name[i];
                o->name[i] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
            }
            o->size = (uint32_t)st.st_size;
        }
        closedir(d);
    }
    xSemaphoreGive(s_card_lock);
    return e;
}

live_err_t core_sd_read(const char *name, uint32_t offset, void *buf, size_t len, size_t *got, uint32_t *size)
{
    *got = 0;
    *size = 0;
    if (!s_started) return LIVE_ERR_NO_CARD;
    if (name == NULL || !sd_day_name_ok(name)) return LIVE_ERR_BAD_NAME;
    char path[SD_PATH_MAX];
    snprintf(path, sizeof(path), SD_MOUNT_POINT "/%.11s", name);
    if (formatting()) return LIVE_ERR_SUSPENDED;
    if (xSemaphoreTake(s_card_lock, pdMS_TO_TICKS(TAIL_WAIT_MS)) != pdTRUE) return LIVE_ERR_READ_FAILED;
    live_err_t e = card_ready();
    if (e == LIVE_OK) {
        errno = 0;
        const int fd = open(path, O_RDONLY);
        if (fd < 0) {
            e = errno == ENOENT ? LIVE_ERR_NOT_FOUND : LIVE_ERR_OPEN_FAILED;
        } else {
            struct stat st;
            if (fstat(fd, &st) != 0 || st.st_size < 0) {
                e = LIVE_ERR_READ_FAILED;
            } else {
                *size = (uint32_t)st.st_size;
                const size_t want = offset >= *size ? 0 : (len < *size - offset ? len : *size - offset);
                if (want > 0 && lseek(fd, (off_t)offset, SEEK_SET) != (off_t)offset) {
                    e = LIVE_ERR_READ_FAILED;
                } else {
                    size_t done = 0;
                    while (done < want) {
                        const ssize_t r = read(fd, (char *)buf + done, want - done);
                        if (r <= 0) break;
                        done += (size_t)r;
                    }
                    *got = done;
                    if (done != want) e = LIVE_ERR_READ_FAILED;
                }
            }
            close(fd);
        }
    }
    xSemaphoreGive(s_card_lock);
    return e;
}

bool core_sd_is_today(const char *name)
{
    char path[SD_PATH_MAX];
    return name != NULL && today_path(path) && strcmp(path + sizeof(SD_MOUNT_POINT), name) == 0;
}

#endif /* !CONFIG_CYGM_MODEL_FAKE */
