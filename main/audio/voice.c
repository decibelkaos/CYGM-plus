#include "voice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "voice_compose.h"

#if CONFIG_CYGM_VOICE

#include "cygm_model.h"
#include "cygm_settings.h"
#include "cygm_weather.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "voice_bank.h"
#include "wx_codes.h"

_Static_assert(VOICE_SEQ_MAX <= AUDIO_SPEECH_MAX, "a composed sentence must fit the mixer's segment list");

#define VOICE_PARTITION_SUBTYPE  0x40
#define VOICE_VOLUME_DEFAULT     100     /* system.voice_volume's default, until the first read */
#define VOICE_MIN_GAP_MS         1000    /* between accepted requests */

static const char *TAG = "voice";

typedef enum { VOICE_LOADING = 0, VOICE_READY, VOICE_FAILED } voice_state_t;

/* The decoded bank, one PSRAM block: where each clip starts, how long it is, then every sample.
 * Nothing of it is in internal RAM. */
typedef struct {
    uint32_t off[VOICE_CLIP_COUNT];
    uint32_t len[VOICE_CLIP_COUNT];
    int16_t  pcm[];
} voice_pcm_t;

static volatile voice_state_t s_state;
static char                   s_why[48] = "loading";
static voice_pcm_t           *s_bank;
static uint32_t               s_total_samples;
static size_t                 s_psram_used;                 /* free PSRAM before minus after loading */
static int32_t                s_decode_ms, s_read_ms;
static int16_t                s_bank_peak;                  /* the loudest decoded sample, for the level */
static volatile uint8_t       s_volume = VOICE_VOLUME_DEFAULT;   /* the last good system.voice_volume */
static volatile bool          s_request;                    /* a weather report is wanted */
static portMUX_TYPE           s_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t                s_last_req_ms;                /* under s_mux */
static uint8_t                s_last_ids[VOICE_SEQ_MAX];    /* the last composed or said sequence */
static uint8_t                s_last_n;
static const char *volatile   s_outcome = "none yet";       /* of the last cygm_speak_weather() */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void fail(const char *why, bool error)
{
    snprintf(s_why, sizeof s_why, "%s", why);
    s_state = VOICE_FAILED;
    if (error) {
        ESP_LOGE(TAG, "voice bank not loaded: %s; spoken weather is off", why);
    } else {
        ESP_LOGW(TAG, "voice bank not loaded: %s; spoken weather is off", why);
    }
}

void voice_load(void)
{
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)VOICE_PARTITION_SUBTYPE, "voice");
    if (!part) {
        fail("no `voice` partition (flash the current partition table)", true);
        return;
    }
    const size_t free_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    const int64_t t0 = esp_timer_get_time();
    uint8_t head[VOICE_BANK_HEADER_BYTES];
    voice_bank_info_t info;
    if (esp_partition_read(part, 0, head, sizeof head) != ESP_OK) {
        fail("partition read failed", true);
        return;
    }
    voice_bank_err_t e = voice_bank_header(head, sizeof head, &info);
    if (e == VOICE_BANK_OK && info.total_bytes > part->size) {
        e = VOICE_BANK_TRUNCATED;
    }
    if (e != VOICE_BANK_OK) {
        fail(voice_bank_err_name(e), e != VOICE_BANK_EMPTY);
        return;
    }
    uint8_t *raw = heap_caps_malloc(info.total_bytes, MALLOC_CAP_SPIRAM);
    if (!raw) {
        fail("no PSRAM for the bank", true);
        return;
    }
    if (esp_partition_read(part, 0, raw, info.total_bytes) != ESP_OK) {
        heap_caps_free(raw);
        fail("partition read failed", true);
        return;
    }
    e = voice_bank_parse(raw, info.total_bytes, &info);
    if (e != VOICE_BANK_OK) {
        heap_caps_free(raw);
        fail(voice_bank_err_name(e), true);
        return;
    }
    s_read_ms = (int32_t)((esp_timer_get_time() - t0) / 1000);
    voice_pcm_t *bank = heap_caps_malloc(sizeof *bank + (size_t)info.total_samples * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!bank) {
        heap_caps_free(raw);
        fail("no PSRAM for the decoded clips", true);
        return;
    }
    const int64_t t1 = esp_timer_get_time();
    uint32_t at = 0;
    int32_t peak = 0;
    for (uint16_t i = 0; i < info.count; i++) {
        const voice_clip_t c = voice_bank_clip(&info, i);
        voice_adpcm_decode(info.data + c.offset, c.samples, bank->pcm + at);
        bank->off[i] = at;
        bank->len[i] = c.samples;
        for (uint32_t s = 0; s < c.samples; s++) {
            const int32_t a = bank->pcm[at + s] < 0 ? -bank->pcm[at + s] : bank->pcm[at + s];
            peak = a > peak ? a : peak;
        }
        at += c.samples;
    }
    s_bank_peak = (int16_t)(peak > 32767 ? 32767 : peak);
    s_decode_ms = (int32_t)((esp_timer_get_time() - t1) / 1000);
    heap_caps_free(raw);
    s_total_samples = info.total_samples;
    s_bank = bank;
    s_psram_used = free_before - heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    snprintf(s_why, sizeof s_why, "ready");
    s_state = VOICE_READY;
    ESP_LOGI(TAG, "voice bank ready: %u clips, %lu ms of speech, %u bytes of PSRAM, read+check %ld ms, decode %ld ms, "
             "peak %d", info.count, (unsigned long)(s_total_samples / 16), (unsigned)s_psram_used, (long)s_read_ms,
             (long)s_decode_ms, s_bank_peak);
}

int16_t voice_bank_peak(void)
{
    return s_state == VOICE_READY ? s_bank_peak : 0;
}

bool voice_segment(uint8_t id, audio_seg_t *seg)
{
    /* Without a bank nothing resolves, pauses included: speech made only of pauses would count as
     * speaking and hold back a real request. */
    if (s_state != VOICE_READY) {
        return false;
    }
    if (id == VOICE_PAUSE_SHORT || id == VOICE_PAUSE_LONG) {
        const uint32_t ms = id == VOICE_PAUSE_SHORT ? VOICE_PAUSE_SHORT_MS : VOICE_PAUSE_LONG_MS;
        *seg = (audio_seg_t){ NULL, ms * (AUDIO_VOICE_RATE / 1000) };
        return true;
    }
    if (id >= VOICE_CLIP_COUNT) {
        return false;
    }
    *seg = (audio_seg_t){ s_bank->pcm + s_bank->off[id], s_bank->len[id] };
    return true;
}

static bool speak_ids(const uint8_t *ids, size_t n)
{
    if (s_state != VOICE_READY) {
        return false;
    }
    s_last_n = (uint8_t)(n < VOICE_SEQ_MAX ? n : VOICE_SEQ_MAX);
    memcpy(s_last_ids, ids, s_last_n);
    /* Read as speech starts, outside the audio task: a change applies to the next sentence, and a
     * getter that misses its 2 ms lock keeps the last good value. */
    int32_t v = 0;
    const bool ok = cygm_setting_get_i(CYGM_SETTING_SYSTEM_VOICE_VOLUME, &v);
    s_volume = audio_voice_volume_pick(ok, v, s_volume);
    return audio_speak_ids(ids, n, s_volume);
}

/* The clock part of a report, in its own frame so the snapshot is off the stack again before the
 * sentence is built (audio_watch's stack is the thinnest). A missed snapshot leaves out the time. */
static __attribute__((noinline)) void read_clock(voice_report_t *r)
{
    cygm_snapshot_t s;
    bool got = false;
    for (int tries = 0; tries < 5 && !(got = cygm_get_snapshot(&s)); tries++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    r->time_valid = got && s.time_valid;
    r->local_s = got ? (int64_t)s.now + s.utc_offset_s : 0;
    r->hour24 = got && s.hour24;
}

/* The weather and the clock; false when the weather could not be read. */
static bool read_report(voice_report_t *r)
{
    bool got = false;
    for (int tries = 0; tries < 5 && !(got = cygm_get_weather(&r->w)); tries++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (got) {
        read_clock(r);
    }
    return got;
}

void voice_service(void)
{
    if (!s_request) {
        return;
    }
    s_request = false;
    if (s_state != VOICE_READY) {
        return;
    }
    voice_report_t r;
    if (!read_report(&r)) {
        ESP_LOGW(TAG, "weather not readable (lock busy); nothing spoken");
        return;
    }
    uint8_t ids[VOICE_SEQ_MAX];
    const size_t n = voice_compose(&r, ids, sizeof ids);
    if (!speak_ids(ids, n)) {
        ESP_LOGI(TAG, "weather not spoken: an alarm is sounding");
    }
}

/* The admission checks every request goes through; NULL when it was posted. */
static const char *request_weather(void)
{
    if (s_state != VOICE_READY) {
        return s_state == VOICE_LOADING ? "voice bank still loading" : "voice bank not loaded";
    }
    if (audio_alarm_sounding()) {
        return "an alarm is sounding";
    }
    if (audio_speaking()) {
        return "already speaking";
    }
    const int64_t now = now_ms();
    bool too_soon;
    taskENTER_CRITICAL(&s_mux);
    too_soon = s_last_req_ms && now - s_last_req_ms < VOICE_MIN_GAP_MS;
    if (!too_soon) {
        s_last_req_ms = now;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (too_soon) {
        return "less than 1 s since the last request";
    }
    s_request = true;
    audio_watch_wake();
    return NULL;
}

void cygm_speak_weather(void)
{
    const char *why = request_weather();
    s_outcome = why ? why : "requested";
    if (why) {
        ESP_LOGI(TAG, "speak weather ignored: %s", why);
    }
}

bool cygm_voice_available(void)
{
    return s_state == VOICE_READY;
}

static void print_status(void)
{
    printf("VOICE state=%s clips=%d samples=%lu speech_ms=%lu psram_bytes=%u read_ms=%ld decode_ms=%ld volume=%u "
           "bank_peak=%d gain_q15=%ld speaking=%d alarm=%d last=",
           s_state == VOICE_READY ? "ready" : (s_state == VOICE_LOADING ? "loading" : "off"),
           s_state == VOICE_READY ? VOICE_CLIP_COUNT : 0, (unsigned long)s_total_samples,
           (unsigned long)(s_total_samples / 16), (unsigned)s_psram_used, (long)s_read_ms, (long)s_decode_ms, s_volume,
           s_bank_peak, (long)audio_voice_gain_q15(s_volume, s_bank_peak), audio_speaking(), audio_alarm_sounding());
    for (uint8_t i = 0; i < s_last_n; i++) {
        printf("%s%s", i ? "," : "", voice_clip_name(s_last_ids[i]));
    }
    printf(" why=\"%s\"\n", s_why);
}

/* The clip names of ids on one line, and how long they would take when the bank is loaded. */
static void print_ids(const char *tag, const uint8_t *ids, size_t n)
{
    uint32_t ms = 0;
    for (size_t i = 0; i < n && s_state == VOICE_READY; i++) {
        audio_seg_t seg;
        ms += voice_segment(ids[i], &seg) ? seg.samples / (AUDIO_VOICE_RATE / 1000) : 0;
    }
    if (s_state == VOICE_READY) {
        printf("%s %u clips, %lu ms:", tag, (unsigned)n, (unsigned long)ms);
    } else {
        printf("%s %u clips (length unknown: %s):", tag, (unsigned)n, s_why);
    }
    for (size_t i = 0; i < n; i++) {
        printf(" %s", voice_clip_name(ids[i]));
    }
    printf("\n");
}

/* `speak dry [HH:MM]`: the report `speak` would say now, printed and never played. HH:MM stands in
 * for the clock's hour and minute on the same day, to show either forecast at any time. */
static void speak_dry(const char *args)
{
    while (*args == ' ') {
        args++;
    }
    int hh = 0, mm = 0;
    const bool at = sscanf(args, "%d:%d", &hh, &mm) == 2;
    if ((args[0] && !at) || (at && (hh < 0 || hh > 23 || mm < 0 || mm > 59))) {
        printf("usage: speak dry [HH:MM]   (prints the clips, plays nothing)\n");
        return;
    }
    voice_report_t r;
    if (!read_report(&r)) {
        printf("SPEAK dry: weather not readable (lock busy)\n");
        return;
    }
    if (at && r.time_valid) {
        const int64_t into_day = (r.local_s % 86400 + 86400) % 86400;
        r.local_s += (int64_t)hh * 3600 + (int64_t)mm * 60 - into_day;
    }
    voice_civil_t c = {0};
    voice_civil(r.local_s, &c);
    if (r.time_valid) {
        printf("SPEAK dry local=%04d-%02d-%02d %02d:%02d wday=%d%s clock_24h=%d", c.year, c.month, c.mday, c.hour,
               c.minute, c.wday, at ? " (HH:MM given)" : "", r.hour24);
    } else {
        printf("SPEAK dry local=unset%s clock_24h=%d", at ? " (HH:MM ignored)" : "", r.hour24);
    }
    printf(" weather valid=%d temp_f=%d cond=%d \"%s\" high_f=%d low_f=%d tmrw_valid=%d tmrw_high_f=%d tmrw_low_f=%d "
           "celsius=%d\n", r.w.valid, r.w.temp_f, r.w.condition, wx_condition_text(r.w.condition), r.w.high_f,
           r.w.low_f, r.w.tmrw_valid, r.w.tmrw_high_f, r.w.tmrw_low_f, r.w.celsius);
    uint8_t ids[VOICE_SEQ_MAX];
    print_ids("SPEAK dry", ids, voice_compose(&r, ids, sizeof ids));
}

/* Clip names or ids to ids; 0 after printing why when a name is unknown or there is none. */
static size_t parse_clips(const char *args, uint8_t *ids)
{
    char buf[160];
    strncpy(buf, args, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    size_t n = 0;
    char *save = NULL;
    for (char *t = strtok_r(buf, " ,", &save); t && n < VOICE_SEQ_MAX; t = strtok_r(NULL, " ,", &save)) {
        char *end = NULL;
        const long v = strtol(t, &end, 10);
        const int id = (*end == 0) ? (int)v : voice_clip_from_name(t);
        if (id < 0 || (id >= VOICE_CLIP_COUNT && id != VOICE_PAUSE_SHORT && id != VOICE_PAUSE_LONG)) {
            printf("SAY unknown clip '%s'\n", t);
            return 0;
        }
        ids[n++] = (uint8_t)id;
    }
    if (n == 0) {
        printf("usage: say [dry] <clip names or ids>, e.g. say dry the_weather_is_currently sixty one degrees\n");
    }
    return n;
}

bool voice_console_cmd(const char *cmd, const char *args)
{
    if (!strcmp(cmd, "help")) {
        printf("voice: speak | speak dry [HH:MM] | say <clip names or ids, pause, pause_long> | say dry [clips] |\n"
               "  voice [vol <10-100>]   (dry prints the clips and plays nothing)\n");
        return false;
    }
    const bool dry = !strncmp(args, "dry", 3) && (args[3] == ' ' || args[3] == 0);
    if (!strcmp(cmd, "speak")) {
        if (dry) {
            speak_dry(args + 3);
        } else if (args[0]) {
            printf("usage: speak | speak dry [HH:MM]   (nothing played)\n");
        } else {
            cygm_speak_weather();   /* the UI's own entry point */
            const char *outcome = s_outcome;
            printf("SPEAK %s%s\n", strcmp(outcome, "requested") ? "ignored: " : "", outcome);
        }
        return true;
    }
    if (!strcmp(cmd, "say")) {
        if (dry) {
            const char *rest = args + 3;
            while (*rest == ' ') {
                rest++;
            }
            uint8_t ids[VOICE_SEQ_MAX];
            size_t n;
            if (!rest[0] || strchr(rest, ':')) {
                speak_dry(rest);
            } else if ((n = parse_clips(rest, ids)) > 0) {
                print_ids("SAY dry", ids, n);
            }
            return true;
        }
        if (s_state != VOICE_READY) {
            printf("SAY ignored: %s\n", s_why);
            return true;
        }
        uint8_t ids[VOICE_SEQ_MAX];
        const size_t n = parse_clips(args, ids);
        if (n > 0) {
            printf("SAY %u clips: %s\n", (unsigned)n, speak_ids(ids, n) ? "posted" : "refused (an alarm is sounding)");
        }
        return true;
    }
    if (!strcmp(cmd, "voice")) {
        unsigned v = 0;
        if (sscanf(args, "vol %u", &v) == 1) {
            /* Through the settings service, so the Settings row and the next sentence agree. */
            const cygm_set_err_t err = cygm_setting_set_i(CYGM_SETTING_SYSTEM_VOICE_VOLUME, (int32_t)v);
            printf("VOICE vol %u: %s (system.voice_volume, 10-100 in steps of 10; used from the next sentence)\n", v,
                   err == CYGM_SET_OK ? "stored" : "refused");
        }
        print_status();
        return true;
    }
    return false;
}

#else /* !CONFIG_CYGM_VOICE */

#include "cygm_weather.h"

void voice_load(void)
{
}

void voice_service(void)
{
}

bool voice_segment(uint8_t id, audio_seg_t *seg)
{
    (void)id;
    (void)seg;
    return false;
}

int16_t voice_bank_peak(void)
{
    return 0;
}

bool voice_console_cmd(const char *cmd, const char *args)
{
    (void)args;
    if (!strcmp(cmd, "speak")) {
        cygm_speak_weather();   /* model/cygm_weather.c's logging version */
    }
    if (!strcmp(cmd, "speak") || !strcmp(cmd, "say") || !strcmp(cmd, "voice")) {
        printf("VOICE not built (CONFIG_CYGM_VOICE=n)\n");
        return true;
    }
    return false;
}

#endif
