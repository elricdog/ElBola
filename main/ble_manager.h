#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

typedef enum {
    BLE_STATE_DISABLED = 0,
    BLE_STATE_INIT,
    BLE_STATE_READY,
    BLE_STATE_SCANNING,
    BLE_STATE_CONNECTING,
    BLE_STATE_CONNECTED,
} ble_state_t;

esp_err_t ble_manager_init(void);
void ble_manager_set_enabled(bool enabled);
bool ble_manager_is_enabled(void);
esp_err_t ble_manager_start_scan(uint32_t duration_ms);
esp_err_t ble_manager_stop_scan(void);
esp_err_t ble_manager_connect(const char *addr_str);
esp_err_t ble_manager_disconnect(void);
ble_state_t ble_manager_get_state(void);
/* JSON builders: return ESP_OK and fill buf (NUL-terminated). */
esp_err_t ble_manager_status_json(char *buf, size_t len);
esp_err_t ble_manager_devices_json(char *buf, size_t len);
esp_err_t ble_manager_services_json(char *buf, size_t len);
