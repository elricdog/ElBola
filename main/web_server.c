#include "web_server.h"
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_chip_info.h"
#include "esp_mac.h"
#include "esp_psram.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "ble_manager.h"

static const char *TAG = "web_server";

extern const uint8_t _binary_index_html_start[] asm("_binary_index_html_start");
extern const uint8_t _binary_index_html_end[] asm("_binary_index_html_end");
extern const uint8_t _binary_app_js_start[] asm("_binary_app_js_start");
extern const uint8_t _binary_app_js_end[] asm("_binary_app_js_end");
extern const uint8_t _binary_style_css_start[] asm("_binary_style_css_start");
extern const uint8_t _binary_style_css_end[] asm("_binary_style_css_end");

static httpd_handle_t s_server = NULL;

static esp_err_t send_embedded(httpd_req_t *req, const uint8_t *start, const uint8_t *end, const char *ctype) {
    httpd_resp_set_type(req, ctype);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)start, end - start);
}

static esp_err_t send_json(httpd_req_t *req, const char *json) {
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t handle_root(httpd_req_t *req) {
    return send_embedded(req, _binary_index_html_start, _binary_index_html_end, "text/html; charset=utf-8");
}
static esp_err_t handle_app_js(httpd_req_t *req) {
    return send_embedded(req, _binary_app_js_start, _binary_app_js_end, "application/javascript; charset=utf-8");
}
static esp_err_t handle_style_css(httpd_req_t *req) {
    return send_embedded(req, _binary_style_css_start, _binary_style_css_end, "text/css; charset=utf-8");
}

static esp_err_t handle_device_info(httpd_req_t *req) {
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char ip[16];
    wifi_manager_get_ip(ip, sizeof(ip));
    char buf[1024];
    snprintf(buf, sizeof(buf),
        "{\"chip\":\"esp32s3\",\"cores\":%d,\"revision\":\"%d.%d\","
        "\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\","
        "\"psram_bytes\":%u,\"free_heap\":%u,\"min_free_heap\":%u,"
        "\"uptime_s\":%lld,\"firmware\":\"elbola 0.1.0-ble\","
        "\"wifi_mode\":%d,\"wifi_connected\":%s,\"wifi_ip\":\"%s\",\"wifi_rssi\":%d}",
        chip.cores, chip.revision / 100, chip.revision % 100,
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
        (unsigned)esp_psram_get_size(), (unsigned)esp_get_free_heap_size(),
        (unsigned)esp_get_minimum_free_heap_size(),
        (long long)(esp_timer_get_time() / 1000000LL),
        (int)wifi_manager_get_mode(), wifi_manager_is_connected() ? "true" : "false",
        ip, wifi_manager_get_rssi());
    return send_json(req, buf);
}

static esp_err_t handle_config_get(httpd_req_t *req) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    char buf[1024];
    snprintf(buf, sizeof(buf),
        "{\"wifi_ssid\":\"%s\",\"endpoint_url\":\"%s\",\"llm_model\":\"%s\","
        "\"stt_model\":\"%s\",\"stt_language\":\"%s\",\"tts_voice\":\"%s\","
        "\"api_key_set\":%s,\"ble_enabled\":%s,\"ble_advertise\":%s,\"ble_scan_duration_ms\":%lu}",
        cfg.wifi_ssid, cfg.endpoint_url, cfg.llm_model, cfg.stt_model, cfg.stt_language,
        cfg.tts_voice, cfg.api_key[0] ? "true" : "false",
        cfg.ble_enabled ? "true" : "false", cfg.ble_advertise ? "true" : "false",
        (unsigned long)cfg.ble_scan_duration_ms);
    return send_json(req, buf);
}

static esp_err_t handle_config_post(httpd_req_t *req) {
    char body[2048];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "JSON invalid");
    elbola_config_t cfg;
    config_store_get(&cfg);
    cJSON *item;
    #define GET_STR(field, key) do { item = cJSON_GetObjectItem(root, key); if (cJSON_IsString(item) && item->valuestring) strncpy(cfg.field, item->valuestring, sizeof(cfg.field) - 1); } while (0)
    #define GET_BOOL(field, key) do { item = cJSON_GetObjectItem(root, key); if (cJSON_IsBool(item)) cfg.field = cJSON_IsTrue(item); } while (0)
    GET_STR(wifi_ssid, "wifi_ssid");
    GET_STR(wifi_pass, "wifi_pass");
    GET_STR(endpoint_url, "endpoint_url");
    GET_STR(api_key, "api_key");
    GET_STR(llm_model, "llm_model");
    GET_STR(stt_model, "stt_model");
    GET_STR(stt_language, "stt_language");
    GET_STR(tts_voice, "tts_voice");
    GET_BOOL(ble_enabled, "ble_enabled");
    GET_BOOL(ble_advertise, "ble_advertise");
    item = cJSON_GetObjectItem(root, "ble_scan_duration_ms");
    if (cJSON_IsNumber(item) && item->valuedouble >= 1000 && item->valuedouble <= 60000)
        cfg.ble_scan_duration_ms = (uint32_t)item->valuedouble;
    #undef GET_STR
    #undef GET_BOOL
    cJSON_Delete(root);
    esp_err_t err = config_store_set(&cfg);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut guardar");
    ble_manager_set_enabled(cfg.ble_enabled);
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_ble_status(httpd_req_t *req) {
    char buf[1024];
    if (ble_manager_status_json(buf, sizeof(buf)) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "BLE no disponible");
    return send_json(req, buf);
}

static esp_err_t handle_ble_devices(httpd_req_t *req) {
    char *buf = malloc(8192);
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    esp_err_t err = ble_manager_devices_json(buf, 8192);
    if (err != ESP_OK) { free(buf); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "BLE no disponible"); }
    esp_err_t send_err = send_json(req, buf);
    free(buf);
    return send_err;
}

static esp_err_t handle_ble_services(httpd_req_t *req) {
    char *buf = malloc(8192);
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    esp_err_t err = ble_manager_services_json(buf, 8192);
    if (err != ESP_OK) { free(buf); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "BLE no disponible"); }
    esp_err_t send_err = send_json(req, buf);
    free(buf);
    return send_err;
}

static esp_err_t handle_ble_scan(httpd_req_t *req) {
    char body[256] = {0};
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    uint32_t duration = 10000;
    if (len > 0) {
        body[len] = '\0';
        cJSON *root = cJSON_Parse(body);
        if (root) {
            cJSON *item = cJSON_GetObjectItem(root, "duration_ms");
            if (cJSON_IsNumber(item)) duration = (uint32_t)item->valuedouble;
            cJSON_Delete(root);
        }
    }
    esp_err_t err = ble_manager_start_scan(duration);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Escaneig fallit");
    return send_json(req, "{\"ok\":true,\"scanning\":true}");
}

static esp_err_t handle_ble_stop_scan(httpd_req_t *req) {
    (void)httpd_req_recv(req, NULL, 0);
    esp_err_t err = ble_manager_stop_scan();
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Atura d'escaneig fallit");
    return send_json(req, "{\"ok\":true,\"scanning\":false}");
}

static esp_err_t handle_ble_connect(httpd_req_t *req) {
    char body[256];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "JSON invalid");
    cJSON *addr = cJSON_GetObjectItem(root, "address");
    if (!cJSON_IsString(addr) || !addr->valuestring) { cJSON_Delete(root); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta address"); }
    char addr_copy[18];
    strncpy(addr_copy, addr->valuestring, sizeof(addr_copy) - 1);
    addr_copy[sizeof(addr_copy) - 1] = '\0';
    cJSON_Delete(root);
    esp_err_t err = ble_manager_connect(addr_copy);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Connexió fallida");
    return send_json(req, "{\"ok\":true,\"connecting\":true}");
}

static esp_err_t handle_ble_disconnect(httpd_req_t *req) {
    (void)httpd_req_recv(req, NULL, 0);
    esp_err_t err = ble_manager_disconnect();
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Desconnexió fallida");
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_health(httpd_req_t *req) {
    return send_json(req, "{\"ok\":true,\"service\":\"elbola-web\"}");
}

esp_err_t web_server_start(void) {
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.max_open_sockets = 7;
    cfg.max_uri_handlers = 20;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 8192;
    ESP_ERROR_CHECK(httpd_start(&s_server, &cfg));

    const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = handle_root },
        { .uri = "/app.js", .method = HTTP_GET, .handler = handle_app_js },
        { .uri = "/style.css", .method = HTTP_GET, .handler = handle_style_css },
        { .uri = "/api/health", .method = HTTP_GET, .handler = handle_health },
        { .uri = "/api/device/info", .method = HTTP_GET, .handler = handle_device_info },
        { .uri = "/api/config", .method = HTTP_GET, .handler = handle_config_get },
        { .uri = "/api/config", .method = HTTP_POST, .handler = handle_config_post },
        { .uri = "/api/ble/status", .method = HTTP_GET, .handler = handle_ble_status },
        { .uri = "/api/ble/devices", .method = HTTP_GET, .handler = handle_ble_devices },
        { .uri = "/api/ble/services", .method = HTTP_GET, .handler = handle_ble_services },
        { .uri = "/api/ble/scan", .method = HTTP_POST, .handler = handle_ble_scan },
        { .uri = "/api/ble/stop_scan", .method = HTTP_POST, .handler = handle_ble_stop_scan },
        { .uri = "/api/ble/connect", .method = HTTP_POST, .handler = handle_ble_connect },
        { .uri = "/api/ble/disconnect", .method = HTTP_POST, .handler = handle_ble_disconnect },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &uris[i]));
    }
    ESP_LOGI(TAG, "Web ElBola servida al port 80");
    return ESP_OK;
}
