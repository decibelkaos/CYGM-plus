#include "core_battery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/usb_serial_jtag.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#include "battery_log.h"

static const char *TAG = "BATTERY";

#define BAT_GPIO         5      /* ADC1_CH4: BAT+ through R26 over R27 100k (board doc, Power and Q8) */
#define BAT_ADC_FULL_MV  3100   /* the 12 dB range's top, for the uncalibrated fallback */

/* One reading as `battery hist` prints it. */
typedef struct {
    uint32_t t_s;          /* seconds since its boot */
    uint16_t raw;
    uint16_t pin_mv;
    uint16_t vbat_mv;
    uint16_t spread_mv;
    uint16_t smooth_mv;
    uint8_t  kind;         /* bat_kind_t */
    uint8_t  flags;        /* REC_* */
    int8_t   pct;          /* -1 with the USB symbol */
    uint8_t  boot;         /* the ring's boot number, low byte */
} bat_rec_t;

#define REC_USB       0x01
#define REC_PRESENT   0x02
#define REC_CHARGING  0x04
#define REC_CLIPPED   0x08
#define REC_SETTLING  0x10   /* taken in the first CORE_BATTERY_SETTLE_MS after boot: recorded, not used */
#define REC_IGNORED   0x20   /* an outlier ignored as a transient (battery_logic.h) */

/* The `battery hist` ring lives in RTC slow memory that a reset does not clear, so the readings
 * around a reset survive it. It is kept whenever its magic and checksum hold, whatever the reset
 * reason, and cleared only when they do not (the memory is random after the power has been off, as it
 * is on this board each time USB is pulled or plugged back; the battery-only log in NVS covers that).
 * The checksum is a word sum kept up to date record by record. The magic carries the ring's size, so a
 * firmware that changes the layout (an update is a software reset) starts a fresh ring instead of
 * reading the old one. */
#define RING_MAGIC  (0xBA770000u ^ (uint32_t)sizeof(bat_ring_t))
#define RING_BOOTS  16           /* reset reasons kept for the newest boots */

typedef struct {
    uint32_t  magic;
    uint32_t  count;                       /* records written since the ring was cleared */
    uint32_t  boot;                        /* boots since the ring was cleared, this one included */
    uint8_t   reason[RING_BOOTS];          /* esp_reset_reason_t of boot b at [b % RING_BOOTS] */
    bat_rec_t rec[CORE_BATTERY_HIST_N];    /* record i at [i % CORE_BATTERY_HIST_N] */
    uint32_t  sum;                         /* count + boot + the words of reason[] and rec[] */
} bat_ring_t;

static RTC_NOINIT_ATTR bat_ring_t s_ring;

static adc_oneshot_unit_handle_t s_adc;
static adc_channel_t s_chan;
static adc_cali_handle_t s_cali;
static const char *s_cali_name = "none";
static const char *s_ring_state = "?";   /* what the ring did at this boot, for `battery hist` */
static bool s_started, s_failed, s_read_fail_logged;
static SemaphoreHandle_t s_adc_lock;  /* the sampler and `battery probe` take turns on the ADC */
static int64_t s_next_ms;
static bat_state_t s_st;              /* core_tick only */
static volatile bool s_load_req;      /* set by core_battery_load_changed(), taken by the sampler */

void core_battery_load_changed(void) { s_load_req = true; }
static bat_log_session_t s_log_session;   /* core_tick only */
static bool s_log_store_failed;       /* logged once */
static volatile bool s_forget_req;    /* `battery forget`, applied by core_tick at the next reading */
static volatile bool s_clearlog_req;  /* `battery clearlog`, likewise */

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;   /* guards the four below */
static bat_view_t s_view = {false, -1, false};
static bat_rec_t s_cur;
static uint32_t s_count;              /* readings taken in this boot */
/* ... and s_ring after ring_open(), and s_log, which only core_tick writes */
static bat_log_t s_log;               /* the battery-only log (battery_log.h), as stored in NVS */

#define LOG_NVS_NS   "cygm"           /* the core's namespace (nvs_config.c, core_net.c) */
#define LOG_NVS_KEY  "bat_log"

static const char *reason_name(int r)
{
    switch (r) {
    case ESP_RST_POWERON:    return "poweron";
    case ESP_RST_EXT:        return "ext";
    case ESP_RST_SW:         return "sw";
    case ESP_RST_PANIC:      return "panic";
    case ESP_RST_INT_WDT:    return "int_wdt";
    case ESP_RST_TASK_WDT:   return "task_wdt";
    case ESP_RST_WDT:        return "wdt";
    case ESP_RST_DEEPSLEEP:  return "deepsleep";
    case ESP_RST_BROWNOUT:   return "brownout";
    case ESP_RST_SDIO:       return "sdio";
    case ESP_RST_USB:        return "usb";
    case ESP_RST_JTAG:       return "jtag";
    case ESP_RST_EFUSE:      return "efuse";
    case ESP_RST_PWR_GLITCH: return "pwr_glitch";
    case ESP_RST_CPU_LOCKUP: return "cpu_lockup";
    default:                 return "unknown";
    }
}

static uint32_t words_sum(const void *p, size_t n)
{
    uint32_t s = 0, w;
    for (size_t i = 0; i + sizeof(w) <= n; i += sizeof(w)) {
        memcpy(&w, (const uint8_t *)p + i, sizeof(w));
        s += w;
    }
    return s;
}

static uint32_t ring_sum(void)
{
    return s_ring.count + s_ring.boot + words_sum(s_ring.reason, sizeof(s_ring.reason)) +
           words_sum(s_ring.rec, sizeof(s_ring.rec));
}

/* Once, before the first reading: keep or clear the ring, and count this boot into it. */
static void ring_open(void)
{
    const esp_reset_reason_t why = esp_reset_reason();
    const bool valid = s_ring.magic == RING_MAGIC && s_ring.sum == ring_sum();
    s_ring_state = valid ? "kept" : "cleared (not valid)";
    taskENTER_CRITICAL(&s_mux);
    if (!valid) {
        memset(&s_ring, 0, sizeof(s_ring));
        s_ring.magic = RING_MAGIC;
    }
    s_ring.sum -= s_ring.boot + words_sum(s_ring.reason, sizeof(s_ring.reason));
    s_ring.boot++;
    s_ring.reason[s_ring.boot % RING_BOOTS] = (uint8_t)why;
    s_ring.sum += s_ring.boot + words_sum(s_ring.reason, sizeof(s_ring.reason));
    taskEXIT_CRITICAL(&s_mux);
}

/* Under s_mux. */
static void ring_push_locked(const bat_rec_t *rec)
{
    bat_rec_t *slot = &s_ring.rec[s_ring.count % CORE_BATTERY_HIST_N];
    s_ring.sum -= s_ring.count + words_sum(slot, sizeof(*slot));
    memcpy(slot, rec, sizeof(*slot));
    s_ring.count++;
    s_ring.sum += s_ring.count + words_sum(slot, sizeof(*slot));
}

/* Once, before the first reading: the battery-only log from NVS, or an empty one. */
static void log_load(void)
{
    nvs_handle_t h;
    size_t len = sizeof(s_log);
    esp_err_t err = nvs_open(LOG_NVS_NS, NVS_READONLY, &h);
    if (err == ESP_OK) {
        err = nvs_get_blob(h, LOG_NVS_KEY, &s_log, &len);
        nvs_close(h);
    }
    if (err != ESP_OK || !bat_log_valid(&s_log, (int)len)) bat_log_clear(&s_log);
    bat_log_session_init(&s_log_session);
}

/* core_tick only: s_log is not written meanwhile, so it is stored without the lock. */
static void log_store(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(LOG_NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, LOG_NVS_KEY, &s_log, sizeof(s_log));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK && !s_log_store_failed) {
        s_log_store_failed = true;
        ESP_LOGW(TAG, "Battery-only log not saved: %s (logged once per boot)", esp_err_to_name(err));
    }
}

static bool adc_start(void)
{
    adc_unit_t unit;
    if (adc_oneshot_io_to_channel(BAT_GPIO, &unit, &s_chan) != ESP_OK || unit != ADC_UNIT_1) {
        ESP_LOGE(TAG, "GPIO%d is not an ADC1 input", BAT_GPIO);
        return false;
    }
    const adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = ADC_UNIT_1, .ulp_mode = ADC_ULP_MODE_DISABLE};
    if (adc_oneshot_new_unit(&ucfg, &s_adc) != ESP_OK) {
        ESP_LOGE(TAG, "ADC1 unit not available");
        return false;
    }
    const adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    if (adc_oneshot_config_channel(s_adc, s_chan, &ccfg) != ESP_OK) {
        ESP_LOGE(TAG, "ADC1 channel %d not configured", (int)s_chan);
        return false;
    }
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    const adc_cali_curve_fitting_config_t cc = {
        .unit_id = ADC_UNIT_1, .chan = s_chan, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    if (adc_cali_create_scheme_curve_fitting(&cc, &s_cali) == ESP_OK) s_cali_name = "curve";
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    if (s_cali == NULL) {
        const adc_cali_line_fitting_config_t lc = {
            .unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
        if (adc_cali_create_scheme_line_fitting(&lc, &s_cali) == ESP_OK) s_cali_name = "line";
    }
#endif
    if (s_cali == NULL) s_cali_name = "raw";
    s_adc_lock = xSemaphoreCreateMutex();
    if (s_adc_lock == NULL) {
        ESP_LOGE(TAG, "no memory for the ADC lock");
        return false;
    }
    ring_open();
    log_load();
    ESP_LOGI(TAG,
             "ADC1 channel %d on GPIO%d, 12 dB, calibration %s%s; divider %d/%d; history ring %s, boot %lu (%s); "
             "battery-only log %d records",
             (int)s_chan, BAT_GPIO, s_cali_name,
             s_cali ? "" : " (the USB symbol stays: millivolts without calibration are a guess)", BAT_DIV_NUM,
             BAT_DIV_DEN, s_ring_state, (unsigned long)s_ring.boot, reason_name(esp_reset_reason()),
             bat_log_size(&s_log));
    return true;
}

/* One sample, for bat_take() and the probe: false when the read or the calibrated conversion fails,
 * and then neither value is used. Without a calibration scheme the millivolts are a linear guess. */
static bool sample(void *ctx, int *raw, int *pin_mv)
{
    (void)ctx;
    if (adc_oneshot_read(s_adc, s_chan, raw) != ESP_OK) return false;
    if (s_cali == NULL) {
        *pin_mv = *raw * BAT_ADC_FULL_MV / 4095;
        return true;
    }
    return adc_cali_raw_to_voltage(s_cali, *raw, pin_mv) == ESP_OK;
}

typedef enum { READ_OK, READ_FAILED, READ_BUSY } read_result_t;

/* 16 samples, back to back: about a millisecond, so one reading spans some 25 periods of the
 * 25 kHz backlight PWM and the trimmed mean averages its edges. READ_BUSY while `battery probe` holds
 * the ADC past the wait (its five ways take about 100 ms). */
static read_result_t take_reading(bat_reading_t *r)
{
    if (xSemaphoreTake(s_adc_lock, pdMS_TO_TICKS(250)) != pdTRUE) return READ_BUSY;
    const bool ok = bat_take(sample, NULL, s_cali != NULL, r);
    xSemaphoreGive(s_adc_lock);
    return ok ? READ_OK : READ_FAILED;
}

static uint16_t u16(int v) { return (uint16_t)(v < 0 ? 0 : v > 65535 ? 65535 : v); }

bool core_battery_step(int64_t now_ms)
{
    if (s_failed || now_ms < s_next_ms) return false;
    s_next_ms = now_ms + CORE_BATTERY_PERIOD_MS;
    if (!s_started) {
        if (!adc_start()) {
            s_failed = true;
            return false;
        }
        bat_init(&s_st);
        s_started = true;
    }
    if (s_load_req) {
        s_load_req = false;
        bat_trend_reset(&s_st);
    }
    if (s_forget_req) {
        s_forget_req = false;
        bat_forget(&s_st);
        ESP_LOGW(TAG, "Battery forgotten: the USB symbol until three cell readings");
    }
    if (s_clearlog_req) {
        s_clearlog_req = false;
        taskENTER_CRITICAL(&s_mux);
        bat_log_clear(&s_log);
        taskEXIT_CRITICAL(&s_mux);
        bat_log_session_init(&s_log_session);
        log_store();
        ESP_LOGW(TAG, "Battery-only log cleared");
    }
    bat_reading_t r;
    const read_result_t got = take_reading(&r);
    if (got == READ_BUSY) return false;
    if (got != READ_OK) {
        if (!s_read_fail_logged) {
            s_read_fail_logged = true;
            ESP_LOGW(TAG, "ADC read failed, reading skipped (logged once per boot)");
        }
        return false;
    }
    const bool usb = usb_serial_jtag_is_connected();
    const bool settling = now_ms < CORE_BATTERY_SETTLE_MS;
    bat_view_t v = s_view;
    bool changed = false;
    bat_rec_t rec;
    memset(&rec, 0, sizeof(rec));   /* the ring's checksum covers the padding too */
    rec.t_s = (uint32_t)(now_ms / 1000);
    rec.raw = u16(r.raw);
    rec.pin_mv = u16(r.pin_mv);
    rec.spread_mv = u16(r.spread_mv);
    if (settling) {
        rec.vbat_mv = u16(bat_vbat_mv(r.pin_mv));
        rec.kind = (uint8_t)bat_kind(&r);
    } else {
        changed = bat_update(&s_st, &r, usb, &v);
        if (s_st.ignored) ESP_LOGI(TAG, "Reading %d mV (%s) ignored as a transient", s_st.last_vbat_mv,
                                   bat_kind_name(s_st.last_kind));
        rec.vbat_mv = u16(s_st.last_vbat_mv);
        rec.smooth_mv = u16(s_st.last_smooth_mv);
        rec.kind = (uint8_t)s_st.last_kind;
    }
    rec.flags = (uint8_t)((usb ? REC_USB : 0) | (v.present ? REC_PRESENT : 0) | (v.charging ? REC_CHARGING : 0) |
                          (r.clipped ? REC_CLIPPED : 0) | (settling ? REC_SETTLING : 0) |
                          (!settling && s_st.ignored ? REC_IGNORED : 0));
    rec.pct = (int8_t)v.pct;

    /* The battery-only log: what it keeps, and when, is battery_log.h's. */
    const int log_mv = s_st.last_smooth_mv > 0 ? s_st.last_smooth_mv : s_st.last_vbat_mv;
    const bool save = !settling && !s_st.ignored && bat_log_due(&s_log_session, rec.t_s, usb, settling, log_mv);

    taskENTER_CRITICAL(&s_mux);
    rec.boot = (uint8_t)s_ring.boot;
    s_view = v;
    s_cur = rec;
    ring_push_locked(&rec);
    s_count++;
    if (save) {
        const bat_log_rec_t lr = {.t_s = rec.t_s,
                                  .vbat_mv = u16(log_mv),
                                  .pin_mv = rec.pin_mv,
                                  .pct = rec.pct,
                                  .kind = rec.kind};
        bat_log_append(&s_log, &s_log_session, lr);
    }
    taskEXIT_CRITICAL(&s_mux);
    if (save) log_store();

    if (changed) {
        char pct[16] = "";
        if (v.pct >= 0) snprintf(pct, sizeof(pct), ", %d%%", v.pct);
        ESP_LOGI(TAG, "%s%s%s (V_bat %d mV, %s, usb %d)", v.present ? "battery" : "USB symbol", pct,
                 v.charging ? ", charging" : "", s_st.last_vbat_mv, bat_kind_name(s_st.last_kind), usb);
    }
    return changed;
}

void core_battery_view(bat_view_t *out)
{
    taskENTER_CRITICAL(&s_mux);
    *out = s_view;
    taskEXIT_CRITICAL(&s_mux);
}

void core_battery_cell(int *mv, int *pct, bool *charging)
{
    taskENTER_CRITICAL(&s_mux);
    const bat_view_t v = s_view;
    const int smooth = s_cur.smooth_mv, reading = s_cur.vbat_mv;
    taskEXIT_CRITICAL(&s_mux);
    *mv = smooth > 0 ? smooth : reading;
    *pct = v.pct;
    *charging = v.charging;
}

void core_battery_status(char *out, size_t n)
{
    taskENTER_CRITICAL(&s_mux);
    const bat_rec_t rec = s_cur;
    const uint32_t count = s_count;
    taskEXIT_CRITICAL(&s_mux);
    if (count == 0) {
        snprintf(out, n, "bat=none");
        return;
    }
    char pct[16] = "";
    if (rec.pct >= 0) snprintf(pct, sizeof(pct), ",%d%%", rec.pct);
    snprintf(out, n, "bat=%s%s%s%s,%umV%s kind=%s", (rec.flags & REC_PRESENT) ? "present" : "absent", pct,
             (rec.flags & REC_CHARGING) ? ",chg" : "", (rec.flags & REC_USB) ? ",usb" : "", (unsigned)rec.vbat_mv,
             (rec.flags & REC_CLIPPED) ? ",clip" : "", bat_kind_name((bat_kind_t)rec.kind));
}

static void print_rec(const bat_rec_t *rec)
{
    printf("t=%lus boot=%u raw=%u pin=%umV vbat=%umV spread=%umV smooth=%umV usb=%d kind=%s present=%d pct=%d "
           "chg=%d clip=%d settling=%d ignored=%d\n",
           (unsigned long)rec->t_s, (unsigned)rec->boot, (unsigned)rec->raw, (unsigned)rec->pin_mv,
           (unsigned)rec->vbat_mv, (unsigned)rec->spread_mv, (unsigned)rec->smooth_mv, (rec->flags & REC_USB) ? 1 : 0,
           bat_kind_name((bat_kind_t)rec->kind), (rec->flags & REC_PRESENT) ? 1 : 0, rec->pct,
           (rec->flags & REC_CHARGING) ? 1 : 0, (rec->flags & REC_CLIPPED) ? 1 : 0,
           (rec->flags & REC_SETTLING) ? 1 : 0, (rec->flags & REC_IGNORED) ? 1 : 0);
}

/* ---- `battery probe`: GPIO5 read five ways back to back, for the bench, read only ---- */

typedef struct {
    const char *name;
    int  n;            /* samples */
    int  settle_us;    /* wait before the first sample */
    int  spacing_us;   /* wait between samples */
    bool dummy;        /* one conversion read and dropped first */
    bool median;       /* pin mV is the median; otherwise the trimmed mean, as the sampler takes it */
} probe_way_t;

#define PROBE_MAX 64

static const probe_way_t k_probe[] = {
    {"burst16", BAT_SAMPLES, 0, 0, false, false},
    {"median15_settle5ms", 15, 5000, 2000, false, true},
    {"median15_settle20ms", 15, 20000, 2000, false, true},
    {"burst64", PROBE_MAX, 0, 0, false, false},
    {"dummy_burst16", BAT_SAMPLES, 0, 0, true, false},
};

static int cmp_int(const void *a, const void *b)
{
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

/* The waits are busy loops (esp_rom_delay_us), exact to the microsecond; the five ways hold the
 * console task about 100 ms in all, and the sampler waits for the lock between them. */
static void probe_way(int index, const probe_way_t *w)
{
    int raw[PROBE_MAX], mv[PROBE_MAX], n = 0;
    if (xSemaphoreTake(s_adc_lock, pdMS_TO_TICKS(1000)) != pdTRUE) {
        printf("BAT probe %d %s: the ADC stayed busy\n", index, w->name);
        return;
    }
    if (w->dummy) {
        int v, m;
        (void)sample(NULL, &v, &m);   /* dropped whether it worked or not */
    }
    if (w->settle_us) esp_rom_delay_us((uint32_t)w->settle_us);
    for (int i = 0; i < w->n; i++) {
        if (i > 0 && w->spacing_us) esp_rom_delay_us((uint32_t)w->spacing_us);
        if (sample(NULL, &raw[n], &mv[n])) n++;   /* a failed sample is overwritten by the next */
    }
    xSemaphoreGive(s_adc_lock);
    if (n == 0) {
        printf("BAT probe %d %s: no sample read\n", index, w->name);
        return;
    }
    long raw_sum = 0;
    for (int i = 0; i < n; i++) raw_sum += raw[i];
    qsort(mv, (size_t)n, sizeof(int), cmp_int);
    const int trim = n / 4;
    long kept = 0;
    for (int i = trim; i < n - trim; i++) kept += mv[i];
    const int k = n - 2 * trim;
    const int pin = w->median ? mv[n / 2] : (int)((kept + k / 2) / k);
    printf("BAT probe %d %-19s n=%d raw_avg=%ld pin=%dmV (%s) spread=%dmV vbat=%dmV\n", index, w->name, n,
           (raw_sum + n / 2) / n, pin, w->median ? "median" : "trimmed mean", mv[n - trim - 1] - mv[trim],
           bat_vbat_mv(pin));
}

static void probe(void)
{
    printf("BAT probe GPIO5, calibration %s, divider %d/%d; spread is the trimmed spread (a quarter dropped "
           "each end)\n",
           s_cali_name, BAT_DIV_NUM, BAT_DIV_DEN);
    for (size_t i = 0; i < sizeof(k_probe) / sizeof(k_probe[0]); i++) probe_way((int)i + 1, &k_probe[i]);
}

static void print_hist(void)
{
    taskENTER_CRITICAL(&s_mux);
    const uint32_t count = s_ring.count, boot = s_ring.boot;
    uint8_t reason[RING_BOOTS];
    memcpy(reason, s_ring.reason, sizeof(reason));
    taskEXIT_CRITICAL(&s_mux);
    const uint32_t k = count < CORE_BATTERY_HIST_N ? count : CORE_BATTERY_HIST_N;
    printf("BAT hist %lu readings, %d s apart, oldest first, calibration %s, divider %d/%d, boot=%lu "
           "boot_reason=%s, ring %s at this boot\n",
           (unsigned long)k, CORE_BATTERY_PERIOD_MS / 1000, s_cali_name, BAT_DIV_NUM, BAT_DIV_DEN,
           (unsigned long)boot, reason_name(esp_reset_reason()), s_ring_state);
    printf("BAT boots:");
    for (uint32_t b = boot > RING_BOOTS - 1 ? boot - (RING_BOOTS - 1) : 1; b <= boot; b++) {
        printf(" %lu=%s", (unsigned long)b, reason_name(reason[b % RING_BOOTS]));
    }
    printf("\n");
    /* One record at a time under the lock; a record the sampler has overwritten while this printed is
     * skipped. */
    for (uint32_t i = count - k; i < count; i++) {
        bat_rec_t rec;
        taskENTER_CRITICAL(&s_mux);
        const bool kept = s_ring.count - i <= CORE_BATTERY_HIST_N;
        if (kept) rec = s_ring.rec[i % CORE_BATTERY_HIST_N];
        taskEXIT_CRITICAL(&s_mux);
        if (kept) print_rec(&rec);
    }
    /* The battery-only log, 584 B, copied under the lock in one go; then one summary line a boot. */
    bat_log_t log;
    taskENTER_CRITICAL(&s_mux);
    memcpy(&log, &s_log, sizeof(log));
    taskEXIT_CRITICAL(&s_mux);
    const int n = bat_log_size(&log);
    if (n == 0) printf("BAT saved: none\n");
    for (int i = 0; i < n; i++) {
        const bat_log_rec_t lr = bat_log_get(&log, i);
        printf("BAT saved: boot=%u t=%lus vbat=%umV pin=%umV pct=%d kind=%s\n", (unsigned)lr.boot,
               (unsigned long)lr.t_s, (unsigned)lr.vbat_mv, (unsigned)lr.pin_mv, lr.pct,
               bat_kind_name((bat_kind_t)lr.kind));
    }
    for (int i = 0; i < n;) {
        bat_log_run_t run;
        i = bat_log_run(&log, i, &run);
        printf("BAT run: boot=%u %d points, %lus..%lus (%lu min), %dmV -> %dmV, %d%% -> %d%%\n", (unsigned)run.boot,
               run.points, (unsigned long)run.first_t_s, (unsigned long)run.last_t_s,
               (unsigned long)((run.last_t_s - run.first_t_s + 30) / 60), run.first_vbat_mv, run.last_vbat_mv,
               run.first_pct, run.last_pct);
    }
}

void core_battery_command(const char *args)
{
    while (*args == ' ') args++;
    if (!s_started) {
        printf("BAT sampler not running%s\n", s_failed ? " (ADC start failed)" : " (fake model, or not yet ticked)");
        return;
    }
    if (strcmp(args, "forget") == 0) {
        s_forget_req = true;
        printf("BAT forget: the USB symbol from the next reading (within %d s) until three cell readings\n",
               CORE_BATTERY_PERIOD_MS / 1000);
        return;
    }
    if (strcmp(args, "hist") == 0) {
        print_hist();
        return;
    }
    if (strcmp(args, "probe") == 0) {
        probe();
        return;
    }
    if (strcmp(args, "clearlog") == 0) {
        s_clearlog_req = true;
        printf("BAT clearlog: the battery-only log is erased at the next reading (within %d s)\n",
               CORE_BATTERY_PERIOD_MS / 1000);
        return;
    }
    if (*args) {
        printf("usage: battery | battery hist | battery forget | battery probe | battery clearlog\n");
        return;
    }
    taskENTER_CRITICAL(&s_mux);
    const bat_rec_t rec = s_cur;
    taskEXIT_CRITICAL(&s_mux);
    printf("BAT calibration=%s ", s_cali_name);
    print_rec(&rec);
}
