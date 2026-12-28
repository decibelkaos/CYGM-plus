/*
 * CYGM 3.5" bring-up firmware (Stage 0 + 1): display pipeline, touch, backlight, test card,
 * screenshot pipeline and a USB console. No networking in this stage.
 */
#include <stdio.h>
#include "audio.h"
#include "backlight.h"
#include "board_config.h"
#include "console.h"
#include "cygm_model.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "panel.h"
#include "testcard.h"
#include "touch.h"
#include "ui_splash.h"
#include "version.h"

static const char *TAG = "main";

static void console_io_init(void)
{
    /* Driver-backed console: binary screenshot chunks and printf share one ordered TX ring. */
    usb_serial_jtag_driver_config_t cfg = {
        .tx_buffer_size = 8192,
        .rx_buffer_size = 1024,
    };
    if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
}

void app_main(void)
{
    console_io_init();
    printf("\nBOOT %s\n", CYGM_VERSION_STRING);
#if CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE
    printf("WARNING BENCH ROOT TRUSTED: this build also trusts a private test certificate authority\n");
#endif
    console_print_info();

    ESP_ERROR_CHECK(backlight_init());
    const esp_err_t perr = panel_init();
    if (perr != ESP_OK) {
        ESP_LOGE(TAG, "panel init failed: %s", esp_err_to_name(perr));
    }

    /* TE as the vendor init leaves it; enable output with 35h only if the line is silent. */
    te_measure_t m;
    panel_te_measure(1000, &m);
    printf("TE boot-default rising=%lu falling=%lu period_avg_us=%lu high_avg_us=%lu low_avg_us=%lu\n",
           (unsigned long)m.rising, (unsigned long)m.falling, (unsigned long)m.period_avg_us,
           (unsigned long)m.high_avg_us, (unsigned long)m.low_avg_us);
    if (m.rising + m.falling == 0) {
        const uint8_t mode = 0x00;
        printf("TE silent after init: sending 35h 00h: %s\n", esp_err_to_name(panel_send_cmd(0x35, &mode, 1)));
        console_print_te("after-35h", 1000);
    } else {
        printf("TE present without 35h\n");
    }

    lvgl_port_cfg_t lcfg = ESP_LVGL_PORT_INIT_CONFIG();
    lcfg.task_priority = LVGL_PRIO;
    lcfg.task_affinity = LVGL_CORE;
    lcfg.task_stack = 8192;
    lcfg.timer_period_ms = 2;
    ESP_ERROR_CHECK(lvgl_port_init(&lcfg));

    lv_disp_t *disp = NULL;
    if (lvgl_port_lock(1000)) {
        disp = panel_lvgl_register();
        testcard_init();
        ui_splash_show();
        lvgl_port_unlock();
    }

    const esp_err_t terr = touch_init();
    if (terr != ESP_OK) {
        ESP_LOGE(TAG, "touch init failed: %s", esp_err_to_name(terr));
    } else if (lvgl_port_lock(1000)) {
        touch_lvgl_register(disp);
        lvgl_port_unlock();
    }

    core_start();
    ui_start();
    audio_start();

    vTaskDelay(pdMS_TO_TICKS(100));
    backlight_set(80);

    /* Boot timing at the default settings. */
    console_render("boot", 30);
    console_bench("boot", 60);
    console_print_te("boot", 1000);
    console_print_info();

    console_start();
}
