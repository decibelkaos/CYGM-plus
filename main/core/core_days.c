/*
 * Past days (W15), the core's side: see core_days.h, the contract cygm_days.h and the rules days_rules.h.
 *
 * Locks. The status cache, the request generation and the card request sit under a spinlock (as
 * core_update.c keeps its status). The day's 1,600 points sit under s_buf_lock, a mutex taken by a request
 * that copies from the ring, by cygm_day_copy() and by core_net while it parses a piece or finishes a day;
 * none of them holds it across card I/O. Every write into the buffer checks, under that mutex, that its
 * request is still the newest one, so a day the user has stepped past never overwrites the one asked for
 * since. The list sits under s_list_lock. Order: s_buf_lock, then the ring lock; nothing takes them the
 * other way round.
 */
#include "sdkconfig.h"

#if !CONFIG_CYGM_MODEL_FAKE

#include <stdio.h>
#include <string.h>

#include "core_days.h"
#include "core_history.h"
#include "core_internal.h"
#include "core_sd.h"
#include "cygm_days.h"
#include "cygm_sd.h"
#include "days_rules.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "live_rules.h"
#include "tz_rules.h"

static const char *TAG = "DAYS";

#define PIECE_SIZE     4096
#define STEP_BUDGET_US (300 * 1000)   /* one step's share of core_net */
#define ASK_WAIT_MS    50             /* the asking task's waits (the UI's timer) */
#define NET_WAIT_MS    1000           /* core_net's */
#define LS_MAX         2048           /* directory entries one card list reads (a 2.8-inch card keeps every day) */
#define RING_EVERY_MS  60000          /* the ring's part of the list is refreshed at most this often */

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
/* Under s_mux. */
static cygm_day_status_t s_st;
static uint32_t s_gen;                /* moves with every accepted request */
static bool s_card_req;               /* the newest request wants the card; core_net takes it */

static bool s_started;
static SemaphoreHandle_t s_buf_lock;  /* s_pts and what is written into it */
static cygm_point_t *s_pts;           /* PSRAM, DAYS_MAX_POINTS; allocated at the first request and kept */

/* core_net only. */
static char *s_piece;                 /* PSRAM, PIECE_SIZE; allocated at the first card read and kept */
static days_parser_t *s_parser;       /* PSRAM, with it */
static struct {
    bool     active;
    uint32_t gen;
    int32_t  day;
    time_t   start, end;
    char     name[DAYS_NAME_SIZE];
    uint32_t offset, size, pieces, steps;
    int64_t  t0_us, read_us;
} s_load;

/* The last card read, for the console. Written by core_net, read by the console: a print, nothing more. */
static struct {
    int32_t  day;
    uint8_t  state;
    uint32_t bytes, pieces, steps, rows, rejected, count;
    int64_t  took_ms, read_ms;
    int      err;
} s_rec;

/* The list. s_list under s_list_lock; the rest core_net only. One PSRAM block, allocated at the start. */
typedef struct {
    int32_t list[DAYS_LIST_MAX];
    int32_t ring[DAYS_LIST_MAX];      /* the dates the ring holds a reading on, newest first */
    int32_t card[DAYS_LIST_MAX];      /* the card's day files, newest first */
    int32_t dates[DAYS_LIST_MAX];     /* the ring's dates, oldest first, while they are checked */
    time_t  bounds[DAYS_LIST_MAX + 1];
    uint8_t present[DAYS_LIST_MAX];
} list_mem_t;
static SemaphoreHandle_t s_list_lock;
static list_mem_t *s_lm;
static size_t s_list_n, s_ring_n, s_card_n;
static bool s_list_built, s_card_retry;
static int32_t s_list_today;
static uint32_t s_sd_seq;
static uint8_t s_sd_state;
static uint16_t s_sd_files;
static int64_t s_ring_ms;

/* ---------------- the status ---------------- */

static uint32_t gen_now(void)
{
    taskENTER_CRITICAL(&s_mux);
    const uint32_t g = s_gen;
    taskEXIT_CRITICAL(&s_mux);
    return g;
}

/* Request `gen`'s result, unless a newer request replaced it. */
static bool settle(uint32_t gen, uint8_t state, uint8_t source, size_t count)
{
    taskENTER_CRITICAL(&s_mux);
    const bool mine = gen == s_gen;
    if (mine) {
        s_st.state = state;
        s_st.source = state == CYGM_DAY_READY ? source : CYGM_DAY_SRC_NONE;
        s_st.count = (uint16_t)count;
        s_st.seq++;
    }
    taskEXIT_CRITICAL(&s_mux);
    return mine;
}

bool cygm_day_status(cygm_day_status_t *out)
{
    if (out == NULL) return false;
    taskENTER_CRITICAL(&s_mux);
    *out = s_st;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

uint32_t cygm_day_seq(void) { return s_st.seq; }   /* one aligned 32-bit read */

/* ---------------- a request ---------------- */

bool cygm_day_request(int32_t yyyymmdd)
{
    if (!s_started) return false;
    const time_t now = time(NULL);
    if (!tz_time_plausible(now)) return false;   // no date to measure "the future" by
    const int32_t today = days_of(now, tz_utc_offset_s);
    if (!days_valid(yyyymmdd) || yyyymmdd > today) return false;
    time_t start, end;
    days_bounds(yyyymmdd, tz_utc_offset_s, &start, &end);
    if (xSemaphoreTake(s_buf_lock, pdMS_TO_TICKS(ASK_WAIT_MS)) != pdTRUE) return false;
    if (s_pts == NULL) {
        s_pts = heap_caps_malloc(DAYS_MAX_POINTS * sizeof(*s_pts), MALLOC_CAP_SPIRAM);
        if (s_pts == NULL) {
            xSemaphoreGive(s_buf_lock);
            ESP_LOGE(TAG, "No PSRAM for a day's readings (%u B)", (unsigned)(DAYS_MAX_POINTS * sizeof(*s_pts)));
            return false;
        }
    }
    cygm_sd_status_t sd;
    const bool mounted = cygm_sd_status(&sd) && sd.state == CYGM_SD_MOUNTED;
    bool card = days_source(start, yyyymmdd == today, core_history_oldest_time(), mounted) == DAYS_FROM_CARD;
    size_t n = 0;
    // A ring that stays busy is left to core_net, which copies it with a longer wait when no card answers.
    if (!card && !core_history_copy_range(s_pts, DAYS_MAX_POINTS, start, end, ASK_WAIT_MS, &n)) card = true;

    taskENTER_CRITICAL(&s_mux);
    s_gen++;
    s_st.day = yyyymmdd;
    s_st.start = start;
    s_st.end = end;
    s_st.state = card ? CYGM_DAY_LOADING : n ? CYGM_DAY_READY : CYGM_DAY_EMPTY;
    s_st.source = !card && n ? CYGM_DAY_SRC_MEMORY : CYGM_DAY_SRC_NONE;
    s_st.count = (uint16_t)n;
    s_card_req = card;
    s_st.seq++;
    taskEXIT_CRITICAL(&s_mux);
    xSemaphoreGive(s_buf_lock);
    if (card && g_net_task) xTaskNotify(g_net_task, NET_EVT_DAYS, eSetBits);
    return true;
}

size_t cygm_day_copy(cygm_point_t *out, size_t max)
{
    if (!s_started || out == NULL || max == 0) return 0;
    if (xSemaphoreTake(s_buf_lock, pdMS_TO_TICKS(ASK_WAIT_MS)) != pdTRUE) return 0;
    taskENTER_CRITICAL(&s_mux);
    const size_t n = s_st.state == CYGM_DAY_READY ? s_st.count : 0;
    taskEXIT_CRITICAL(&s_mux);
    const size_t k = n < max ? n : max;
    if (k) memcpy(out, s_pts, k * sizeof(*out));
    xSemaphoreGive(s_buf_lock);
    return k;
}

size_t cygm_day_list(int32_t *out, size_t max)
{
    if (!s_started || out == NULL || max == 0) return 0;
    if (xSemaphoreTake(s_list_lock, pdMS_TO_TICKS(ASK_WAIT_MS)) != pdTRUE) return 0;
    const size_t n = s_list_n < max ? s_list_n : max;
    memcpy(out, s_lm->list, n * sizeof(*out));
    xSemaphoreGive(s_list_lock);
    return n;
}

/* ---------------- a card read (core_net) ---------------- */

static void record(uint8_t state, size_t count, int err)
{
    s_rec.day = s_load.day;
    s_rec.state = state;
    s_rec.bytes = s_load.offset;
    s_rec.pieces = s_load.pieces;
    s_rec.steps = s_load.steps;
    s_rec.rows = s_parser ? s_parser->rows : 0;
    s_rec.rejected = s_parser ? s_parser->rejected : 0;
    s_rec.count = (uint32_t)count;
    s_rec.took_ms = (esp_timer_get_time() - s_load.t0_us) / 1000;
    s_rec.read_ms = s_load.read_us / 1000;
    s_rec.err = err;
    s_load.active = false;
}

/* The buffer, for core_net: false (and the read abandoned) when a newer request replaced this one. */
static bool hold_buffer(void)
{
    if (xSemaphoreTake(s_buf_lock, pdMS_TO_TICKS(NET_WAIT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "Day %ld: the buffer stayed busy; the read is dropped", (long)s_load.day);
        settle(s_load.gen, CYGM_DAY_FAILED, CYGM_DAY_SRC_NONE, 0);
        record(CYGM_DAY_FAILED, 0, -1);
        return false;
    }
    if (gen_now() != s_load.gen) {
        xSemaphoreGive(s_buf_lock);
        s_load.active = false;
        return false;
    }
    return true;
}

/* Buffer held: what the ring holds of the day. */
static size_t ring_part_of_day(void)
{
    size_t n = 0;
    core_history_copy_range(s_pts, DAYS_MAX_POINTS, s_load.start, s_load.end, NET_WAIT_MS, &n);
    return n;
}

/* No card, or no file for the day: whatever part of it the ring still holds. */
static void from_ring(live_err_t why)
{
    if (!hold_buffer()) return;
    const size_t n = ring_part_of_day();
    settle(s_load.gen, n ? CYGM_DAY_READY : CYGM_DAY_EMPTY, CYGM_DAY_SRC_MEMORY, n);
    xSemaphoreGive(s_buf_lock);
    ESP_LOGI(TAG, "Day %ld: %s on the card; %u readings from memory", (long)s_load.day, live_err_word(why),
             (unsigned)n);
    record(n ? CYGM_DAY_READY : CYGM_DAY_EMPTY, n, (int)why);
}

static void failed(live_err_t why, uint32_t size)
{
    settle(s_load.gen, CYGM_DAY_FAILED, CYGM_DAY_SRC_NONE, 0);
    ESP_LOGW(TAG, "Day %ld: %s at byte %u (file %u B, was %u B)", (long)s_load.day,
             why == LIVE_OK ? "the file shrank" : live_err_word(why), (unsigned)s_load.offset, (unsigned)size,
             (unsigned)s_load.size);
    record(CYGM_DAY_FAILED, 0, (int)why);
}

static void finish(void)
{
    if (!hold_buffer()) return;
    size_t n = days_parser_end(s_parser);
    uint8_t src = CYGM_DAY_SRC_CARD;
    if (n == 0) {   // a file with no usable row: what the ring holds, if anything
        n = ring_part_of_day();
        src = CYGM_DAY_SRC_MEMORY;
    }
    settle(s_load.gen, n ? CYGM_DAY_READY : CYGM_DAY_EMPTY, src, n);
    xSemaphoreGive(s_buf_lock);
    record(n ? CYGM_DAY_READY : CYGM_DAY_EMPTY, n, 0);
    ESP_LOGI(TAG, "Day %ld from the card: %u readings from %u rows (%u refused), %u B in %u pieces over %u steps, "
             "%lld ms (%lld ms in card reads)",
             (long)s_rec.day, (unsigned)n, (unsigned)s_rec.rows, (unsigned)s_rec.rejected, (unsigned)s_rec.bytes,
             (unsigned)s_rec.pieces, (unsigned)s_rec.steps, (long long)s_rec.took_ms, (long long)s_rec.read_ms);
}

static bool begin(uint32_t gen, int32_t day, time_t start, time_t end)
{
    if (s_piece == NULL) s_piece = heap_caps_malloc(PIECE_SIZE, MALLOC_CAP_SPIRAM);
    if (s_parser == NULL) s_parser = heap_caps_malloc(sizeof(*s_parser), MALLOC_CAP_SPIRAM);
    memset(&s_load, 0, sizeof(s_load));
    s_load.gen = gen;
    s_load.day = day;
    s_load.start = start;
    s_load.end = end;
    s_load.t0_us = esp_timer_get_time();
    if (s_piece == NULL || s_parser == NULL || !days_file_name(day, s_load.name)) {
        ESP_LOGE(TAG, "Day %ld: no PSRAM for the card read", (long)day);
        settle(gen, CYGM_DAY_FAILED, CYGM_DAY_SRC_NONE, 0);
        return false;
    }
    days_parser_init(s_parser, s_pts, DAYS_MAX_POINTS, start, end, tz_utc_offset_s);
    s_load.active = true;
    return true;
}

static void load_step(void)
{
    bool fresh = false;
    uint32_t gen = 0;
    int32_t day = 0;
    time_t start = 0, end = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_card_req) {
        s_card_req = false;
        fresh = true;
        gen = s_gen;
        day = s_st.day;
        start = s_st.start;
        end = s_st.end;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (fresh && s_load.active) {
        ESP_LOGI(TAG, "Day %ld: replaced by %ld after %u B", (long)s_load.day, (long)day, (unsigned)s_load.offset);
    }
    if (fresh && !begin(gen, day, start, end)) return;
    if (!s_load.active) return;
    if (gen_now() != s_load.gen) {
        s_load.active = false;
        return;
    }
    s_load.steps++;
    const int64_t t0 = esp_timer_get_time();
    for (;;) {
        size_t got = 0;
        uint32_t size = 0;
        const int64_t r0 = esp_timer_get_time();
        const live_err_t e = core_sd_read(s_load.name, s_load.offset, s_piece, PIECE_SIZE, &got, &size);
        s_load.read_us += esp_timer_get_time() - r0;
        if (s_load.offset == 0 && (e == LIVE_ERR_NOT_FOUND || e == LIVE_ERR_NO_CARD || e == LIVE_ERR_SUSPENDED)) {
            from_ring(e);
            return;
        }
        // Gone or shorter since the first piece (a format, a prune): the day ends FAILED, nothing left open.
        if (e != LIVE_OK || (s_load.offset > 0 && size < s_load.size)) {
            failed(e, size);
            return;
        }
        if (s_load.offset == 0) s_load.size = size;
        if (!hold_buffer()) return;
        days_parser_feed(s_parser, s_piece, got);
        xSemaphoreGive(s_buf_lock);
        s_load.offset += (uint32_t)got;
        s_load.pieces++;
        if (got == 0 || s_load.offset >= s_load.size) {
            finish();
            return;
        }
        if (esp_timer_get_time() - t0 >= STEP_BUDGET_US) break;
    }
    // More to read: the pass's wait falls through at once instead of waiting out its second.
    xTaskNotify(g_net_task, NET_EVT_DAYS, eSetBits);
}

/* ---------------- the list (core_net) ---------------- */

static void ring_part(int32_t today, int64_t now_ms)
{
    s_ring_ms = now_ms;
    const time_t oldest = core_history_oldest_time();
    if (oldest == 0) {
        s_ring_n = 0;
        return;
    }
    int32_t d = days_of(oldest, tz_utc_offset_s);
    const int32_t first_kept = days_add(today, -(DAYS_LIST_MAX - 1));
    if (d < first_kept) d = first_kept;
    size_t n = 0;
    for (; d != 0 && d <= today && n < DAYS_LIST_MAX; d = days_add(d, 1)) {
        s_lm->dates[n] = d;
        s_lm->bounds[n++] = days_local_to_utc(days_local_midnight(d), tz_utc_offset_s);
    }
    if (n == 0) {
        s_ring_n = 0;
        return;
    }
    s_lm->bounds[n] = days_local_to_utc(days_local_midnight(s_lm->dates[n - 1]) + 86400, tz_utc_offset_s);
    if (!core_history_days_present(s_lm->bounds, n, s_lm->present)) return;   // the old part stays a minute more
    size_t k = 0;
    for (size_t i = n; i-- > 0;) {
        if (s_lm->present[i]) s_lm->ring[k++] = s_lm->dates[i];
    }
    s_ring_n = k;
}

static void card_part(int32_t today)
{
    s_card_retry = false;
    s_card_n = 0;
    if (s_sd_state != CYGM_SD_MOUNTED) return;
    live_entry_t *ls = heap_caps_malloc(LS_MAX * sizeof(*ls), MALLOC_CAP_SPIRAM);
    int32_t *dates = heap_caps_malloc(LS_MAX * sizeof(*dates), MALLOC_CAP_SPIRAM);
    size_t count = 0, m = 0;
    const int64_t t0 = esp_timer_get_time();
    const live_err_t e = ls && dates ? core_sd_list(ls, LS_MAX, &count) : LIVE_ERR_OPEN_FAILED;
    for (size_t i = 0; e == LIVE_OK && i < count; i++) {
        const int32_t d = days_from_file_name(ls[i].name);
        if (d) dates[m++] = d;
    }
    if (e == LIVE_OK) {
        s_card_n = days_list_merge(NULL, 0, dates, m, today, s_lm->card, DAYS_LIST_MAX);
        ESP_LOGI(TAG, "Card list: %u day files, %u kept, in %lld ms", (unsigned)count, (unsigned)s_card_n,
                 (long long)((esp_timer_get_time() - t0) / 1000));
    } else {
        s_card_retry = true;   // tried again with the ring's next refresh
        ESP_LOGW(TAG, "Card list: %s", live_err_word(e));
    }
    heap_caps_free(ls);
    heap_caps_free(dates);
}

static void list_step(int64_t now_ms)
{
    const time_t now = time(NULL);
    if (!tz_time_plausible(now)) return;
    const int32_t today = days_of(now, tz_utc_offset_s);
    const bool new_day = !s_list_built || today != s_list_today;
    bool ring = new_day || now_ms - s_ring_ms >= RING_EVERY_MS;
    bool card = new_day || (s_card_retry && ring);
    const uint32_t seq = cygm_sd_seq();
    if (seq != s_sd_seq) {
        cygm_sd_status_t st;
        if (cygm_sd_status(&st)) {
            s_sd_seq = seq;
            // One rule for a mount, a format, a pruned file and a suspended card, whichever it was.
            if (st.state != s_sd_state || st.day_files != s_sd_files) card = true;
            s_sd_state = st.state;
            s_sd_files = st.day_files;
        }
    }
    if (!ring && !card) return;
    if (ring) ring_part(today, now_ms);
    if (card) card_part(today);
    if (xSemaphoreTake(s_list_lock, pdMS_TO_TICKS(NET_WAIT_MS)) != pdTRUE) return;
    s_list_n = days_list_merge(s_lm->ring, s_ring_n, s_lm->card, s_card_n, today, s_lm->list, DAYS_LIST_MAX);
    xSemaphoreGive(s_list_lock);
    if (card || new_day) {
        ESP_LOGI(TAG, "List: %u days (%u in memory, %u on the card)", (unsigned)s_list_n, (unsigned)s_ring_n,
                 (unsigned)s_card_n);
    }
    s_list_today = today;
    s_list_built = true;
}

/* ---------------- core_net ---------------- */

void core_days_start(void)
{
    if (s_started) return;
    s_buf_lock = xSemaphoreCreateMutex();
    s_list_lock = xSemaphoreCreateMutex();
    s_lm = heap_caps_calloc(1, sizeof(*s_lm), MALLOC_CAP_SPIRAM);
    if (s_buf_lock == NULL || s_list_lock == NULL || s_lm == NULL) {
        ESP_LOGE(TAG, "No memory for past days; the history page shows the live range only");
        return;
    }
    s_st.seq = 1;
    s_started = true;
}

void core_days_step(int64_t now_ms)
{
    if (!s_started) return;
    load_step();
    if (!s_load.active) list_step(now_ms);   // the list waits for a card read to end, so a step stays short
}

void core_days_describe(char *out, size_t size)
{
    static const char *const k_state[] = {"idle", "loading", "ready", "empty", "failed"};
    snprintf(out, size,
             "last_card_read day=%ld state=%s err=%s count=%u rows=%u refused=%u bytes=%u pieces=%u steps=%u "
             "took_ms=%lld card_read_ms=%lld list=%u ring_days=%u card_days=%u",
             (long)s_rec.day, s_rec.state <= CYGM_DAY_FAILED ? k_state[s_rec.state] : "?",
             s_rec.err > 0 ? live_err_word((live_err_t)s_rec.err) : s_rec.err < 0 ? "busy" : "none",
             (unsigned)s_rec.count, (unsigned)s_rec.rows, (unsigned)s_rec.rejected, (unsigned)s_rec.bytes,
             (unsigned)s_rec.pieces, (unsigned)s_rec.steps, (long long)s_rec.took_ms, (long long)s_rec.read_ms,
             (unsigned)s_list_n, (unsigned)s_ring_n, (unsigned)s_card_n);
}

#endif /* !CONFIG_CYGM_MODEL_FAKE */
