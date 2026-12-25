#include "touch_manager.h"
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "board_config.h"

static const char *TAG = "touch";
#define CST816D_ADDR 0x15

static bool s_ready = false;
static uint32_t s_tap_count = 0;
static i2c_master_dev_handle_t s_dev = NULL;
static touch_tap_cb_t s_tap_cb = NULL;
static void *s_tap_ctx = NULL;
static touch_swipe_cb_t s_swipe_cb = NULL;
static void *s_swipe_ctx = NULL;

static esp_err_t cst_read_reg(uint8_t reg, uint8_t *buf, size_t len) {
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, pdMS_TO_TICKS(100));
}

static void touch_poll_task(void *arg) {
    (void)arg;
    bool pressed = false;
    int64_t press_start = 0;
    int tap_x = 0, tap_y = 0;
    int last_x = 0, last_y = 0;
    while (1) {
        uint8_t points = 0;
        if (cst_read_reg(0x02, &points, 1) == ESP_OK) {
            if (points > 0) {
                /* Touch data is only valid while pressed: read now. */
                uint8_t xy[4] = {0};
                if (cst_read_reg(0x03, xy, sizeof(xy)) == ESP_OK) {
                    last_x = ((xy[0] & 0x0F) << 8) | xy[1];
                    last_y = ((xy[2] & 0x0F) << 8) | xy[3];
                }
                if (!pressed) {
                    pressed = true;
                    press_start = esp_timer_get_time() / 1000;
                    tap_x = last_x;
                    tap_y = last_y;
                }
            } else if (pressed) {
                pressed = false;
                int64_t dur = esp_timer_get_time() / 1000 - press_start;
                int dx = last_x - tap_x, dy = last_y - tap_y;
                int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
                int move = adx > ady ? adx : ady;
                if (move >= 50 && ((ady >= 50 && ady > adx) || (adx >= 50 && adx > ady))) {
                    /* Swipe: deliberate displacement on the dominant axis.
                     * Never also reported as a tap. */
                    ESP_LOGI(TAG, "Swipe (%d,%d) en %u ms", dx, dy, (unsigned)dur);
                    if (s_swipe_cb) s_swipe_cb(dx, dy, s_swipe_ctx);
                } else if (dur < 600 && move < 50) { /* short tap (jitter tolerant) */
                    s_tap_count++;
                    ESP_LOGI(TAG, "Toc detectat (%u ms) a (%d,%d)", (unsigned)dur, tap_x, tap_y);
                    if (s_tap_cb) s_tap_cb(tap_x, tap_y, s_tap_ctx);
                }
                /* Long press without movement: ignored. */
            }
        }
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

esp_err_t touch_manager_init(void) {
    if (s_ready) return ESP_OK;
    gpio_config_t rst_cfg = { .pin_bit_mask = 1ULL << TP_PIN_NUM_TP_RST, .mode = GPIO_MODE_OUTPUT,
                              .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
                              .intr_type = GPIO_INTR_DISABLE };
    gpio_config(&rst_cfg);
    gpio_set_level(TP_PIN_NUM_TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(TP_PIN_NUM_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(50));

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_1,
        .sda_io_num = TP_PIN_NUM_TP_SDA,
        .scl_io_num = TP_PIN_NUM_TP_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .trans_queue_depth = 0,
        .flags = { .enable_internal_pullup = 1 },
    };
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &bus);
    if (err != ESP_OK) { ESP_LOGE(TAG, "I2C tàctil: %s", esp_err_to_name(err)); return err; }
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = CST816D_ADDR,
        .scl_speed_hz = 400000,
    };
    err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
    if (err != ESP_OK) { ESP_LOGE(TAG, "CST816D add_device: %s", esp_err_to_name(err)); return err; }
    uint8_t chip_id = 0;
    esp_err_t rerr = ESP_FAIL;
    for (int attempt = 0; attempt < 3; attempt++) {
        rerr = cst_read_reg(0xA3, &chip_id, 1);
        if (rerr == ESP_OK) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (rerr != ESP_OK) {
        ESP_LOGW(TAG, "CST816D sense resposta a 0xA3 (%s, continuant amb polling)", esp_err_to_name(rerr));
    } else {
        ESP_LOGI(TAG, "CST816D chip_id=0x%02X", chip_id);
    }
    s_ready = true;
    xTaskCreate(touch_poll_task, "touch_poll", 4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "Tàctil CST816D llest (toc curt -> callback)");
    return ESP_OK;
}

bool touch_manager_is_ready(void) { return s_ready; }
uint32_t touch_manager_tap_count(void) { return s_tap_count; }
void touch_manager_set_tap_cb(touch_tap_cb_t cb, void *ctx) {
    s_tap_cb = cb;
    s_tap_ctx = ctx;
}
void touch_manager_set_swipe_cb(touch_swipe_cb_t cb, void *ctx) {
    s_swipe_cb = cb;
    s_swipe_ctx = ctx;
}
