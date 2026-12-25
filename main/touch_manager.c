#include "touch_manager.h"
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "board_config.h"
#include "voice_turn.h"

static const char *TAG = "touch";
#define CST816D_ADDR 0x15

static bool s_ready = false;
static uint32_t s_tap_count = 0;
static bool s_turn_running = false;
static i2c_master_dev_handle_t s_dev = NULL;

static esp_err_t cst_read_reg(uint8_t reg, uint8_t *buf, size_t len) {
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, pdMS_TO_TICKS(100));
}

static void voice_turn_task(void *arg) {
    (void)arg;
    voice_turn_result_t res;
    esp_err_t err = voice_turn_run("veu", 4000, &res);
    if (res.reply) free(res.reply);
    if (err != ESP_OK) ESP_LOGW(TAG, "Torn de veu per tàctil fallit: %s", esp_err_to_name(err));
    s_turn_running = false;
    vTaskDelete(NULL);
}

static void touch_poll_task(void *arg) {
    (void)arg;
    bool pressed = false;
    int64_t press_start = 0;
    while (1) {
        uint8_t points = 0;
        if (cst_read_reg(0x02, &points, 1) == ESP_OK) {
            if (points > 0 && !pressed) {
                pressed = true;
                press_start = esp_timer_get_time() / 1000;
            } else if (points == 0 && pressed) {
                pressed = false;
                int64_t dur = esp_timer_get_time() / 1000 - press_start;
                if (dur < 500) { /* short tap */
                    s_tap_count++;
                    ESP_LOGI(TAG, "Toc detectat (%u ms) -> torn de veu", (unsigned)dur);
                    if (!s_turn_running) {
                        s_turn_running = true;
                        xTaskCreate(voice_turn_task, "voice_touch", 8192, NULL, 4, NULL);
                    }
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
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
    ESP_LOGI(TAG, "Tàctil CST816D llest (toc curt = torn de veu)");
    return ESP_OK;
}

bool touch_manager_is_ready(void) { return s_ready; }
uint32_t touch_manager_tap_count(void) { return s_tap_count; }
