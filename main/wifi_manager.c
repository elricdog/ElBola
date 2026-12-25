#include "wifi_manager.h"
#include <string.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "esp_sntp.h"
#include "mdns.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "config_store.h"

static const char *TAG = "wifi_manager";
static elbola_wifi_mode_t s_mode = ELBOLA_WIFI_NONE;
static bool s_connected = false;
static char s_ap_ssid[32] = {0};
static esp_netif_t *s_sta_netif = NULL;
static esp_netif_t *s_ap_netif = NULL;

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        s_connected = false;
        ESP_LOGW(TAG, "WiFi STA desconnectat, reintent...");
        esp_wifi_connect();
    } else if (id == WIFI_EVENT_AP_START) {
        ESP_LOGI(TAG, "Hotspot actiu: %s (192.168.4.1)", s_ap_ssid);
    }
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        s_connected = true;
        ESP_LOGI(TAG, "STA connectat, IP: " IPSTR, IP2STR(&event->ip_info.ip));
        if (esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_RESET) {
            esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
            esp_sntp_setservername(0, "pool.ntp.org");
            esp_sntp_init();
            ESP_LOGI(TAG, "SNTP iniciat (pool.ntp.org)");
        }
    }
}

static void mdns_start(void) {
    esp_err_t err = mdns_init();
    if (err != ESP_OK) { ESP_LOGW(TAG, "mDNS no disponible: %s", esp_err_to_name(err)); return; }
    mdns_hostname_set("elbola");
    mdns_instance_name_set("ElBola");
    ESP_LOGI(TAG, "mDNS actiu: http://elbola.local/");
}

static void start_ap_internal(void) {
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "ElBola-%02X%02X", mac[4], mac[5]);
    if (!s_ap_netif) s_ap_netif = esp_netif_create_default_wifi_ap();
    wifi_config_t cfg = {0};
    snprintf((char *)cfg.ap.ssid, sizeof(cfg.ap.ssid), "%s", s_ap_ssid);
    snprintf((char *)cfg.ap.password, sizeof(cfg.ap.password), "elbola123");
    cfg.ap.ssid_len = strlen(s_ap_ssid);
    cfg.ap.channel = 1;
    cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    cfg.ap.max_connection = 4;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    s_mode = ELBOLA_WIFI_AP;
    s_connected = false;
}

esp_err_t wifi_manager_init(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_wifi_init(&((wifi_init_config_t)WIFI_INIT_CONFIG_DEFAULT())));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip_event, NULL));

    elbola_config_t cfg;
    config_store_get(&cfg);
    mdns_start();
    if (cfg.wifi_ssid[0] != '\0') {
        esp_err_t err = wifi_manager_connect_sta(cfg.wifi_ssid, cfg.wifi_pass);
        if (err != ESP_OK) start_ap_internal();
    } else {
        ESP_LOGI(TAG, "Sense WiFi configurat: mode hotspot");
        start_ap_internal();
    }
    return ESP_OK;
}

esp_err_t wifi_manager_connect_sta(const char *ssid, const char *pass) {
    if (!ssid || !ssid[0]) return ESP_ERR_INVALID_ARG;
    wifi_config_t cfg = {0};
    strncpy((char *)cfg.sta.ssid, ssid, sizeof(cfg.sta.ssid) - 1);
    strncpy((char *)cfg.sta.password, pass ? pass : "", sizeof(cfg.sta.password) - 1);
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    s_mode = ELBOLA_WIFI_STA;
    s_connected = false;
    ESP_LOGI(TAG, "Connectant a WiFi '%s'...", ssid);
    return ESP_OK;
}

void wifi_manager_start_ap(void) { start_ap_internal(); }

elbola_wifi_mode_t wifi_manager_get_mode(void) { return s_mode; }
bool wifi_manager_is_connected(void) { return s_connected; }

void wifi_manager_get_ip(char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    out[0] = '\0';
    esp_netif_ip_info_t info;
    if (s_mode == ELBOLA_WIFI_STA && s_sta_netif && s_connected &&
        esp_netif_get_ip_info(s_sta_netif, &info) == ESP_OK) {
        snprintf(out, out_len, IPSTR, IP2STR(&info.ip));
    } else if (s_mode == ELBOLA_WIFI_AP) {
        snprintf(out, out_len, "192.168.4.1");
    }
}

int wifi_manager_get_rssi(void) {
    if (s_mode != ELBOLA_WIFI_STA || !s_connected) return 0;
    wifi_ap_record_t rec;
    if (esp_wifi_sta_get_ap_info(&rec) == ESP_OK) return rec.rssi;
    return 0;
}

void wifi_manager_get_ap_ssid(char *out, size_t out_len) {
    if (out && out_len) snprintf(out, out_len, "%s", s_ap_ssid);
}

void wifi_manager_get_sta_ssid(char *out, size_t out_len) {
    if (!out || !out_len) return;
    out[0] = '\0';
    wifi_config_t cfg;
    if (esp_wifi_get_config(WIFI_IF_STA, &cfg) == ESP_OK)
        snprintf(out, out_len, "%s", (const char *)cfg.sta.ssid);
}
