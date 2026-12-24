#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    WIFI_MODE_NONE = 0,
    WIFI_MODE_AP,
    WIFI_MODE_STA,
} wifi_mode_t;

esp_err_t wifi_manager_init(void);
esp_err_t wifi_manager_connect_sta(const char *ssid, const char *pass);
void wifi_manager_start_ap(void);
wifi_mode_t wifi_manager_get_mode(void);
bool wifi_manager_is_connected(void);
void wifi_manager_get_ip(char *out, size_t out_len);
int wifi_manager_get_rssi(void);
void wifi_manager_get_ap_ssid(char *out, size_t out_len);
