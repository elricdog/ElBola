#include "config_store.h"
#include <string.h>
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"

static const char *TAG = "config_store";
static const char *NS = "elbola";

/* RAM cache: NVS reads disable the flash cache, which asserts if the
 * calling task's stack is in PSRAM. Serving from RAM keeps HTTP handlers
 * (and other tasks) safe. */
static elbola_config_t s_cache;
static bool s_cache_valid = false;

static void config_defaults(elbola_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->endpoint_url, sizeof(cfg->endpoint_url), "%s", ELBOLA_DEFAULT_ENDPOINT);
    snprintf(cfg->llm_model, sizeof(cfg->llm_model), "%s", ELBOLA_DEFAULT_LLM_MODEL);
    snprintf(cfg->stt_model, sizeof(cfg->stt_model), "%s", ELBOLA_DEFAULT_STT_MODEL);
    snprintf(cfg->stt_language, sizeof(cfg->stt_language), "%s", ELBOLA_DEFAULT_STT_LANGUAGE);
    snprintf(cfg->tts_voice, sizeof(cfg->tts_voice), "%s", ELBOLA_DEFAULT_TTS_VOICE);
    cfg->ble_enabled = true;
    cfg->ble_advertise = true;
    cfg->ble_scan_ms = 10000;
}

static esp_err_t nvs_get_str_safe(nvs_handle_t h, const char *key, char *out, size_t len) {
    size_t required = len;
    esp_err_t err = nvs_get_str(h, key, out, &required);
    if (err == ESP_ERR_NVS_NOT_FOUND) { out[0] = '\0'; return ESP_OK; }
    return err;
}

esp_err_t config_store_init(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    /* Do NOT seed defaults here: config_store_get() already falls back
     * per-field to defaults, and seeding would overwrite saved WiFi creds. */
    return ESP_OK;
}

esp_err_t config_store_get(elbola_config_t *cfg) {
    if (!cfg) return ESP_ERR_INVALID_ARG;
    if (s_cache_valid) { *cfg = s_cache; return ESP_OK; }
    config_defaults(cfg);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    nvs_get_str_safe(h, "wifi_ssid", cfg->wifi_ssid, sizeof(cfg->wifi_ssid));
    nvs_get_str_safe(h, "wifi_pass", cfg->wifi_pass, sizeof(cfg->wifi_pass));
    nvs_get_str_safe(h, "endpoint_url", cfg->endpoint_url, sizeof(cfg->endpoint_url));
    nvs_get_str_safe(h, "api_key", cfg->api_key, sizeof(cfg->api_key));
    nvs_get_str_safe(h, "llm_model", cfg->llm_model, sizeof(cfg->llm_model));
    nvs_get_str_safe(h, "stt_model", cfg->stt_model, sizeof(cfg->stt_model));
    nvs_get_str_safe(h, "stt_language", cfg->stt_language, sizeof(cfg->stt_language));
    nvs_get_str_safe(h, "tts_voice", cfg->tts_voice, sizeof(cfg->tts_voice));
    uint8_t v;
    if (nvs_get_u8(h, "ble_enabled", &v) == ESP_OK) cfg->ble_enabled = v != 0;
    if (nvs_get_u8(h, "ble_advertise", &v) == ESP_OK) cfg->ble_advertise = v != 0;
    uint32_t u;
    if (nvs_get_u32(h, "ble_scan_ms", &u) == ESP_OK && u >= 1000 && u <= 60000)
        cfg->ble_scan_ms = u;
    nvs_close(h);
    /* Fall back to defaults for fields left empty by older firmware. */
    if (!cfg->endpoint_url[0]) snprintf(cfg->endpoint_url, sizeof(cfg->endpoint_url), "%s", ELBOLA_DEFAULT_ENDPOINT);
    if (!cfg->llm_model[0]) snprintf(cfg->llm_model, sizeof(cfg->llm_model), "%s", ELBOLA_DEFAULT_LLM_MODEL);
    if (!cfg->stt_model[0]) snprintf(cfg->stt_model, sizeof(cfg->stt_model), "%s", ELBOLA_DEFAULT_STT_MODEL);
    if (!cfg->stt_language[0]) snprintf(cfg->stt_language, sizeof(cfg->stt_language), "%s", ELBOLA_DEFAULT_STT_LANGUAGE);
    if (!cfg->tts_voice[0]) snprintf(cfg->tts_voice, sizeof(cfg->tts_voice), "%s", ELBOLA_DEFAULT_TTS_VOICE);
    s_cache = *cfg;
    s_cache_valid = true;
    return ESP_OK;
}

esp_err_t config_store_set(const elbola_config_t *cfg) {
    if (!cfg) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    nvs_set_str(h, "wifi_ssid", cfg->wifi_ssid);
    nvs_set_str(h, "wifi_pass", cfg->wifi_pass);
    nvs_set_str(h, "endpoint_url", cfg->endpoint_url);
    nvs_set_str(h, "api_key", cfg->api_key);
    nvs_set_str(h, "llm_model", cfg->llm_model);
    nvs_set_str(h, "stt_model", cfg->stt_model);
    nvs_set_str(h, "stt_language", cfg->stt_language);
    nvs_set_str(h, "tts_voice", cfg->tts_voice);
    nvs_set_u8(h, "ble_enabled", cfg->ble_enabled ? 1 : 0);
    nvs_set_u8(h, "ble_advertise", cfg->ble_advertise ? 1 : 0);
    nvs_set_u32(h, "ble_scan_ms", cfg->ble_scan_ms);
    err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) {
        s_cache = *cfg;
        s_cache_valid = true;
        ESP_LOGI(TAG, "Configuracio guardada (SSID='%s', BLE=%d)", cfg->wifi_ssid, cfg->ble_enabled);
    }
    return err;
}

esp_err_t config_store_set_str(const char *key, const char *value) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, key, value ? value : "");
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) s_cache_valid = false; /* reload on next get */
    return err;
}

esp_err_t config_store_get_str(const char *key, char *out, size_t out_len) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    err = nvs_get_str(h, key, out, &out_len);
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) { out[0] = '\0'; return ESP_OK; }
    return err;
}
