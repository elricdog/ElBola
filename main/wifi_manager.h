#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    ELBOLA_WIFI_NONE = 0,
    ELBOLA_WIFI_AP,
    ELBOLA_WIFI_STA,
} elbola_wifi_mode_t;

esp_err_t wifi_manager_init(void);
esp_err_t wifi_manager_connect_sta(const char *ssid, const char *pass);
void wifi_manager_start_ap(void);
elbola_wifi_mode_t wifi_manager_get_mode(void);
bool wifi_manager_is_connected(void);
void wifi_manager_get_ip(char *out, size_t out_len);
int wifi_manager_get_rssi(void);
void wifi_manager_get_ap_ssid(char *out, size_t out_len);
void wifi_manager_get_sta_ssid(char *out, size_t out_len);
