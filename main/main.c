#include <stdio.h>
#include "esp_log.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "ble_manager.h"
#include "web_server.h"

static const char *TAG = "elbola";

void app_main(void) {
    ESP_LOGI(TAG, "=== ElBola 0.1.0-ble (ESP32-S3, jarvis-ball) ===");
    ESP_ERROR_CHECK(config_store_init());
    ESP_ERROR_CHECK(wifi_manager_init());
    ESP_ERROR_CHECK(ble_manager_init());
    ESP_ERROR_CHECK(web_server_start());
    ESP_LOGI(TAG, "ElBola llest. Web: http://192.168.4.1/ (hotspot) o http://elbola.local/");
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(60000));
    }
}
