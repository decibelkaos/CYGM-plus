#include "touch.h"

#include <string.h>
#include "board_config.h"
#include "cygm_model.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_axs15231b.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "touch";

#define POLL_MS             10
#define TOUCH_RELEASE_US    60000
#define ACTIVITY_NOTE_US    1000000
/* Spec D.6 R4: a PSRAM stack only for a task that never writes flash. This one reads the controller
 * over I2C, stamps the alarm engine's activity time and prints; the ISR touches only the TCB, which
 * stays internal. Set 0 if anything it calls comes to write flash or NVS. */
#define TOUCH_STACK_IN_PSRAM 1
#define TOUCH_STACK          4096

static i2c_master_bus_handle_t s_bus;
static TaskHandle_t s_task;
static esp_lcd_panel_io_handle_t s_io;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_pressed;
static int16_t s_lx, s_ly;
static uint16_t s_tx, s_ty;
static volatile bool s_log;
static volatile uint32_t s_int_edges;
/* The map for rotation 270, display.flip's default, as touch_map_for_rotation(270) sets it. */
static touch_stats_t s_st = {
    .swap_xy = true,
    .mirror_x = false,
    .mirror_y = true,
};
static lv_indev_drv_t s_indev_drv;

static void IRAM_ATTR int_isr(void *arg)
{
    s_int_edges++;
    if (s_task) {
        BaseType_t woken = pdFALSE;
        vTaskNotifyGiveFromISR(s_task, &woken);
        if (woken) {
            portYIELD_FROM_ISR();
        }
    }
}

static esp_err_t read_packet(uint8_t pkt[8])
{
    /* Bytes 6-7: read length, 1 point x 6 + 2. */
    static const uint8_t cmd[11] = {0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00};
    esp_err_t err = esp_lcd_panel_io_tx_param(s_io, -1, cmd, sizeof(cmd));
    if (err == ESP_OK) {
        err = esp_lcd_panel_io_rx_param(s_io, -1, pkt, 8);
    }
    return err;
}

static void map_point(uint16_t tx, uint16_t ty, int16_t *lx, int16_t *ly)
{
    int x = tx, y = ty;
    portENTER_CRITICAL(&s_lock);
    const bool sw = s_st.swap_xy, mx = s_st.mirror_x, my = s_st.mirror_y;
    portEXIT_CRITICAL(&s_lock);
    if (mx) {
        x = (LCD_NATIVE_W - 1) - x;
    }
    if (my) {
        y = (LCD_NATIVE_H - 1) - y;
    }
    if (sw) {
        const int t = x;
        x = y;
        y = t;
    }
    if (x < 0) {
        x = 0;
    } else if (x >= UI_W) {
        x = UI_W - 1;
    }
    if (y < 0) {
        y = 0;
    } else if (y >= UI_H) {
        y = UI_H - 1;
    }
    *lx = (int16_t)x;
    *ly = (int16_t)y;
}

static void poll_task(void *arg)
{
    bool pressed = false;
    int64_t last_contact = 0;
    int64_t last_note = 0;
    for (;;) {
        /* The INT edge wakes the poll early; without it the poll runs every POLL_MS. */
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(POLL_MS));
        uint8_t p[8] = {0};
        const esp_err_t err = read_packet(p);
        const int64_t now = esp_timer_get_time();
        const uint16_t tx = (uint16_t)(((p[2] & 0x0F) << 8) | p[3]);
        const uint16_t ty = (uint16_t)(((p[4] & 0x0F) << 8) | p[5]);
        /* A contact frame is 00 <points 1..2> ...; anything else is the controller's idle filler. */
        const bool header = (err == ESP_OK) && p[0] == 0 && p[1] >= 1 && p[1] <= 2;
        const bool contact = header && tx < LCD_NATIVE_W && ty < LCD_NATIVE_H;
        const bool was = pressed;
        int16_t lx = 0, ly = 0;
        if (contact) {
            map_point(tx, ty, &lx, &ly);
            last_contact = now;
            pressed = true;
            if (last_note == 0 || now - last_note >= ACTIVITY_NOTE_US) {
                last_note = now;
                cygm_note_user_activity();
            }
        } else if (pressed && now - last_contact > TOUCH_RELEASE_US) {
            /* No release event exists: the finger is up once contact frames stop. */
            pressed = false;
        }

        portENTER_CRITICAL(&s_lock);
        s_st.polls++;
        if (err != ESP_OK) {
            s_st.i2c_errors++;
        } else if (contact) {
            s_st.contact_frames++;
        } else if (header) {
            s_st.bad_packets++;
        } else {
            s_st.idle_frames++;
        }
        if (contact) {
            if (!was) {
                s_st.presses++;
            }
            if (s_st.contact_frames == 1) {
                s_st.raw_x_min = s_st.raw_x_max = tx;
                s_st.raw_y_min = s_st.raw_y_max = ty;
            }
            if (tx < s_st.raw_x_min) s_st.raw_x_min = tx;
            if (tx > s_st.raw_x_max) s_st.raw_x_max = tx;
            if (ty < s_st.raw_y_min) s_st.raw_y_min = ty;
            if (ty > s_st.raw_y_max) s_st.raw_y_max = ty;
            s_lx = lx;
            s_ly = ly;
            s_tx = tx;
            s_ty = ty;
        }
        s_pressed = pressed;
        portEXIT_CRITICAL(&s_lock);

        if (s_log) {
            if (err != ESP_OK) {
                printf("TOUCH i2c-error %s\n", esp_err_to_name(err));
            } else if (contact || header) {
                printf("TOUCH %s raw=%02X %02X %02X %02X %02X %02X %02X %02X points=%u event=%u "
                       "native=(%u,%u) -> ui=(%d,%d) int_edges=%lu\n",
                       !contact ? "BAD" : was ? "move" : "DOWN", p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
                       p[1], p[2] >> 6, tx, ty, contact ? lx : -1, contact ? ly : -1, (unsigned long)s_int_edges);
            } else if (was && !pressed) {
                printf("TOUCH UP (no contact frame for %d ms) last idle raw=%02X %02X %02X %02X\n",
                       (int)(TOUCH_RELEASE_US / 1000), p[0], p[1], p[2], p[3]);
            }
        }
    }
}

static void read_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    portENTER_CRITICAL(&s_lock);
    data->state = s_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->point.x = s_lx;
    data->point.y = s_ly;
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t touch_init(void)
{
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = TOUCH_I2C_PORT,
        .sda_io_num = PIN_TOUCH_SDA,
        .scl_io_num = PIN_TOUCH_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = false,   /* 4.7 k on the board */
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) {
        return err;
    }
    const esp_err_t probe = i2c_master_probe(s_bus, TOUCH_I2C_ADDR, 50);
    s_st.ack = (probe == ESP_OK);
    ESP_LOGI(TAG, "I2C%d SDA%d SCL%d %d Hz: probe 0x%02X -> %s", TOUCH_I2C_PORT, PIN_TOUCH_SDA,
             PIN_TOUCH_SCL, TOUCH_I2C_HZ, TOUCH_I2C_ADDR, s_st.ack ? "ACK" : esp_err_to_name(probe));

    /* The _EX form sets scl_speed_hz; the plain macro leaves it 0, which the i2c_master driver rejects. */
    const esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_AXS15231B_CONFIG_EX(TOUCH_I2C_HZ);
    err = esp_lcd_new_panel_io_i2c(s_bus, &io_cfg, &s_io);
    if (err != ESP_OK) {
        return err;
    }

    const gpio_config_t int_cfg = {
        .pin_bit_mask = 1ULL << PIN_TOUCH_INT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&int_cfg);

    uint8_t p[8] = {0};
    const esp_err_t first = read_packet(p);
    ESP_LOGI(TAG, "first read %s: %02X %02X %02X %02X %02X %02X %02X %02X (idle filler unless touched), "
             "INT GPIO%d level %d", esp_err_to_name(first), p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7],
             PIN_TOUCH_INT, gpio_get_level(PIN_TOUCH_INT));

    const BaseType_t made =
        TOUCH_STACK_IN_PSRAM
            ? xTaskCreatePinnedToCoreWithCaps(poll_task, "touch", TOUCH_STACK, NULL, TOUCH_PRIO, &s_task, 0, MALLOC_CAP_SPIRAM)
            : xTaskCreatePinnedToCore(poll_task, "touch", TOUCH_STACK, NULL, TOUCH_PRIO, &s_task, 0);
    if (made != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    /* The GPIO ISR service is installed by panel_init for TE. */
    const esp_err_t isr = gpio_isr_handler_add(PIN_TOUCH_INT, int_isr, NULL);
    if (isr != ESP_OK) {
        ESP_LOGW(TAG, "INT handler on GPIO%d: %s", PIN_TOUCH_INT, esp_err_to_name(isr));
    }
    return ESP_OK;
}

void touch_lvgl_register(lv_disp_t *disp)
{
    lv_indev_drv_init(&s_indev_drv);
    s_indev_drv.type = LV_INDEV_TYPE_POINTER;
    s_indev_drv.read_cb = read_cb;
    s_indev_drv.disp = disp;
    lv_indev_drv_register(&s_indev_drv);
}

void touch_set_log(bool on)
{
    s_log = on;
}

void touch_get_stats(touch_stats_t *out)
{
    portENTER_CRITICAL(&s_lock);
    *out = s_st;
    portEXIT_CRITICAL(&s_lock);
    out->int_edges = s_int_edges;
}

void touch_set_map(bool swap_xy, bool mirror_x, bool mirror_y)
{
    portENTER_CRITICAL(&s_lock);
    s_st.swap_xy = swap_xy;
    s_st.mirror_x = mirror_x;
    s_st.mirror_y = mirror_y;
    portEXIT_CRITICAL(&s_lock);
}

void touch_map_for_rotation(int degrees)
{
    /* 90: ui = (ty, 319 - tx); 270: ui = (479 - ty, tx). */
    if (degrees == 270) {
        touch_set_map(true, false, true);
    } else {
        touch_set_map(true, true, false);
    }
}

void touch_last_raw(uint16_t *tx, uint16_t *ty)
{
    portENTER_CRITICAL(&s_lock);
    *tx = s_tx;
    *ty = s_ty;
    portEXIT_CRITICAL(&s_lock);
}
