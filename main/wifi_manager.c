#include "wifi_manager.h"
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "esp_sntp.h"
#include "config_store.h"

/* Applies the configured POSIX TZ so localtime() shows local time (SNTP gives UTC). */
void wifi_manager_apply_tz(void) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    setenv("TZ", cfg.tz[0] ? cfg.tz : ELBOLA_DEFAULT_TZ, 1);
    tzset();
}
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
static bool s_trying = false; /* sequential auto-connect attempts in progress */

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        s_connected = false;
        if (s_trying) return; /* the attempt loop picks the next candidate */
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
            wifi_manager_apply_tz(); /* localtime() local once time is UTC */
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
    if (cfg.wifi_network_count > 0) {
        wifi_manager_connect_auto();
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

static const char *auth_label(wifi_auth_mode_t auth) {
    switch (auth) {
        case WIFI_AUTH_OPEN: return "open";
        case WIFI_AUTH_WEP: return "wep";
        case WIFI_AUTH_WPA_PSK: return "wpa";
        case WIFI_AUTH_WPA2_PSK: return "wpa2";
        case WIFI_AUTH_WPA_WPA2_PSK: return "wpa/wpa2";
        case WIFI_AUTH_WPA3_PSK: return "wpa3";
        case WIFI_AUTH_WPA2_WPA3_PSK: return "wpa2/wpa3";
        default: return "unknown";
    }
}

static esp_err_t sta_scan_records(wifi_ap_record_t **out, uint16_t *out_count) {
    wifi_scan_config_t scan_cfg = { .scan_type = WIFI_SCAN_TYPE_ACTIVE, .show_hidden = false };
    if (esp_wifi_scan_start(&scan_cfg, true) != ESP_OK) return ESP_FAIL;
    uint16_t count = 0;
    if (esp_wifi_scan_get_ap_num(&count) != ESP_OK || count == 0) return ESP_FAIL;
    if (count > 32) count = 32;
    wifi_ap_record_t *recs = malloc(sizeof(wifi_ap_record_t) * count);
    if (!recs) return ESP_ERR_NO_MEM;
    if (esp_wifi_scan_get_ap_records(&count, recs) != ESP_OK) { free(recs); return ESP_FAIL; }
    *out = recs;
    *out_count = count;
    return ESP_OK;
}

esp_err_t wifi_manager_connect_auto(void) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    if (cfg.wifi_network_count == 0) { start_ap_internal(); return ESP_OK; }
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    s_mode = ELBOLA_WIFI_STA;
    s_connected = false;
    wifi_ap_record_t *recs = NULL;
    uint16_t nrec = 0;
    if (sta_scan_records(&recs, &nrec) != ESP_OK) {
        /* Scan failed: fall back to the first saved network. */
        ESP_LOGW(TAG, "Escaneig fallit, intento la primera xarxa guardada");
        return wifi_manager_connect_sta(cfg.wifi_networks[0].ssid, cfg.wifi_networks[0].pass);
    }
    /* Candidates: saved networks visible, strongest RSSI first. */
    typedef struct { const wifi_network_t *net; int rssi; } cand_t;
    cand_t cands[ELBOLA_MAX_WIFI_NETWORKS];
    int ncand = 0;
    for (int i = 0; i < cfg.wifi_network_count; i++) {
        int best = -999;
        for (uint16_t r = 0; r < nrec; r++)
            if (strcmp((const char *)recs[r].ssid, cfg.wifi_networks[i].ssid) == 0 && recs[r].rssi > best)
                best = recs[r].rssi;
        if (best > -999) cands[ncand++] = (cand_t){ &cfg.wifi_networks[i], best };
    }
    free(recs);
    if (ncand == 0) {
        ESP_LOGW(TAG, "Cap xarxa guardada visible, intento la primera");
        return wifi_manager_connect_sta(cfg.wifi_networks[0].ssid, cfg.wifi_networks[0].pass);
    }
    for (int i = 0; i < ncand; i++)
        for (int j = i + 1; j < ncand; j++)
            if (cands[j].rssi > cands[i].rssi) { cand_t t = cands[i]; cands[i] = cands[j]; cands[j] = t; }
    s_trying = true;
    for (int i = 0; i < ncand; i++) {
        ESP_LOGI(TAG, "Auto-connect: intent %s (%d dBm)", cands[i].net->ssid, cands[i].rssi);
        wifi_config_t wcfg = {0};
        strncpy((char *)wcfg.sta.ssid, cands[i].net->ssid, sizeof(wcfg.sta.ssid) - 1);
        strncpy((char *)wcfg.sta.password, cands[i].net->pass, sizeof(wcfg.sta.password) - 1);
        wcfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
        if (esp_wifi_set_config(WIFI_IF_STA, &wcfg) != ESP_OK) continue;
        esp_wifi_connect();
        for (int t = 0; t < 120 && !s_connected; t++) vTaskDelay(pdMS_TO_TICKS(100));
        if (s_connected) {
            ESP_LOGI(TAG, "Auto-connect OK: %s", cands[i].net->ssid);
            s_trying = false;
            return ESP_OK;
        }
        esp_wifi_disconnect();
    }
    s_trying = false;
    ESP_LOGW(TAG, "Auto-connect fallit, reintent en segon pla amb la primera");
    return wifi_manager_connect_sta(cfg.wifi_networks[0].ssid, cfg.wifi_networks[0].pass);
}

esp_err_t wifi_manager_scan_json(char *buf, size_t buf_len) {
    if (!buf || buf_len == 0) return ESP_ERR_INVALID_ARG;
    bool was_ap = (s_mode == ELBOLA_WIFI_AP);
    if (was_ap) {
        /* Scanning needs STA mode; switch temporarily and restore AP. */
        esp_wifi_stop();
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_start());
    }
    wifi_ap_record_t *recs = NULL;
    uint16_t nrec = 0;
    esp_err_t err = sta_scan_records(&recs, &nrec);
    if (was_ap) start_ap_internal();
    if (err != ESP_OK) { snprintf(buf, buf_len, "[]"); return err; }
    /* Dedupe by SSID (strongest first), skip hidden. */
    size_t pos = 0;
    pos += snprintf(buf + pos, buf_len - pos, "[");
    bool first = true;
    for (uint16_t i = 0; i < nrec; i++) {
        if (recs[i].ssid[0] == '\0') continue;
        bool dup = false;
        for (uint16_t j = 0; j < i; j++)
            if (recs[j].ssid[0] && strcmp((const char *)recs[j].ssid, (const char *)recs[i].ssid) == 0) dup = true;
        if (dup) continue;
        if (pos + 128 >= buf_len) break;
        pos += snprintf(buf + pos, buf_len - pos, "%s{\"ssid\":\"%s\",\"rssi\":%d,\"auth\":\"%s\",\"channel\":%d}",
                        first ? "" : ",", (const char *)recs[i].ssid, recs[i].rssi,
                        auth_label(recs[i].authmode), recs[i].primary);
        first = false;
    }
    if (pos + 2 < buf_len) snprintf(buf + pos, buf_len - pos, "]");
    free(recs);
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
