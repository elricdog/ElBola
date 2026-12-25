#include "ota_manager.h"
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_https_ota.h"
#include "esp_ota_ops.h"
#include "cJSON.h"

static const char *TAG = "ota_manager";

const char *ota_current_version(void) { return ELBOLA_FIRMWARE_VERSION; }

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} grow_t;

static esp_err_t grow_handler(esp_http_client_event_t *evt) {
    grow_t *g = (grow_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        if (g->len + evt->data_len >= g->cap) {
            size_t ncap = g->cap ? g->cap * 2 : 8192;
            while (ncap < g->len + evt->data_len + 1) ncap *= 2;
            char *nb = realloc(g->buf, ncap);
            if (!nb) return ESP_ERR_NO_MEM;
            g->buf = nb;
            g->cap = ncap;
        }
        memcpy(g->buf + g->len, evt->data, evt->data_len);
        g->len += evt->data_len;
        g->buf[g->len] = '\0';
    }
    return ESP_OK;
}

esp_err_t ota_check_latest(char *latest_version, size_t latest_len,
                           char *download_url, size_t url_len) {
    char url[160];
    snprintf(url, sizeof(url), "https://api.github.com/repos/%s/releases/latest", ELBOLA_GITHUB_REPO);
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .event_handler = grow_handler,
        .timeout_ms = 20000,
        .buffer_size_tx = 1024,
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    grow_t g = {0};
    cfg.user_data = &g;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return ESP_FAIL;
    esp_http_client_set_header(client, "User-Agent", "ElBola-OTA");
    esp_http_client_set_header(client, "Accept", "application/vnd.github+json");
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || status < 200 || status >= 300 || !g.buf) {
        free(g.buf);
        return ESP_FAIL;
    }
    cJSON *root = cJSON_Parse(g.buf);
    free(g.buf);
    if (!root) return ESP_FAIL;
    cJSON *tag = cJSON_GetObjectItem(root, "tag_name");
    cJSON *assets = cJSON_GetObjectItem(root, "assets");
    if (!cJSON_IsString(tag) || !cJSON_IsArray(assets)) { cJSON_Delete(root); return ESP_FAIL; }
    const char *ver = tag->valuestring;
    if (ver[0] == 'v') ver++;
    strncpy(latest_version, ver, latest_len - 1);
    latest_version[latest_len - 1] = '\0';
    bool found = false;
    for (int i = 0; i < cJSON_GetArraySize(assets); i++) {
        cJSON *a = cJSON_GetArrayItem(assets, i);
        cJSON *name = cJSON_GetObjectItem(a, "name");
        cJSON *dl = cJSON_GetObjectItem(a, "browser_download_url");
        if (cJSON_IsString(name) && strcmp(name->valuestring, "elbola.bin") == 0 && cJSON_IsString(dl)) {
            strncpy(download_url, dl->valuestring, url_len - 1);
            download_url[url_len - 1] = '\0';
            found = true;
            break;
        }
    }
    cJSON_Delete(root);
    return found ? ESP_OK : ESP_FAIL;
}

esp_err_t ota_update_from_url(const char *url) {
    esp_http_client_config_t http_cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 300000,
        .buffer_size_tx = 1024,
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_https_ota_config_t ota_cfg = {
        .http_config = &http_cfg,
    };
    ESP_LOGI(TAG, "OTA: descarregant %s...", url);
    esp_err_t err = esp_https_ota(&ota_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "OTA fallida: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "OTA instal·lada. Reiniciant...");
    esp_restart();
    return ESP_OK;
}
