#include "button_manager.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "board_config.h"

static const char *TAG = "button";
static button_press_cb_t s_cb = NULL;
static void *s_ctx = NULL;
static button_press_cb_t s_long_cb = NULL; /* long press: settings */

static void button_poll_task(void *arg) {
    (void)arg;
    bool pressed = false;
    int64_t press_start = 0;
    int stable = 0;
    bool long_fired = false;
    while (1) {
        int level = gpio_get_level(BOOT_BUTTON_GPIO);
        if (level == 0 && !pressed) {
            if (++stable >= 2) { /* debounced press */
                pressed = true;
                press_start = esp_timer_get_time() / 1000;
                long_fired = false;
            }
        } else if (level == 0 && pressed && !long_fired) {
            /* Held long enough: fire the long-press callback once. */
            int64_t dur = esp_timer_get_time() / 1000 - press_start;
            if (dur >= 1200) {
                long_fired = true;
                ESP_LOGI(TAG, "Pulsació llarga (%lld ms)", (long long)dur);
                if (s_long_cb) s_long_cb(s_ctx);
            }
        } else if (level == 1 && pressed) {
            pressed = false;
            stable = 0;
            int64_t dur = esp_timer_get_time() / 1000 - press_start;
            if (dur < 500 && !long_fired) { /* short press */
                ESP_LOGI(TAG, "Pulsació curta (%lld ms)", (long long)dur);
                if (s_cb) s_cb(s_ctx);
            }
        } else if (level == 1) {
            stable = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

esp_err_t button_manager_init(void) {
    gpio_config_t cfg = { .pin_bit_mask = 1ULL << BOOT_BUTTON_GPIO,
                          .mode = GPIO_MODE_INPUT,
                          .pull_up_en = GPIO_PULLUP_ENABLE,
                          .pull_down_en = GPIO_PULLDOWN_DISABLE,
                          .intr_type = GPIO_INTR_DISABLE };
    esp_err_t err = gpio_config(&cfg);
    if (err != ESP_OK) { ESP_LOGE(TAG, "gpio_config: %s", esp_err_to_name(err)); return err; }
    if (xTaskCreate(button_poll_task, "btn_poll", 3072, NULL, 3, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "Botó BOOT llest (GPIO%d, pulsació curta)", BOOT_BUTTON_GPIO);
    return ESP_OK;
}

void button_manager_set_press_cb(button_press_cb_t cb, void *ctx) {
    s_cb = cb;
    s_ctx = ctx;
}

void button_manager_set_long_press_cb(button_press_cb_t cb, void *ctx) {
    s_long_cb = cb;
}
