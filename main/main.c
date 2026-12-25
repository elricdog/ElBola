#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_ota_ops.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "ble_manager.h"
#include "session_store.h"
#include "web_server.h"

static const char *TAG = "elbola";

/* Serial provisioning fallback (useful when the PC has no WiFi to join the AP).
 * Commands: "wifi <ssid> <pass>", "ble on|off", "help". */
static void serial_provision_task(void *arg) {
    (void)arg;
    uart_config_t cfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(UART_NUM_0, 1024, 0, 0, NULL, 0);
    if (err == ESP_OK) uart_param_config(UART_NUM_0, &cfg);
    ESP_LOGI(TAG, "Provisio serial llesta (uart_driver_install: %s)", esp_err_to_name(err));
    char line[128];
    size_t len = 0;
    while (1) {
        uint8_t b;
        int r = uart_read_bytes(UART_NUM_0, &b, 1, pdMS_TO_TICKS(200));
        if (r <= 0) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        if (b == '\n' || b == '\r') {
            if (len == 0) continue;
            line[len] = '\0';
            ESP_LOGI(TAG, "Serial cmd: %s", line);
            if (strncmp(line, "wifi ", 5) == 0) {
                char ssid[64] = {0};
                char pass[64] = {0};
                if (sscanf(line + 5, "%63s %63s", ssid, pass) >= 1) {
                    elbola_config_t c;
                    config_store_get(&c);
                    strncpy(c.wifi_ssid, ssid, sizeof(c.wifi_ssid) - 1);
                    strncpy(c.wifi_pass, pass, sizeof(c.wifi_pass) - 1);
                    if (config_store_set(&c) == ESP_OK) {
                        ESP_LOGI(TAG, "WiFi guardat: %s. Connectant...", ssid);
                        wifi_manager_connect_sta(ssid, pass);
                    }
                }
            } else if (strcmp(line, "ble on") == 0 || strcmp(line, "ble off") == 0) {
                bool on = strcmp(line, "ble on") == 0;
                elbola_config_t c;
                config_store_get(&c);
                c.ble_enabled = on;
                config_store_set(&c);
                ble_manager_set_enabled(on);
            } else if (strcmp(line, "help") == 0) {
                ESP_LOGI(TAG, "Comandes: wifi <ssid> <pass> | ble on|off | help");
            }
            len = 0;
        } else if (len < sizeof(line) - 1) {
            line[len++] = (char)b;
        }
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "=== ElBola 0.1.0-ble (ESP32-S3, jarvis-ball) ===");
    ESP_ERROR_CHECK(config_store_init());
    ESP_ERROR_CHECK(session_store_init());
    ESP_ERROR_CHECK(wifi_manager_init());
    ESP_ERROR_CHECK(ble_manager_init());
    ESP_ERROR_CHECK(web_server_start());
    esp_ota_mark_app_valid_cancel_rollback(); /* Confirm OTA: no rollback. */
    xTaskCreate(serial_provision_task, "serial_prov", 4096, NULL, 4, NULL);
    ESP_LOGI(TAG, "ElBola llest. Web: http://192.168.4.1/ (hotspot) o http://elbola.local/");
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(60000));
    }
}
