#include "audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "alarm_output.h"
#include "alarm_types.h"
#include "audio_decide.h"
#include "audio_player.h"
#include "board_config.h"
#include "voice.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define AUDIO_I2S_PORT          I2S_NUM_0
#define AUDIO_BLOCK_MS          5
#define AUDIO_BLOCK_FRAMES      (AUDIO_BLOCK_MS * AUDIO_FRAMES_PER_MS)
/* The DMA ring is the one buffer that must be internal RAM, so it is mono (the hardware copies the
 * sample into both slots) and as short as is safe: 12 x 5 ms = 3,840 bytes. The driver's free-buffer
 * queue holds desc_num - 1, so the writer runs 11 buffers (55 ms) ahead: that is how long the audio
 * task may be kept off the CPU before silence goes out. LVGL (priority 5, same core) renders for at
 * most 33 ms without yielding, so 22 ms spare. The same depth sets the stop latency: a request reaches
 * the speaker 55-60 ms later, plus the 5 ms fade. */
#define AUDIO_DMA_DESC          12
#define AUDIO_DMA_FRAMES        AUDIO_BLOCK_FRAMES
#define AUDIO_WRITE_TIMEOUT_MS  200
#define AUDIO_STALL_MS          2000
#define AUDIO_IDLE_STOP_MS      100
/* The audio task does not log on its normal path; the watcher logs, loads the voice bank and serves
 * speech requests. `audio heap` prints how much of each stack is ever used. The audio task's stack
 * is internal RAM. The watcher's is PSRAM (spec D.6 R4): it never writes flash, and its one flash
 * access, voice_load()'s esp_partition_read(), leaves the cache on only while code and rodata run
 * from PSRAM (IDF's SPI_FLASH_CACHE_NO_DISABLE); otherwise the flash driver disables the cache and
 * asserts that the caller's stack is internal. */
#define AUDIO_TASK_STACK        3072
#define AUDIO_WATCH_STACK       3584   /* PSRAM when the caps below allow, so no internal RAM */
#if CONFIG_SPIRAM_FETCH_INSTRUCTIONS && CONFIG_SPIRAM_RODATA
#define AUDIO_WATCH_STACK_CAPS  MALLOC_CAP_SPIRAM
#else
#define AUDIO_WATCH_STACK_CAPS  (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#endif
/* The engine repeats every 3 s. For this long after its last play an alarm "should sound" for the
 * watchdog and blocks speech; after it the alarm layer is released, which covers a play-once tone
 * the engine never follows with a silence. */
#define AUDIO_ENGINE_HOLD_MS    5000

static const char *TAG = "audio";

typedef struct {
    bool              alarm_set;
    cygm_alarm_kind_t alarm_kind;
    uint8_t           alarm_vol;
    bool              manual_set;
    bool              manual_tone;
    uint32_t          tone_hz;
    cygm_alarm_kind_t manual_kind;
    uint8_t           manual_vol;
    audio_wave_t      manual_wave;
    uint32_t          manual_frames;
    bool              stop;
    bool              cue_set;
    audio_cue_t       cue;
    bool              engine_set;      /* the alarm engine's latest call, play or silence */
    bool              engine_play;
    uint8_t           engine_tone;
    uint8_t           engine_vol;
    bool              speak_set;       /* clip ids, resolved to PSRAM pointers by the audio task */
    uint8_t           speak_n;
    uint8_t           speak_vol;
    uint8_t           speak_ids[AUDIO_SPEECH_MAX];
    bool              preview_set;     /* audio_preview_play() */
    bool              preview_stop;
    uint8_t           preview_tone;
    uint8_t           preview_vol;
} mail_t;

/* Everything the audio task owns that the DMA does not read, in one PSRAM block. */
typedef struct {
    audio_player_t pl;
    audio_random_t rnd;                    /* storage for the engine's random tone */
    audio_random_t prnd;                   /* the preview's: rewriting rnd would change a sounding alarm */
    audio_speech_t speech;                 /* clip ids resolved for audio_player_speak() */
    int16_t        stereo[AUDIO_BLOCK_FRAMES * 2];   /* the mixer renders L == R ... */
    int16_t        mono[AUDIO_BLOCK_FRAMES];         /* ... and one slot's worth goes to the DMA */
} audio_ctx_t;

static portMUX_TYPE      s_mux = portMUX_INITIALIZER_UNLOCKED;
static mail_t            s_mail;           /* requests, under s_mux */
static audio_stats_t     s_st;             /* counters, under s_mux */

static i2s_chan_handle_t s_chan;           /* audio task only */
static bool              s_enabled;        /* audio task only */
static audio_ctx_t      *s_ctx;            /* PSRAM; audio task only after audio_init() */
static int64_t           s_engine_play_ms; /* under s_mux: last alarm_output_play(), 0 after silence */
static size_t            s_heap_at_start;  /* internal free when audio_start() began */
static size_t            s_heap_after_start;
static size_t            s_heap_after_voice;
static bool              s_ctx_internal;   /* PSRAM was not available: the block went to internal RAM */

static volatile bool     s_open;
static volatile bool     s_stalled;
static volatile bool     s_fault_forced;   /* console "audio fault on": audio_ok() reads false */
static volatile bool     s_reinit;
static volatile bool     s_idle_stop;
static volatile uint8_t  s_master = AUDIO_MASTER_DEFAULT;
static volatile uint32_t s_dma_sent;
static volatile uint32_t s_underruns;
static volatile bool     s_speaking;       /* written by the audio task after each block */

static TaskHandle_t      s_audio_task;
static TaskHandle_t      s_watch_task;
static SemaphoreHandle_t s_init_done;
static esp_err_t         s_init_err = ESP_ERR_INVALID_STATE;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static const char *kind_name(cygm_alarm_kind_t k)
{
    const audio_pattern_t *p = audio_alarm_pattern(k);
    return p ? p->name : "none";
}

static const char *wave_name(audio_wave_t w)
{
    return w == AUDIO_WAVE_SINE ? "sine" : w == AUDIO_WAVE_SQUARE ? "square" : "pattern";
}

/* ---- I2S --------------------------------------------------------------------------------- */

static bool IRAM_ATTR on_sent(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    (void)h;
    (void)e;
    (void)ctx;
    s_dma_sent++;
    return false;
}

static bool IRAM_ATTR on_send_q_ovf(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    (void)h;
    (void)e;
    (void)ctx;
    s_underruns++;
    return false;
}

/* Must run on AUDIO_CORE: i2s_channel_init_std_mode() allocates the interrupt on the caller's core. */
static esp_err_t hw_open(void)
{
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(AUDIO_I2S_PORT, I2S_ROLE_MASTER);
    cc.dma_desc_num = AUDIO_DMA_DESC;
    cc.dma_frame_num = AUDIO_DMA_FRAMES;
    cc.auto_clear_after_cb = true;   /* an underrun sends zeros, never a stale piece of tone */
    esp_err_t err = i2s_new_channel(&cc, &s_chan, NULL);
    if (err != ESP_OK) {
        s_chan = NULL;
        return err;
    }
    /* 16-bit Philips, the same sample in both slots: the NS4168 plays the right slot with this
     * board's CTRL strap, and the other candidate part may pick either. Mono with both slots
     * selected makes the S3 hardware copy each sample into both (tx_mono + tx_chan_equal,
     * hal/i2s_hal.c), so the DMA buffers hold one slot only. No MCLK pin. */
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)PIN_I2S_BCLK,
            .ws = (gpio_num_t)PIN_I2S_WS,
            .dout = (gpio_num_t)PIN_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
        },
    };
    sc.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    const i2s_event_callbacks_t cb = { .on_sent = on_sent, .on_send_q_ovf = on_send_q_ovf };
    if ((err = i2s_channel_init_std_mode(s_chan, &sc)) == ESP_OK &&
        (err = i2s_channel_register_event_callback(s_chan, &cb, NULL)) == ESP_OK &&
        (err = i2s_channel_enable(s_chan)) == ESP_OK) {
        s_enabled = true;
        return ESP_OK;
    }
    i2s_del_channel(s_chan);
    s_chan = NULL;
    return err;
}

static void hw_close(void)
{
    if (!s_chan) {
        return;
    }
    if (s_enabled) {
        i2s_channel_disable(s_chan);
    }
    i2s_del_channel(s_chan);
    s_chan = NULL;
    s_enabled = false;
}

static void hw_reopen(void)
{
    hw_close();
    const esp_err_t err = hw_open();
    taskENTER_CRITICAL(&s_mux);
    s_st.restarts++;
    if (err != ESP_OK) {
        s_st.init_failures++;
    }
    taskEXIT_CRITICAL(&s_mux);
    s_open = err == ESP_OK;
    if (err == ESP_OK) {
        ESP_LOGW(TAG, "I2S channel re-initialised");
    } else {
        ESP_LOGE(TAG, "I2S re-init FAILED (%s): ALARMS ARE SILENT", esp_err_to_name(err));
    }
}

/* ---- audio task -------------------------------------------------------------------------- */

static void drain_mail(void)
{
    taskENTER_CRITICAL(&s_mux);
    const mail_t m = s_mail;
    s_mail.alarm_set = false;
    s_mail.manual_set = false;
    s_mail.stop = false;
    s_mail.cue_set = false;
    s_mail.engine_set = false;
    s_mail.speak_set = false;
    s_mail.preview_set = false;
    s_mail.preview_stop = false;
    taskEXIT_CRITICAL(&s_mux);

    audio_player_t *pl = &s_ctx->pl;
    if (m.alarm_set) {
        audio_player_alarm(pl, audio_alarm_pattern(m.alarm_kind), m.alarm_vol);
    }
    if (m.engine_set) {
        /* The random tone's steps are rewritten here, in the only task that reads them, and the
         * restart replaces whatever was playing from them. */
        audio_player_alarm_restart(pl, m.engine_play ? audio_tone_pattern(m.engine_tone, esp_random(), &s_ctx->rnd) : NULL,
                                   m.engine_vol);
    }
    if (m.stop) {
        audio_player_stop_manual(pl);
    }
    if (m.manual_set) {
        if (m.manual_tone) {
            audio_player_tone(pl, m.tone_hz, m.manual_vol, m.manual_wave, m.manual_frames);
        } else {
            audio_player_manual(pl, audio_alarm_pattern(m.manual_kind), m.manual_vol, m.manual_wave, m.manual_frames);
        }
    }
    if (m.preview_stop) {
        audio_player_stop_preview(pl);
    }
    if (m.preview_set) {
        audio_player_preview(pl, audio_tone_pattern(m.preview_tone, esp_random(), &s_ctx->prnd), m.preview_vol);
    }
    if (m.cue_set) {
        const audio_pattern_t *p = audio_cue_pattern(m.cue);
        if (p) {
            audio_player_cue(pl, p, audio_volume_scale(p->volume, s_master));
        }
    }
    /* Last, so an alarm or a test that arrived in the same block has already been applied and
     * the player refuses the speech. Clip ids become pointers into the PSRAM bank here. */
    if (m.speak_set) {
        audio_speech_t *sp = &s_ctx->speech;
        sp->count = 0;
        sp->volume = m.speak_vol;
        sp->bank_peak = voice_bank_peak();   /* a value set once at load: no lock, no wait */
        for (uint8_t i = 0; i < m.speak_n && i < AUDIO_SPEECH_MAX; i++) {
            if (voice_segment(m.speak_ids[i], &sp->seg[sp->count])) {
                sp->count++;
            }
        }
        if (!audio_player_speak(pl, sp)) {
            taskENTER_CRITICAL(&s_mux);
            s_st.speech_refused++;
            taskEXIT_CRITICAL(&s_mux);
        }
    }
}

static void audio_task(void *arg)
{
    audio_player_init(&s_ctx->pl);
    s_init_err = hw_open();
    s_open = s_init_err == ESP_OK;
    if (s_init_err != ESP_OK) {
        taskENTER_CRITICAL(&s_mux);
        s_st.init_failures++;
        taskEXIT_CRITICAL(&s_mux);
        ESP_LOGE(TAG, "I2S init FAILED (%s): ALARMS WILL BE SILENT until the watchdog re-opens it",
                 esp_err_to_name(s_init_err));
    } else {
        ESP_LOGI(TAG, "I2S%d up: %d Hz 16-bit, one sample copied to both slots, BCLK %d WS %d DOUT %d, ring "
                 "%d x %d ms (%d bytes), core %d prio %d", AUDIO_I2S_PORT, AUDIO_RATE_HZ, PIN_I2S_BCLK, PIN_I2S_WS,
                 PIN_I2S_DOUT, AUDIO_DMA_DESC, AUDIO_BLOCK_MS, AUDIO_DMA_DESC * AUDIO_DMA_FRAMES * 2, xPortGetCoreID(),
                 (int)uxTaskPriorityGet(NULL));
    }
    xSemaphoreGive(s_init_done);

    audio_player_t *pl = &s_ctx->pl;
    uint32_t idle_frames = 0;
    for (;;) {
        if (s_reinit) {
            s_reinit = false;
            hw_reopen();
        }
        drain_mail();

        const bool idle = audio_player_idle(pl);
        idle_frames = idle ? idle_frames + AUDIO_BLOCK_FRAMES : 0;
        if (s_chan && s_enabled && s_idle_stop && idle_frames >= AUDIO_IDLE_STOP_MS * AUDIO_FRAMES_PER_MS) {
            i2s_channel_disable(s_chan);
            s_enabled = false;
        } else if (s_chan && !s_enabled && (!idle || !s_idle_stop)) {
            s_enabled = i2s_channel_enable(s_chan) == ESP_OK;
        }

        audio_player_render(pl, s_ctx->stereo, AUDIO_BLOCK_FRAMES);
        s_speaking = audio_player_speaking(pl);
        for (int i = 0; i < AUDIO_BLOCK_FRAMES; i++) {
            s_ctx->mono[i] = s_ctx->stereo[2 * i];
        }
        if (!s_chan || !s_enabled) {
            vTaskDelay(pdMS_TO_TICKS(AUDIO_BLOCK_MS));
            continue;
        }
        size_t written = 0;
        const esp_err_t err =
            i2s_channel_write(s_chan, s_ctx->mono, sizeof s_ctx->mono, &written, AUDIO_WRITE_TIMEOUT_MS);
        taskENTER_CRITICAL(&s_mux);
        s_st.frames_written += written / sizeof(int16_t);
        if (err == ESP_ERR_TIMEOUT) {
            s_st.write_timeouts++;
        } else if (err != ESP_OK) {
            s_st.write_errors++;
        }
        s_st.source = (int)audio_player_source(pl);
        taskEXIT_CRITICAL(&s_mux);
    }
}

/* ---- watcher ----------------------------------------------------------------------------- */

#if CONFIG_CYGM_MODEL_FAKE
static void post_alarm(cygm_alarm_kind_t kind, uint8_t vol)
{
    taskENTER_CRITICAL(&s_mux);
    s_mail.alarm_set = true;
    s_mail.alarm_kind = kind;
    s_mail.alarm_vol = vol;
    taskEXIT_CRITICAL(&s_mux);
}
#endif

/* With the real data core the alarm engine is the only source of alarm sound: it calls
 * alarm_output_play() and alarm_output_silence() below, and this task only runs the watchdog.
 * The synthetic model has no engine, so for CONFIG_CYGM_MODEL_FAKE builds this task also turns
 * the snapshot's alarm_active into sound, which is what makes `fake 3` audible. */
static void watch_task(void *arg)
{
    /* The voice bank loads here, once, inside the boot cue's 500 ms; no task of its own. */
    const int64_t t0 = now_ms();
    voice_load();
    s_heap_after_voice = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (esp_reset_reason() == ESP_RST_POWERON) {
        const int64_t wait = 500 - (now_ms() - t0);
        if (wait > 0) {
            vTaskDelay(pdMS_TO_TICKS((uint32_t)wait));
        }
        audio_cue(AUDIO_CUE_BOOT);
    }
#if CONFIG_CYGM_MODEL_FAKE
    audio_decider_t d;
    audio_decider_init(&d, now_ms());
#endif
    audio_decision_t prev = { .kind = CYGM_ALARM_NONE };
    uint32_t last_sent = s_dma_sent;
    int64_t progress_ms = now_ms();
    int64_t next_poll = now_ms() + AUDIO_POLL_MS;
    for (;;) {
        /* Woken early by audio_watch_wake() for a speech request; otherwise every AUDIO_POLL_MS. */
        const int64_t left = next_poll - now_ms();
        if (left > 0) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS((uint32_t)left));
        }
        voice_service();
        const int64_t now = now_ms();
        if (now < next_poll) {
            continue;
        }
        next_poll = (next_poll + AUDIO_POLL_MS > now) ? next_poll + AUDIO_POLL_MS : now + AUDIO_POLL_MS;
#if CONFIG_CYGM_MODEL_FAKE
        cygm_snapshot_t snap;
        const bool ok = cygm_get_snapshot(&snap);
        const audio_decision_t o = audio_decide(&d, ok ? &snap : NULL, now, s_master);
        const bool want = o.kind != CYGM_ALARM_NONE;

        if (o.kind != prev.kind || o.volume != prev.volume) {
            post_alarm(o.kind, o.volume);
        }
        if (o.kind != prev.kind) {
            if (o.kind != CYGM_ALARM_NONE) {
                ESP_LOGW(TAG, "alarm %s -> %s at volume %u%s", kind_name(prev.kind), kind_name(o.kind), o.volume,
                         o.blind ? " (snapshot unreadable: failing loud)" : "");
            } else {
                ESP_LOGI(TAG, "alarm %s -> quiet", kind_name(prev.kind));
            }
        } else if (o.volume != prev.volume && o.kind != CYGM_ALARM_NONE) {
            ESP_LOGW(TAG, "alarm %s escalated to volume %u", kind_name(o.kind), o.volume);
        }
        if (o.blind && !prev.blind) {
            ESP_LOGE(TAG, "snapshot unreadable for over %d ms: %s", AUDIO_BLIND_AFTER_MS,
                     prev.kind != CYGM_ALARM_NONE ? "keeping the alarm sounding" : "sounding the data-gap pattern");
        } else if (!o.blind && prev.blind) {
            ESP_LOGW(TAG, "snapshot readable again");
        }
#else
        const bool ok = true;
        const audio_decision_t o = { .kind = CYGM_ALARM_NONE };
        /* Release the alarm layer 5 s after the engine's last play: a play-once tone the engine
         * never follows with a silence would otherwise hold back speech and cues for good. Done
         * under the lock alarm_output_play() stamps the time with, so a play arriving now is never
         * overwritten by this release. */
        bool released = false;
        taskENTER_CRITICAL(&s_mux);
        bool want = s_engine_play_ms != 0;
        if (want && now - s_engine_play_ms >= AUDIO_ENGINE_HOLD_MS) {
            s_engine_play_ms = 0;
            s_mail.engine_set = true;
            s_mail.engine_play = false;
            want = false;
            released = true;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (released) {
            ESP_LOGI(TAG, "alarm layer released: no engine play for %d ms", AUDIO_ENGINE_HOLD_MS);
        }
#endif

        /* Watchdog. The clock runs only while an alarm should sound, so a channel stopped by the
         * idle-stop mode is never mistaken for a stall. */
        const uint32_t sent = s_dma_sent;
        bool fire = false;
        if (sent != last_sent) {
            last_sent = sent;
            progress_ms = now;
            s_stalled = false;
        } else if (!want) {
            /* Not judged while nothing should sound, but an outstanding stall stays outstanding:
             * only DMA progress clears it, so audio_ok() cannot report a channel it never saw
             * recover. */
            progress_ms = now;
        } else if (now - progress_ms >= AUDIO_STALL_MS) {
            fire = true;
            s_stalled = true;
            progress_ms = now;
        }

        taskENTER_CRITICAL(&s_mux);
        if (!ok) {
            s_st.snapshot_failures++;
        }
        if (o.blind && !prev.blind) {
            s_st.blind_episodes++;
        }
        if (fire) {
            s_st.stalls++;
        }
        s_st.alarm_kind = o.kind;
        s_st.alarm_volume = o.volume;
        s_st.blind = o.blind;
        taskEXIT_CRITICAL(&s_mux);

        if (fire) {
            ESP_LOGE(TAG, "I2S transmit stalled for %d ms while an alarm should sound: re-initialising the channel",
                     AUDIO_STALL_MS);
            s_reinit = true;
        }
        prev = o;
    }
}

/* ---- public API -------------------------------------------------------------------------- */

esp_err_t audio_init(void)
{
    if (s_audio_task) {
        return s_init_err;
    }
    s_ctx = heap_caps_calloc(1, sizeof *s_ctx, MALLOC_CAP_SPIRAM);
    if (!s_ctx) {
        /* Sound matters more than the RAM budget: fall back rather than stay silent. */
        s_ctx = heap_caps_calloc(1, sizeof *s_ctx, MALLOC_CAP_INTERNAL);
        s_ctx_internal = s_ctx != NULL;
        ESP_LOGE(TAG, "no PSRAM for the mixer: %u bytes taken from internal RAM", (unsigned)sizeof *s_ctx);
    }
    s_init_done = xSemaphoreCreateBinary();
    if (!s_ctx || !s_init_done ||
        xTaskCreatePinnedToCore(audio_task, "audio", AUDIO_TASK_STACK, NULL, AUDIO_PRIO, &s_audio_task, AUDIO_CORE) !=
            pdPASS) {
        s_audio_task = NULL;
        ESP_LOGE(TAG, "audio task not created: ALARMS WILL BE SILENT");
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_init_done, pdMS_TO_TICKS(1000));
    vSemaphoreDelete(s_init_done);
    s_init_done = NULL;
    return s_init_err;
}

void audio_start(void)
{
    s_heap_at_start = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    audio_init();
    /* The first partition lookup maps the table into the cache (esp_mmu_map freezes the caches),
     * which asserts on a PSRAM stack: load it here, on the caller's internal stack, so voice_load()
     * in the watcher finds it cached. The fake build has no NVS init that would do it earlier. */
    esp_partition_find_first(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    if (!s_watch_task &&
        xTaskCreatePinnedToCoreWithCaps(watch_task, "audio_watch", AUDIO_WATCH_STACK, NULL, AUDIO_PRIO, &s_watch_task,
                                        AUDIO_CORE, AUDIO_WATCH_STACK_CAPS) != pdPASS) {
        /* Sound matters more than the RAM budget: fall back rather than stay silent. */
        if (xTaskCreatePinnedToCore(watch_task, "audio_watch", AUDIO_WATCH_STACK, NULL, AUDIO_PRIO, &s_watch_task,
                                    AUDIO_CORE) == pdPASS) {
            ESP_LOGE(TAG, "no PSRAM for the watcher's stack: %u bytes taken from internal RAM",
                     (unsigned)AUDIO_WATCH_STACK);
        } else {
            s_watch_task = NULL;
            ESP_LOGE(TAG, "alarm watcher not created: ALARMS WILL BE SILENT");
        }
    }
    s_heap_after_start = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
}

void audio_watch_wake(void)
{
    if (s_watch_task) {
        xTaskNotifyGive(s_watch_task);
    }
}

bool audio_ok(void)
{
    return s_open && !s_stalled && !s_fault_forced;
}

void audio_force_fault(bool on)
{
    s_fault_forced = on;
}

bool audio_fault_forced(void)
{
    return s_fault_forced;
}

bool audio_alarm_sounding(void)
{
    taskENTER_CRITICAL(&s_mux);
#if CONFIG_CYGM_MODEL_FAKE
    const bool sounding = s_st.alarm_kind != CYGM_ALARM_NONE;
#else
    const bool sounding = s_engine_play_ms != 0;
#endif
    taskEXIT_CRITICAL(&s_mux);
    return sounding;
}

bool audio_speak_ids(const uint8_t *ids, size_t n, uint8_t volume)
{
    if (!ids || n == 0 || audio_alarm_sounding()) {
        return false;
    }
    if (n > AUDIO_SPEECH_MAX) {
        n = AUDIO_SPEECH_MAX;
    }
    taskENTER_CRITICAL(&s_mux);
    s_mail.speak_set = true;
    s_mail.speak_n = (uint8_t)n;
    s_mail.speak_vol = volume;
    memcpy(s_mail.speak_ids, ids, n);
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

bool audio_speaking(void)
{
    return s_speaking;
}

static void post_tone(uint32_t hz, uint8_t vol, audio_wave_t wave, uint32_t frames)
{
    taskENTER_CRITICAL(&s_mux);
    s_mail.manual_set = true;
    s_mail.manual_tone = true;
    s_mail.tone_hz = hz;
    s_mail.manual_vol = vol;
    s_mail.manual_wave = wave;
    s_mail.manual_frames = frames;
    taskEXIT_CRITICAL(&s_mux);
}

void audio_tone(uint32_t freq_hz, uint8_t volume_pct)
{
    post_tone(freq_hz, volume_pct > 100 ? 100 : volume_pct, AUDIO_WAVE_SQUARE, 0);
}

void audio_stop(void)
{
    taskENTER_CRITICAL(&s_mux);
    s_mail.stop = true;
    s_mail.manual_set = false;
    s_mail.cue_set = false;
    s_mail.preview_set = false;
    taskEXIT_CRITICAL(&s_mux);
}

void audio_set_master_volume(uint8_t pct)
{
    s_master = pct > 100 ? 100 : pct;
}

uint8_t audio_get_master_volume(void)
{
    return s_master;
}

void audio_cue(audio_cue_t cue)
{
    taskENTER_CRITICAL(&s_mux);
    s_mail.cue_set = true;
    s_mail.cue = cue;
    taskEXIT_CRITICAL(&s_mux);
}

/* The pattern is resolved in the audio task, into the preview's own random scratch. */
void audio_preview_play(alarm_tone_t tone, uint8_t volume)
{
    taskENTER_CRITICAL(&s_mux);
    s_mail.preview_set = true;
    s_mail.preview_stop = false;
    s_mail.preview_tone = (uint8_t)tone;
    s_mail.preview_vol = volume > 100 ? 100 : volume;
    taskEXIT_CRITICAL(&s_mux);
}

void audio_preview_stop(void)
{
    taskENTER_CRITICAL(&s_mux);
    s_mail.preview_set = false;
    s_mail.preview_stop = true;
    taskEXIT_CRITICAL(&s_mux);
}

void audio_alarm_test(cygm_alarm_kind_t kind, uint32_t seconds, int volume, audio_wave_t wave)
{
    const audio_pattern_t *p = audio_alarm_pattern(kind);
    if (!p) {
        return;
    }
    const uint8_t vol = volume >= 0 ? (uint8_t)(volume > 100 ? 100 : volume)
                                    : (p->fixed_volume ? p->volume : audio_volume_scale(p->volume, s_master));
    taskENTER_CRITICAL(&s_mux);
    s_mail.manual_set = true;
    s_mail.manual_tone = false;
    s_mail.manual_kind = kind;
    s_mail.manual_vol = vol;
    s_mail.manual_wave = wave;
    s_mail.manual_frames = seconds * AUDIO_RATE_HZ;
    taskEXIT_CRITICAL(&s_mux);
}

/* ---- the alarm engine's outputs (main/core/alarm_output.h) ------------------------------ */

/* alarm_output_log.c supplies weak versions, and main is a static archive: nothing else would
 * make the linker load this object to replace them. main/CMakeLists.txt references this anchor
 * with -u so the strong definitions below are always the ones linked. */
const int cygm_audio_link_anchor = 1;

/* Called from the core's tick task with the engine lock held: post and return. One repetition
 * at exactly volume_pct; the engine has applied escalation and the urgent-low 100 %, so the
 * master volume is deliberately not applied here. */
void alarm_output_play(uint8_t tone, uint8_t volume_pct)
{
    taskENTER_CRITICAL(&s_mux);
    s_mail.engine_set = true;
    s_mail.engine_play = true;
    s_mail.engine_tone = tone;
    s_mail.engine_vol = volume_pct > 100 ? 100 : volume_pct;
    s_engine_play_ms = now_ms();
    s_st.engine_plays++;
    s_st.engine_tone = tone;
    s_st.engine_volume = s_mail.engine_vol;
    taskEXIT_CRITICAL(&s_mux);
}

void alarm_output_silence(void)
{
    taskENTER_CRITICAL(&s_mux);
    s_mail.engine_set = true;
    s_mail.engine_play = false;
    s_engine_play_ms = 0;
    s_st.engine_silences++;
    taskEXIT_CRITICAL(&s_mux);
}

void audio_get_stats(audio_stats_t *out)
{
    taskENTER_CRITICAL(&s_mux);
    *out = s_st;
    taskEXIT_CRITICAL(&s_mux);
    out->ok = audio_ok();
    out->dma_buffers_sent = s_dma_sent;
    out->underruns = s_underruns;
    out->master = s_master;
    out->idle_stop = s_idle_stop;
}

/* ---- console ----------------------------------------------------------------------------- */

static audio_wave_t parse_wave(const char *s)
{
    if (!strcmp(s, "sine")) {
        return AUDIO_WAVE_SINE;
    }
    if (!strcmp(s, "sq") || !strcmp(s, "square")) {
        return AUDIO_WAVE_SQUARE;
    }
    return AUDIO_WAVE_PATTERN;
}

/* Numbers fill nums[] in order; the word sine, sq or square sets *wave wherever it appears. */
static int parse_args(const char *args, long *nums, int max, audio_wave_t *wave)
{
    char buf[64];
    strncpy(buf, args, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    *wave = AUDIO_WAVE_PATTERN;
    int n = 0;
    char *save = NULL;
    for (char *t = strtok_r(buf, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
        const audio_wave_t w = parse_wave(t);
        if (w != AUDIO_WAVE_PATTERN) {
            *wave = w;
        } else if (n < max) {
            nums[n++] = strtol(t, NULL, 10);
        }
    }
    return n;
}

#if CONFIG_CYGM_MODEL_FAKE
#define SOUND_SOURCE "fake-watcher"
#else
#define SOUND_SOURCE "engine"
#endif

static void print_stats(void)
{
    static const char *const src[] = {"none", "alarm", "manual", "cue", "voice"};
    audio_stats_t st;
    audio_get_stats(&st);
    printf("AUDIO ok=%d source=%s rate=%d ring_ms=%d frames=%lu dma_buffers=%lu underruns=%lu write_timeouts=%lu "
           "write_errors=%lu restarts=%lu init_failures=%lu stalls=%lu playing=%s engine_plays=%lu "
           "engine_silences=%lu engine_tone=%u engine_vol=%u snapshot_failures=%lu blind=%d blind_episodes=%lu "
           "alarm=%s alarm_vol=%u master=%u idle=%s fault_forced=%d\n",
           st.ok, SOUND_SOURCE, AUDIO_RATE_HZ,
           AUDIO_DMA_DESC * AUDIO_DMA_FRAMES / AUDIO_FRAMES_PER_MS,
           (unsigned long)st.frames_written, (unsigned long)st.dma_buffers_sent, (unsigned long)st.underruns,
           (unsigned long)st.write_timeouts, (unsigned long)st.write_errors, (unsigned long)st.restarts,
           (unsigned long)st.init_failures, (unsigned long)st.stalls,
           (st.source >= 0 && st.source <= 4) ? src[st.source] : "?", (unsigned long)st.engine_plays,
           (unsigned long)st.engine_silences, st.engine_tone, st.engine_volume, (unsigned long)st.snapshot_failures,
           st.blind, (unsigned long)st.blind_episodes, kind_name(st.alarm_kind), st.alarm_volume, st.master,
           st.idle_stop ? "stop" : "zeros", s_fault_forced ? 1 : 0);
    /* Internal RAM is the project's limit. Stack use is the deepest the task has ever been. */
    const unsigned a_used = s_audio_task ? AUDIO_TASK_STACK - (unsigned)uxTaskGetStackHighWaterMark(s_audio_task) : 0;
    const unsigned w_used = s_watch_task ? AUDIO_WATCH_STACK - (unsigned)uxTaskGetStackHighWaterMark(s_watch_task) : 0;
    printf("AUDIO heap internal_free=%u internal_largest=%u psram_free=%u audio_start_took_internal=%d "
           "voice_load_took_internal=%d dma_ring_internal=%u mixer_block=%u_bytes_in_%s audio_stack=%u/%u "
           "watch_stack=%u/%u speech_refused=%lu\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (int)(s_heap_at_start - s_heap_after_start),
           s_heap_after_voice ? (int)(s_heap_after_start - s_heap_after_voice) : 0,
           (unsigned)(AUDIO_DMA_DESC * AUDIO_DMA_FRAMES * sizeof(int16_t)), (unsigned)sizeof(audio_ctx_t),
           s_ctx_internal ? "INTERNAL" : "psram", a_used, AUDIO_TASK_STACK, w_used, AUDIO_WATCH_STACK,
           (unsigned long)st.speech_refused);
}

static void real_alarm_note(void)
{
#if CONFIG_CYGM_MODEL_FAKE
    audio_stats_t st;
    audio_get_stats(&st);
    if (st.alarm_kind != CYGM_ALARM_NONE) {
        printf("AUDIO note: a real %s alarm is sounding and takes priority until it clears\n",
               kind_name(st.alarm_kind));
    }
#else
    taskENTER_CRITICAL(&s_mux);
    const bool sounding = s_engine_play_ms != 0 && now_ms() - s_engine_play_ms < AUDIO_ENGINE_HOLD_MS;
    taskEXIT_CRITICAL(&s_mux);
    if (sounding) {
        printf("AUDIO note: the alarm engine is sounding an alarm, which takes priority until it stops\n");
    }
#endif
}

bool audio_console_cmd(const char *cmd, const char *args)
{
    if (!strcmp(cmd, "help")) {
        printf("audio: tone <hz> <vol> [ms] [sq|sine] | tone 0 | alarmtest <kind 1-6> [s] [vol] [sq|sine] |\n"
               "  alarmplay <tone 0-27> <vol> | alarmplay stop | preview <tone 0-27> <vol> | preview stop |\n"
               "  cue <1-4> | vol [0-100] |\n"
               "  audio [idle zeros|stop | intr]   (kinds: 1 urgent_low 2 low 3 high 4 urgent_high\n"
               "  5 predicted_low 6 data_gap; cues: 1 boot 2 success 3 low_battery 4 shutdown)\n");
        return false;
    }
    if (!strcmp(cmd, "alarmplay")) {
        /* The engine's own entry points, so the bench hears exactly what the engine path plays. */
        if (!strcmp(args, "stop")) {
            alarm_output_silence();
            printf("ALARMPLAY stop\n");
            return true;
        }
        long a[2] = {-1, -1};
        audio_wave_t unused;
        parse_args(args, a, 2, &unused);
        if (a[0] < 0 || a[0] >= ALARM_TONE_COUNT || a[1] < 0 || a[1] > 100) {
            printf("usage: alarmplay <tone 0-%d> <vol 0-100> | alarmplay stop   (one repetition, as the engine plays it)\n",
                   ALARM_TONE_COUNT - 1);
            return true;
        }
        alarm_output_play((uint8_t)a[0], (uint8_t)a[1]);
        const audio_pattern_t *p = audio_tone_pattern((uint8_t)a[0], 1, &(audio_random_t){0});
        printf("ALARMPLAY tone=%ld name=%s vol=%ld%s\n", a[0], p->name, a[1],
               a[0] == ALARM_TONE_RANDOM ? " (drawn fresh on every play)" : "");
        return true;
    }
    if (!strcmp(cmd, "preview")) {
        /* audio_preview_play() and _stop(), the calls the tone picker makes. */
        if (!strcmp(args, "stop")) {
            audio_preview_stop();
            printf("PREVIEW stop\n");
            return true;
        }
        long a[2] = {-1, -1};
        audio_wave_t unused;
        parse_args(args, a, 2, &unused);
        if (a[0] < 0 || a[0] >= ALARM_TONE_COUNT || a[1] < 0 || a[1] > 100) {
            printf("usage: preview <tone 0-%d> <vol 0-100> | preview stop   (one repetition, under any alarm)\n",
                   ALARM_TONE_COUNT - 1);
            return true;
        }
        audio_preview_play((alarm_tone_t)a[0], (uint8_t)a[1]);
        const audio_pattern_t *p = audio_tone_pattern((uint8_t)a[0], 1, &(audio_random_t){0});
        printf("PREVIEW tone=%ld name=%s vol=%ld sound_ms=%lu\n", a[0], p->name, a[1],
               (unsigned long)audio_pattern_sound_ms(p));
        if (audio_alarm_sounding()) {
            printf("PREVIEW note: an alarm is sounding; a preview never plays over one and is dropped\n");
        }
        return true;
    }
    if (!strcmp(cmd, "tone")) {
        long a[3] = {0, 0, 1000};
        audio_wave_t wave;
        const int n = parse_args(args, a, 3, &wave);
        if (n >= 1 && a[0] == 0) {
            audio_stop();
            printf("TONE stop\n");
            return true;
        }
        if (n < 2 || a[0] < 20 || a[0] > AUDIO_MAX_HZ || a[1] < 0 || a[1] > 100 || a[2] < 1 || a[2] > 600000) {
            printf("usage: tone <hz 20-%d> <vol 0-100> [ms 1-600000, default 1000] [sq|sine]; tone 0 stops\n",
                   AUDIO_MAX_HZ);
            return true;
        }
        const unsigned hz = (unsigned)a[0], vol = (unsigned)a[1], ms = (unsigned)a[2];
        if (wave != AUDIO_WAVE_SINE) {
            wave = AUDIO_WAVE_SQUARE;
        }
        post_tone(hz, (uint8_t)vol, wave, ms * AUDIO_FRAMES_PER_MS);
        printf("TONE hz=%u vol=%u ms=%u wave=%s peak=%u\n", hz, vol, ms, wave_name(wave),
               audio_volume_to_amp((uint8_t)vol));
        real_alarm_note();
        return true;
    }
    if (!strcmp(cmd, "alarmtest")) {
        long a[3] = {0, 10, -1};
        audio_wave_t wave;
        parse_args(args, a, 3, &wave);
        const unsigned k = (unsigned)a[0], secs = (unsigned)a[1];
        const int vol = (int)a[2];
        const audio_pattern_t *p = (a[0] >= 1 && a[0] <= 6) ? audio_alarm_pattern((cygm_alarm_kind_t)k) : NULL;
        if (!p || a[1] < 1 || a[1] > 600 || a[2] < -1 || a[2] > 100) {
            printf("usage: alarmtest <kind 1-6> [seconds 1-600, default 10] [vol 0-100, default tier rule] [sq|sine]\n");
            return true;
        }
        audio_alarm_test((cygm_alarm_kind_t)k, secs, vol, wave);
        const uint8_t eff = vol >= 0 ? (uint8_t)vol : (p->fixed_volume ? p->volume : audio_volume_scale(p->volume, s_master));
        printf("ALARMTEST kind=%u name=%s seconds=%u vol=%u wave=%s period_ms=%u sound_ms=%lu%s\n", k, p->name, secs,
               eff, wave_name(wave == AUDIO_WAVE_PATTERN ? p->wave : wave), p->period_ms,
               (unsigned long)audio_pattern_sound_ms(p), p->period_ms ? "" : " (plays once)");
        real_alarm_note();
        return true;
    }
    if (!strcmp(cmd, "cue")) {
        unsigned c = 0;
        sscanf(args, "%u", &c);
        const audio_pattern_t *p = audio_cue_pattern((audio_cue_t)c);
        if (!p) {
            printf("usage: cue <1 boot | 2 success | 3 low_battery | 4 shutdown>\n");
            return true;
        }
        audio_cue((audio_cue_t)c);
        printf("CUE %u name=%s vol=%u wave=%s\n", c, p->name, audio_volume_scale(p->volume, s_master),
               wave_name(p->wave));
        return true;
    }
    if (!strcmp(cmd, "vol")) {
        unsigned v = 0;
        if (sscanf(args, "%u", &v) == 1) {
            audio_set_master_volume((uint8_t)(v > 100 ? 100 : v));
        }
        printf("VOL master=%u (urgent low always plays at 100)\n", audio_get_master_volume());
        return true;
    }
    if (!strcmp(cmd, "audio")) {
        if (!strcmp(args, "idle stop")) {
            s_idle_stop = true;
        } else if (!strcmp(args, "idle zeros")) {
            s_idle_stop = false;
        } else if (!strcmp(args, "intr")) {
            esp_intr_dump(stdout);   /* shows which CPU the I2S0 interrupt was allocated on */
        }
        print_stats();
        return true;
    }
    return false;
}
