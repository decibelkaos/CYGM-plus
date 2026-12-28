#include "console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"   /* track A */
#include "voice.h"   /* track V */
#include "backlight.h"
#include "board_config.h"
#include "cygm_weather.h"   /* track W */
#include "driver/usb_serial_jtag.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_lvgl_port.h"
#include "esp_mac.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "panel.h"
#include "shot.h"
#include "testcard.h"
#include "touch.h"
#include "ui.h"
#include "version.h"
#include "wx_codes.h"       /* track W */

#define LOCK_MS 1000

#if CONFIG_CYGM_MODEL_FAKE
void cygm_fake_scenario(int id);   /* model_fake.c, not part of the contract */
#endif

/* ---- track I: data-core bench commands ---- */
#include "cygm_model.h"
#if !CONFIG_CYGM_MODEL_FAKE
#include "core.h"
#include "heartbeat.h"
#include "providers.h"
#endif
#include "ops_rules.h"
#include "core_battery.h"
#include "live_rules.h"   /* W13 LIVE: the product allowlist's website commands */

/* Returns true when cmd is one of this block's commands. */
static bool track_i_dispatch(const char *cmd, char *args)
{
    if (!strcmp(cmd, "fetch")) {
        cygm_fetch_now();
        printf("FETCH requested (served once 90 s have passed since the last fetch)\n");
    } else if (!strcmp(cmd, "ack")) {
        cygm_alarm_ack();
        printf("ACK sent\n");
    } else if (!strcmp(cmd, "snooze")) {
        const long s = strtol(args, NULL, 10);
        cygm_alarm_snooze(s > 0 ? (uint32_t)s : 0);
        printf("SNOOZE %ld s sent\n", s > 0 ? s : 0L);
    } else if (!strcmp(cmd, "activity")) {
        cygm_note_user_activity();
        printf("ACTIVITY noted\n");
    } else if (!strcmp(cmd, "battery")) {
        core_battery_command(args);
#if !CONFIG_CYGM_MODEL_FAKE
    } else if (!strcmp(cmd, "status")) {
        char hb[128];
        heartbeat_status(hb, sizeof(hb));
        printf("%s %s fw=%s\n", core_status_line(), hb, CYGM_VERSION_STRING);
    } else if (!strcmp(cmd, "signin")) {
        /* Bench only: the arguments travel over the console in clear, so only a fake server's
         * address and token belong here. They are never printed back. */
        printf("SIGNIN WARNING: console arguments are visible to anything on this port; fake servers only\n");
        /* The password or token is the rest of the line, so one with spaces arrives whole. */
        char *rest;
        char *name = ops_split_word(args, &rest);
        char *b;
        char *a = ops_split_word(rest, &b);
        int p = -1;
        for (int i = 0; name && i < CGM_PROVIDER_COUNT; i++) {
            if (!strcmp(name, prov_name((cgm_provider_t)i))) {
                p = i;
            }
        }
        if (p < 0 || a == NULL) {
            printf("usage: signin <dexcom|libre|nightscout> <a> [b]\n");
        } else {
            const esp_err_t err = core_request_signin((cgm_provider_t)p, a, b);
            printf("SIGNIN %s request: %s\n", prov_name((cgm_provider_t)p), esp_err_to_name(err));
        }
        /* The whole line buffer is wiped after every command (console_task). */
#endif
    } else if (!strcmp(cmd, "selftest")) {
#if CONFIG_CYGM_SELFTEST && !CONFIG_CYGM_MODEL_FAKE
        core_selftest();
#else
        printf("SELFTEST not built: needs CONFIG_CYGM_SELFTEST and the real core\n");
#endif
    } else {
        return false;
    }
    return true;
}
/* ---- end track I ---- */

static const char *edge_name(te_edge_t e)
{
    return e == TE_EDGE_RISING ? "rise" : "fall";
}

void console_print_info(void)
{
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    uint32_t flash = 0;
    esp_flash_get_size(NULL, &flash);
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    printf("INFO fw=\"%s\" built=\"%s %s\" idf=%s\n", CYGM_VERSION_STRING, __DATE__, __TIME__, esp_get_idf_version());
    printf("INFO chip=ESP32-S3 revision=v%d.%d cores=%d mac=%02x:%02x:%02x:%02x:%02x:%02x\n", ci.revision / 100,
           ci.revision % 100, ci.cores, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    printf("INFO flash=%lu MB mode=%s freq=%s\n", (unsigned long)(flash / (1024 * 1024)),
#if CONFIG_ESPTOOLPY_FLASHMODE_QIO
           "QIO",
#else
           "DIO",
#endif
           CONFIG_ESPTOOLPY_FLASHFREQ);
    printf("INFO psram=%u MB mode=%s speed=%d MHz xip=%d\n", (unsigned)(esp_psram_get_size() / (1024 * 1024)),
#if CONFIG_SPIRAM_MODE_OCT
           "octal",
#else
           "quad",
#endif
           CONFIG_SPIRAM_SPEED,
#if CONFIG_SPIRAM_XIP_FROM_PSRAM
           1
#else
           0
#endif
    );
    printf("INFO heap internal_free=%u internal_largest=%u psram_free=%u psram_total=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
    panel_settings_t ps;
    panel_get_settings(&ps);
    printf("INFO panel clk=%lu strip=%d nstrips=%d tesync=%d tedge=%s xfer=%s rot=%d bl=%d%%\n",
           (unsigned long)ps.pclk_hz, ps.strip, ps.nstrips, ps.te_sync, edge_name(ps.te_edge),
           ps.xfer_stream ? "stream" : "bitmap", ps.rotation, backlight_get());
}

void console_print_te(const char *tag, uint32_t ms)
{
    te_measure_t m;
    panel_te_measure(ms, &m);
    printf("TE %s window_ms=%lu rising=%lu falling=%lu per_s=%.1f period_us avg=%lu min=%lu max=%lu "
           "high_us avg=%lu min=%lu max=%lu low_us avg=%lu min=%lu max=%lu level_now=%d\n",
           tag, (unsigned long)ms, (unsigned long)m.rising, (unsigned long)m.falling,
           m.rising * 1000.0 / (double)ms, (unsigned long)m.period_avg_us, (unsigned long)m.period_min_us,
           (unsigned long)m.period_max_us, (unsigned long)m.high_avg_us, (unsigned long)m.high_min_us,
           (unsigned long)m.high_max_us, (unsigned long)m.low_avg_us, (unsigned long)m.low_min_us,
           (unsigned long)m.low_max_us, m.level_now);
}

static void print_stats_line(const char *kind, const char *tag, const panel_stats_t *st)
{
    panel_settings_t ps;
    panel_get_settings(&ps);
    const uint32_t f = st->frames ? st->frames : 1;
    const uint32_t s = st->strips ? st->strips : 1;
    const double span = (double)(st->last_start_us - st->first_start_us);
    const double fps = (st->frames > 1 && span > 0) ? (st->frames - 1) * 1e6 / span : 0;
    printf("%s %s clk=%lu strip=%d n=%d xfer=%s te=%s edge=%s frames=%lu fps=%.1f rot_strip_avg=%lu rot_strip_max=%lu "
           "rot_frame_avg=%lu rot_frame_max=%lu send_avg=%lu send_min=%lu send_max=%lu te_wait_avg=%lu "
           "te_lat_avg=%lu te_lat_max=%lu te_timeouts=%lu te_skipped=%lu te_late_ready=%lu te_slack_min=%ld cold_starts=%lu gap_avg=%lu gap_max=%lu caset_max=%lu "
           "draw_errors=%lu dma_timeouts=%lu\n",
           kind, tag, (unsigned long)(ps.pclk_hz / 1000000), ps.strip, ps.nstrips, ps.xfer_stream ? "stream" : "bitmap",
           ps.te_sync ? "on" : "off",
           edge_name(ps.te_edge), (unsigned long)st->frames, fps, (unsigned long)(st->rot_us_sum / s),
           (unsigned long)st->rot_strip_max_us, (unsigned long)(st->rot_us_sum / f),
           (unsigned long)st->rot_frame_max_us, (unsigned long)(st->send_us_sum / f), (unsigned long)st->send_min_us,
           (unsigned long)st->send_max_us,
           (unsigned long)(st->te_waits ? st->te_wait_us_sum / st->te_waits : 0),
           (unsigned long)(st->te_waits ? st->te_lat_us_sum / st->te_waits : 0), (unsigned long)st->te_lat_max_us,
           (unsigned long)st->te_timeouts, (unsigned long)st->te_skipped, (unsigned long)st->te_late_ready,
           (long)st->te_slack_min_us, (unsigned long)st->cold_starts,
           (unsigned long)(st->gap_n ? st->gap_us_sum / st->gap_n : 0), (unsigned long)st->gap_max_us,
           (unsigned long)st->caset_max_us, (unsigned long)st->draw_errors,
           (unsigned long)st->dma_timeouts);
}

void console_bench(const char *tag, uint32_t frames)
{
    panel_stats_t st;
    panel_stats_take(&st, true);
    const esp_err_t err = panel_stream(frames, frames * 60 + 1000);
    panel_stats_take(&st, true);
    if (err != ESP_OK) {
        printf("BENCH %s error=%s\n", tag, esp_err_to_name(err));
    }
    print_stats_line("BENCH", tag, &st);
}

void console_render(const char *tag, int frames)
{
    panel_stats_t st;
    panel_stats_take(&st, true);
    const int64_t t0 = esp_timer_get_time();
    int done = 0;
    for (int i = 0; i < frames; i++) {
        if (!lvgl_port_lock(LOCK_MS)) {
            continue;
        }
        lv_obj_invalidate(lv_scr_act());
        lv_refr_now(NULL);
        lvgl_port_unlock();
        done++;
    }
    const int64_t t1 = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(60));
    panel_stats_take(&st, true);
    const double secs = (t1 - t0) / 1e6;
    const uint32_t rn = st.render_n ? st.render_n : 1;
    printf("RENDER %s frames=%d render_avg=%lu render_max=%lu lv_waits=%lu lv_wait_avg=%lu lv_wait_max=%lu "
           "lv_wait_timeouts=%lu posted=%lu sent=%lu superseded=%lu lvgl_fps=%.1f panel_fps=%.1f "
           "draw_errors=%lu dma_timeouts=%lu\n",
           tag, done, (unsigned long)(st.render_us_sum / rn), (unsigned long)st.render_max_us,
           (unsigned long)st.lv_waits, (unsigned long)(st.lv_waits ? st.lv_wait_us_sum / st.lv_waits : 0),
           (unsigned long)st.lv_wait_max_us, (unsigned long)st.lv_wait_timeouts, (unsigned long)st.posted,
           (unsigned long)st.frames, (unsigned long)st.superseded, secs > 0 ? done / secs : 0,
           secs > 0 ? st.frames / secs : 0, (unsigned long)st.draw_errors, (unsigned long)st.dma_timeouts);
}

static void cmd_stats(bool reset)
{
    panel_stats_t st;
    panel_stats_take(&st, reset);
    print_stats_line("STATS", "transport", &st);
    const uint32_t rn = st.render_n ? st.render_n : 1;
    printf("STATS lvgl window_ms=%lu posted=%lu superseded=%lu resent=%lu render_n=%lu render_avg=%lu "
           "render_max=%lu lv_waits=%lu lv_wait_avg=%lu lv_wait_max=%lu lv_wait_timeouts=%lu\n",
           (unsigned long)(st.window_us / 1000), (unsigned long)st.posted, (unsigned long)st.superseded,
           (unsigned long)st.resent, (unsigned long)st.render_n, (unsigned long)(st.render_us_sum / rn),
           (unsigned long)st.render_max_us, (unsigned long)st.lv_waits,
           (unsigned long)(st.lv_waits ? st.lv_wait_us_sum / st.lv_waits : 0), (unsigned long)st.lv_wait_max_us,
           (unsigned long)st.lv_wait_timeouts);
}

static void cmd_matrix(uint32_t frames)
{
    panel_settings_t ps0;
    panel_get_settings(&ps0);
    static const uint32_t clocks[2] = {40000000, 80000000};
    static const int strips[2] = {32, 48};
    for (int x = 0; x < 2; x++) {
        if (panel_set_xfer_stream(x == 1) != ESP_OK) {
            printf("MATRIX aborted: transport not responding\n");
            panel_diag();
            return;
        }
        for (int c = 0; c < 2; c++) {
            if (panel_set_clock(clocks[c]) != ESP_OK) {
                printf("MATRIX aborted: clock %lu failed\n", (unsigned long)clocks[c]);
                panel_diag();
                return;
            }
            for (int s = 0; s < 2; s++) {
                if (panel_set_strip(strips[s]) != ESP_OK) {
                    printf("MATRIX aborted: transport not responding\n");
                    panel_diag();
                    return;
                }
                for (int t = 0; t < 2; t++) {
                    panel_set_te_sync(t == 0);
                    char tag[32];
                    snprintf(tag, sizeof(tag), "%s/%luM/%d/%s", x ? "stream" : "bitmap",
                             (unsigned long)(clocks[c] / 1000000), strips[s], t == 0 ? "te" : "free");
                    console_bench(tag, frames);
                    console_render(tag, (int)frames / 2);
                }
            }
        }
    }
    panel_set_clock(ps0.pclk_hz);
    panel_set_strip(ps0.strip);
    panel_set_te_sync(ps0.te_sync);
    panel_set_xfer_stream(ps0.xfer_stream);
    printf("MATRIX restored clk=%lu strip=%d tesync=%d xfer=%s\n", (unsigned long)ps0.pclk_hz, ps0.strip,
           ps0.te_sync, ps0.xfer_stream ? "stream" : "bitmap");
}

static void cmd_soak(int seconds, int mhz)
{
    panel_settings_t ps0;
    panel_get_settings(&ps0);
    if (mhz > 0 && panel_set_clock((uint32_t)mhz * 1000000u) != ESP_OK) {
        printf("SOAK clock %d MHz failed\n", mhz);
        return;
    }
    panel_stats_t st;
    panel_stats_take(&st, true);
    panel_set_checksum(true);
    panel_set_resend(true);
    for (int t = 0; t < seconds;) {
        const int step = (seconds - t) < 10 ? (seconds - t) : 10;
        vTaskDelay(pdMS_TO_TICKS(step * 1000));
        t += step;
        panel_stats_take(&st, false);
        printf("SOAK t=%d frames=%lu draw_errors=%lu dma_timeouts=%lu te_timeouts=%lu csum_frames=%lu "
               "csum_mismatch=%lu\n", t, (unsigned long)st.frames, (unsigned long)st.draw_errors,
               (unsigned long)st.dma_timeouts, (unsigned long)st.te_timeouts, (unsigned long)st.csum_frames,
               (unsigned long)st.csum_mismatch);
        fflush(stdout);
    }
    panel_set_resend(false);
    vTaskDelay(pdMS_TO_TICKS(50));
    panel_set_checksum(false);
    panel_stats_take(&st, true);
    print_stats_line("SOAK-RESULT", "soak", &st);
    printf("SOAK-RESULT seconds=%d csum_frames=%lu csum_mismatch=%lu csum_ref=%08lX resent=%lu\n", seconds,
           (unsigned long)st.csum_frames, (unsigned long)st.csum_mismatch, (unsigned long)st.csum_ref,
           (unsigned long)st.resent);
    if (mhz > 0) {
        panel_set_clock(ps0.pclk_hz);
    }
}

static void cmd_top(void)
{
    enum { MAXT = 32 };
    static TaskStatus_t a[MAXT], b[MAXT];
    configRUN_TIME_COUNTER_TYPE ta = 0, tb = 0;
    const UBaseType_t na = uxTaskGetSystemState(a, MAXT, &ta);
    vTaskDelay(pdMS_TO_TICKS(1000));
    const UBaseType_t nb = uxTaskGetSystemState(b, MAXT, &tb);
    const uint64_t total = (uint64_t)(tb - ta);
    printf("TOP window_us=%llu (percent of one core)\n", (unsigned long long)total);
    for (UBaseType_t i = 0; i < nb; i++) {
        configRUN_TIME_COUNTER_TYPE prev = 0;
        for (UBaseType_t k = 0; k < na; k++) {
            if (a[k].xHandle == b[i].xHandle) {
                prev = a[k].ulRunTimeCounter;
                break;
            }
        }
        const uint64_t d = (uint64_t)(b[i].ulRunTimeCounter - prev);
        const BaseType_t core = xTaskGetCoreID(b[i].xHandle);
        printf("TOP %-12s core=%s prio=%2u cpu=%5.1f%% stack_free=%lu\n", b[i].pcTaskName,
               core == tskNO_AFFINITY ? "any" : (core == 0 ? "0" : "1"), (unsigned)b[i].uxCurrentPriority,
               total ? d * 100.0 / (double)total : 0.0, (unsigned long)b[i].usStackHighWaterMark);
    }
}

static void cmd_rd(const char *args)
{
    unsigned reg = 0, n = 4, op = 0x0B;
    const int got = sscanf(args, "%x %u %x", &reg, &n, &op);
    if (got < 1 || n == 0 || n > 16) {
        printf("usage: rd <reg hex> [n 1-16] [opcode hex, default 0B]\n");
        return;
    }
    uint8_t buf[16] = {0};
    const esp_err_t err = panel_read_reg((uint8_t)op, (uint8_t)reg, buf, n);
    printf("RD op=%02X reg=%02X err=%s data=", op, reg, esp_err_to_name(err));
    for (unsigned i = 0; i < n; i++) {
        printf("%02X ", buf[i]);
    }
    printf("\n");
}

static void dispatch(char *line)
{
    char *cmd = line;
    while (*cmd == ' ') {
        cmd++;
    }

    /* ---- W1 tracks: each sees the whole line first (console.h) ---- */
    char word[32];
    snprintf(word, sizeof(word), "%.*s", (int)strcspn(cmd, " "), cmd);
#if !CONFIG_CYGM_BENCH_CONSOLE
    /* A product build answers only these, and the website's read-only live, sd ls and sd cat (W13); the
     * bench commands can change what the screen says, quiet alarms, wipe the unit or print stacks (security
     * review). */
    if (strcmp(word, "help") && strcmp(word, "info") && strcmp(word, "status") &&
        live_cmd_kind(cmd, NULL) == LIVE_CMD_NONE) {
        printf("That command exists only in bench builds.\n");
        printf("CMD-DONE %s\n", word);
        fflush(stdout);
        return;
    }
#endif
    if (console_live_cmd(cmd) || console_settings_cmd(cmd) || console_ops_cmd(cmd) || console_kit_cmd(cmd) ||
        console_alarm_cmd(cmd) || console_netui_cmd(cmd) || console_almui_cmd(cmd) || console_setup_cmd(cmd) ||
        console_mem_cmd(cmd) || console_update_cmd(cmd) || console_sd_cmd(cmd) ||
        console_days_cmd(cmd) || console_whatsnew_cmd(cmd)) {
        printf("CMD-DONE %s\n", word);
        fflush(stdout);
        return;
    }
    /* ---- end W1 tracks ---- */

    char *args = cmd;
    while (*args && *args != ' ') {
        args++;
    }
    if (*args) {
        *args++ = 0;
    }
    const int a1 = atoi(args);

    /* ---- track A: audio commands (tone, alarmtest, cue, vol, audio) ---- */
    if (audio_console_cmd(cmd, args)) {
        printf("CMD-DONE %s\n", cmd);
        fflush(stdout);
        return;
    }
    /* ---- end track A ---- */

    /* ---- track V: spoken weather (speak, say, voice) ---- */
    if (voice_console_cmd(cmd, args)) {
        printf("CMD-DONE %s\n", cmd);
        fflush(stdout);
        return;
    }
    /* ---- end track V ---- */

    if (!strcmp(cmd, "help")) {
        printf("commands: info | stats [reset] | te [ms] | teon | teoff | tedge rise|fall | tesync on|off |\n"
               "  clk <MHz> | strip <rows> | xfer bitmap|stream | rot 270(standard)|90(turned over) | bench [frames] | render [frames] | matrix [frames] |\n"
               "  soak <s> [MHz] | card <1-5> | tear on|off | layout | touch [on|off] | touchmap <swap> <mx> <my> |\n"
               "  bl <0-100> | shot | shotwire | shotget fb|wire <i,j,..> | rd <reg> [n] [op] | top | xport [dump] | reboot |\n"
               "  home | fake <0-9> | ui [stats|reset|home|arrows|range <0-3>|hits|tap clock|unit|chart|bench|inv x y w h|state <0-5>|off|\n"
               "  mmol 0|1|h24 0|1]\n"
               "  status | fetch | signin <dexcom|libre|nightscout> <a> [b] (fake servers only) | ack | snooze <s> |\n"
               "  activity | selftest | battery [hist|forget|probe|clearlog]\n");
    } else if (!strcmp(cmd, "info")) {
        console_print_info();
    } else if (!strcmp(cmd, "stats")) {
        cmd_stats(!strcmp(args, "reset"));
    } else if (!strcmp(cmd, "te")) {
        console_print_te("measure", a1 > 0 ? (uint32_t)a1 : 1000);
    } else if (!strcmp(cmd, "teon")) {
        const uint8_t mode = 0x00;
        printf("TEON 35h 00h: %s\n", esp_err_to_name(panel_send_cmd(0x35, &mode, 1)));
    } else if (!strcmp(cmd, "teoff")) {
        printf("TEOFF 34h: %s\n", esp_err_to_name(panel_send_cmd(0x34, NULL, 0)));
    } else if (!strcmp(cmd, "tedge")) {
        panel_set_te_edge(!strcmp(args, "rise") ? TE_EDGE_RISING : TE_EDGE_FALLING);
        console_print_info();
    } else if (!strcmp(cmd, "tesync")) {
        panel_set_te_sync(strcmp(args, "off") != 0);
        console_print_info();
    } else if (!strcmp(cmd, "xfer")) {
        panel_set_xfer_stream(!strcmp(args, "stream"));
        console_print_info();
    } else if (!strcmp(cmd, "clk")) {
        printf("CLK %d MHz: %s\n", a1, esp_err_to_name(panel_set_clock((uint32_t)a1 * 1000000u)));
    } else if (!strcmp(cmd, "strip")) {
        printf("STRIP %d: %s\n", a1, esp_err_to_name(panel_set_strip(a1)));
    } else if (!strcmp(cmd, "rot")) {
        const esp_err_t err = panel_set_rotation(a1);
        if (err == ESP_OK) {
            touch_map_for_rotation(a1);
            if (lvgl_port_lock(LOCK_MS)) {
                lv_obj_invalidate(lv_scr_act());
                lvgl_port_unlock();
            }
        }
        printf("ROT %d: %s\n", a1, esp_err_to_name(err));
    } else if (!strcmp(cmd, "bench")) {
        console_bench("manual", a1 > 0 ? (uint32_t)a1 : 120);
    } else if (!strcmp(cmd, "render")) {
        console_render("manual", a1 > 0 ? a1 : 60);
    } else if (!strcmp(cmd, "matrix")) {
        cmd_matrix(a1 > 0 ? (uint32_t)a1 : 120);
    } else if (!strcmp(cmd, "soak")) {
        int secs = 60, mhz = 0;
        sscanf(args, "%d %d", &secs, &mhz);
        cmd_soak(secs > 0 ? secs : 60, mhz);
    } else if (!strcmp(cmd, "card")) {
        if (lvgl_port_lock(LOCK_MS)) {
            testcard_markers_show(true);
            testcard_show(a1);
            lvgl_port_unlock();
        }
        printf("CARD %d\n", testcard_page());
    } else if (!strcmp(cmd, "tear")) {
        if (lvgl_port_lock(LOCK_MS)) {
            testcard_tear(strcmp(args, "off") != 0);
            lvgl_port_unlock();
        }
        printf("TEAR %s\n", testcard_tear_on() ? "on" : "off");
    /* ---- track W: home arrangement and weather test hooks ----
     * layout 0|1   store the home arrangement (0 chart, 1 weather); the screen follows on its next
     *              poll tick. Bare "layout" is still the test card's region list, below.
     * wx           print the weather the UI reads
     * wx live      drop the override, back to the core's weather
     * wx none      override with no forecast (the empty state)
     * wx <wmo> <temp_f> <high_f> <low_f> [c] [night|day] [tmrw <high_f> <low_f>] [place name]
     *              override with this forecast; c shows Celsius, night/day set sunrise and sunset so
     *              the icon's night rule uses them, tmrw sets tomorrow's high and low (the spoken
     *              weather's evening forecast) */
    } else if (!strcmp(cmd, "layout") && (args[0] == '0' || args[0] == '1') && args[1] == '\0') {
        cygm_set_home_layout(args[0] == '1' ? CYGM_HOME_WEATHER : CYGM_HOME_CHART);
        printf("LAYOUT home %s stored\n", cygm_get_home_layout() == CYGM_HOME_WEATHER ? "weather" : "chart");
    } else if (!strcmp(cmd, "wx")) {
        cygm_weather_t w = {0};
        int code = 0, t = 0, hi = 0, lo = 0, used = 0, tused = 0;
        if (!strcmp(args, "live")) {
            cygm_weather_debug_override(NULL);
        } else if (!strcmp(args, "none")) {
            cygm_weather_debug_override(&w);
        } else if (sscanf(args, "%d %d %d %d%n", &code, &t, &hi, &lo, &used) == 4) {
            w.valid = true;
            w.wmo_code = code;
            w.temp_f = t;
            w.high_f = hi;
            w.low_f = lo;
            const char *p = args + used;
            for (;;) {
                while (*p == ' ') {
                    p++;
                }
                if (p[0] == 'c' && (p[1] == ' ' || !p[1])) {
                    w.celsius = true;
                    p += 1;
                } else if (!strncmp(p, "night", 5) && (p[5] == ' ' || !p[5])) {
                    w.sunrise = 1;   /* both in the past: after sunset */
                    w.sunset = 2;
                    p += 5;
                } else if (!strncmp(p, "day", 3) && (p[3] == ' ' || !p[3])) {
                    w.sunrise = 1;
                    w.sunset = (time_t)0x7FFFFFFF;
                    p += 3;
                } else if (sscanf(p, "tmrw %d %d%n", &w.tmrw_high_f, &w.tmrw_low_f, &tused) == 2) {
                    w.tmrw_valid = true;
                    p += tused;
                } else {
                    break;
                }
            }
            snprintf(w.location, sizeof(w.location), "%s", p);
            cygm_weather_debug_override(&w);
        } else if (args[0]) {
            printf("usage: wx | wx live | wx none | wx <wmo> <temp_f> <high_f> <low_f> [c] [night|day] "
                   "[tmrw <high_f> <low_f>] [place name]\n");
        }
        cygm_weather_t now;
        if (cygm_get_weather(&now)) {
            /* The place label is the user's home: its length only. */
            printf("WX valid=%d wmo=%d cond=%d \"%s\" temp_f=%d high_f=%d low_f=%d tmrw_valid=%d tmrw_high_f=%d "
                   "tmrw_low_f=%d celsius=%d sunrise=%ld sunset=%ld location_chars=%u\n", now.valid, now.wmo_code,
                   now.condition, wx_condition_text(now.condition), now.temp_f, now.high_f, now.low_f, now.tmrw_valid,
                   now.tmrw_high_f, now.tmrw_low_f, now.celsius, (long)now.sunrise, (long)now.sunset,
                   (unsigned)strlen(now.location));
        }
        if (ui_lock(1000)) {
            ui_home_refresh();
            ui_unlock();
        }
    /* ---- end track W ---- */
    } else if (!strcmp(cmd, "layout")) {
        if (lvgl_port_lock(LOCK_MS)) {
            testcard_layout_print();
            lvgl_port_unlock();
        }
    } else if (!strcmp(cmd, "touch")) {
        if (!strcmp(args, "on") || !strcmp(args, "off")) {
            touch_set_log(!strcmp(args, "on"));
        }
        touch_stats_t ts;
        touch_get_stats(&ts);
        printf("TOUCH-STATS ack=%d polls=%lu i2c_errors=%lu contact_frames=%lu idle_frames=%lu bad_packets=%lu presses=%lu int_edges=%lu "
               "raw_x=%u..%u raw_y=%u..%u map swap=%d mirror_x=%d mirror_y=%d\n", ts.ack, (unsigned long)ts.polls,
               (unsigned long)ts.i2c_errors, (unsigned long)ts.contact_frames, (unsigned long)ts.idle_frames,
               (unsigned long)ts.bad_packets, (unsigned long)ts.presses,
               (unsigned long)ts.int_edges, ts.raw_x_min, ts.raw_x_max, ts.raw_y_min, ts.raw_y_max, ts.swap_xy,
               ts.mirror_x, ts.mirror_y);
        if (ts.presses == 0) {
            printf("TOUCH-STATS calibration PENDING-HUMAN: no touch has been registered yet (run 'card 5' and tap)\n");
        }
    } else if (!strcmp(cmd, "touchmap")) {
        int sw = 1, mx = 1, my = 0;
        sscanf(args, "%d %d %d", &sw, &mx, &my);
        touch_set_map(sw, mx, my);
        printf("TOUCHMAP swap=%d mirror_x=%d mirror_y=%d\n", sw, mx, my);
    } else if (!strcmp(cmd, "bl")) {
        backlight_set(a1);
    } else if (!strcmp(cmd, "shot")) {
        shot_fb();
    } else if (!strcmp(cmd, "shotwire")) {
        shot_wire();
    } else if (!strcmp(cmd, "shotget")) {
        shot_resend(args);
    } else if (!strcmp(cmd, "rd")) {
        cmd_rd(args);
    } else if (!strcmp(cmd, "top")) {
        cmd_top();
    } else if (!strcmp(cmd, "xport")) {
        panel_diag();
        if (!strcmp(args, "dump")) {
            /* The UART core dump carries every task's stack, including a stalled transport. */
            printf("XPORT aborting for a core dump\n");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(50));
            abort();
        }
    } else if (!strcmp(cmd, "home")) {
        if (ui_lock(1000)) {
            ui_show_home();
            ui_unlock();
            printf("HOME shown\n");
        } else {
            printf("HOME LVGL lock not obtained\n");
        }
    } else if (!strcmp(cmd, "fake")) {
#if CONFIG_CYGM_MODEL_FAKE
        if (*args >= '0' && *args <= '9' && a1 >= 0 && a1 <= 9) {
            cygm_fake_scenario(a1);
            printf("FAKE scenario %d\n", a1);
        } else {
            printf("usage: fake <0-9>\n");
        }
#else
        printf("FAKE not built: CONFIG_CYGM_MODEL_FAKE is off\n");
#endif
    } else if (track_i_dispatch(cmd, args)) {
        /* handled in the track I block */
    } else if (!strcmp(cmd, "ui")) {
        ui_console(args);
    } else if (!strcmp(cmd, "reboot")) {
        printf("CMD-DONE reboot\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
    } else {
        printf("unknown command '%s' (try help)\n", cmd);
    }
    printf("CMD-DONE %s\n", cmd);
    fflush(stdout);
}

static void console_task(void *arg)
{
    char line[160];
    size_t n = 0;
    bool overflow = false;
    bool cr = false;   /* the last byte was a CR: a LF right after it ends the same line, not an empty one */
    printf("CONSOLE ready (help for commands)\n");
    fflush(stdout);
    for (;;) {
        uint8_t c;
        if (usb_serial_jtag_read_bytes(&c, 1, portMAX_DELAY) <= 0) {
            continue;
        }
        if (c == '\r' || c == '\n') {
            const bool pair = c == '\n' && cr;
            cr = c == '\r';
            if (pair) {
                continue;
            }
            if (overflow) {
                /* A cut line could run as some other command, or send half a password. */
                printf("CONSOLE line longer than %u characters refused, not run\n", (unsigned)(sizeof(line) - 1));
                printf("CMD-DONE overflow\n");
                fflush(stdout);
            } else if (n) {
                line[n] = 0;
                dispatch(line);
            } else {
                /* W13: the website sends an empty line on connecting; opening the native USB port does not
                 * restart this unit, so it would otherwise wait out its 12 s for a boot banner. */
                console_live_banner();
            }
            /* Whatever the command left in the buffer (a password, a later argument) goes now. */
            ops_wipe(line, sizeof(line));
            n = 0;
            overflow = false;
            continue;
        }
        cr = false;
        if (n < sizeof(line) - 1) {
            line[n++] = (char)c;
        } else {
            overflow = true;
        }
    }
}

/* Spec D.6 R4 keeps this stack internal: commands run on it, and some write flash. `layout 0|1` and
 * `ui swipe` commit NVS through cygm_set_home_layout(); `reboot` runs the shutdown handlers on it, and
 * the history's handler writes its littlefs file. 1 puts it in PSRAM, for the bench check only. */
#define CONSOLE_STACK_IN_PSRAM 0
#define CONSOLE_STACK          6144

void console_start(void)
{
    if (CONSOLE_STACK_IN_PSRAM) {
        xTaskCreatePinnedToCoreWithCaps(console_task, "console", CONSOLE_STACK, NULL, CONSOLE_PRIO, NULL, 0,
                                        MALLOC_CAP_SPIRAM);
    } else {
        xTaskCreatePinnedToCore(console_task, "console", CONSOLE_STACK, NULL, CONSOLE_PRIO, NULL, 0);
    }
}
