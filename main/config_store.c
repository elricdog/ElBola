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
    cfg->tts_num_step = 8; /* fast synthesis by default; web panel can raise it */
    snprintf(cfg->bot_name, sizeof(cfg->bot_name), "ElBola");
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
    /* Multi-network slots wifi0..wifiN (ssid/pass pairs). */
    for (int i = 0; i < ELBOLA_MAX_WIFI_NETWORKS; i++) {
        char key[16];
        snprintf(key, sizeof(key), "wifi%d_ssid", i);
        nvs_get_str_safe(h, key, cfg->wifi_networks[i].ssid, sizeof(cfg->wifi_networks[i].ssid));
        snprintf(key, sizeof(key), "wifi%d_pass", i);
        nvs_get_str_safe(h, key, cfg->wifi_networks[i].pass, sizeof(cfg->wifi_networks[i].pass));
        if (cfg->wifi_networks[i].ssid[0]) cfg->wifi_network_count++;
    }
    if (cfg->wifi_network_count == 0 && cfg->wifi_ssid[0]) {
        /* Migrate the legacy single network. */
        strncpy(cfg->wifi_networks[0].ssid, cfg->wifi_ssid, sizeof(cfg->wifi_networks[0].ssid) - 1);
        strncpy(cfg->wifi_networks[0].pass, cfg->wifi_pass, sizeof(cfg->wifi_networks[0].pass) - 1);
        cfg->wifi_network_count = 1;
    }
    nvs_get_str_safe(h, "endpoint_url", cfg->endpoint_url, sizeof(cfg->endpoint_url));
    nvs_get_str_safe(h, "api_key", cfg->api_key, sizeof(cfg->api_key));
    nvs_get_str_safe(h, "llm_model", cfg->llm_model, sizeof(cfg->llm_model));
    nvs_get_str_safe(h, "stt_model", cfg->stt_model, sizeof(cfg->stt_model));
    nvs_get_str_safe(h, "stt_language", cfg->stt_language, sizeof(cfg->stt_language));
    nvs_get_str_safe(h, "tts_voice", cfg->tts_voice, sizeof(cfg->tts_voice));
    int32_t steps = 0;
    if (nvs_get_i32(h, "tts_steps", &steps) == ESP_OK && steps > 0) cfg->tts_num_step = steps;
    uint8_t greet = 0;
    if (nvs_get_u8(h, "greet_boot", &greet) == ESP_OK) cfg->boot_greeting = greet != 0;
    uint8_t dbg = 0;
    if (nvs_get_u8(h, "dbg_myv", &dbg) == ESP_OK) cfg->debug_my_voice = dbg != 0;
    nvs_get_str_safe(h, "bot_name", cfg->bot_name, sizeof(cfg->bot_name));
    nvs_get_str_safe(h, "sys_context", cfg->system_context, sizeof(cfg->system_context));
    nvs_get_str_safe(h, "tz", cfg->tz, sizeof(cfg->tz));
    nvs_close(h);
    /* Fall back to defaults for fields left empty by older firmware. */
    if (!cfg->endpoint_url[0]) snprintf(cfg->endpoint_url, sizeof(cfg->endpoint_url), "%s", ELBOLA_DEFAULT_ENDPOINT);
    if (!cfg->llm_model[0]) snprintf(cfg->llm_model, sizeof(cfg->llm_model), "%s", ELBOLA_DEFAULT_LLM_MODEL);
    if (!cfg->stt_model[0]) snprintf(cfg->stt_model, sizeof(cfg->stt_model), "%s", ELBOLA_DEFAULT_STT_MODEL);
    if (!cfg->stt_language[0]) snprintf(cfg->stt_language, sizeof(cfg->stt_language), "%s", ELBOLA_DEFAULT_STT_LANGUAGE);
    if (!cfg->tz[0]) snprintf(cfg->tz, sizeof(cfg->tz), "%s", ELBOLA_DEFAULT_TZ);
    if (!cfg->tts_voice[0]) snprintf(cfg->tts_voice, sizeof(cfg->tts_voice), "%s", ELBOLA_DEFAULT_TTS_VOICE);
    if (!cfg->bot_name[0]) snprintf(cfg->bot_name, sizeof(cfg->bot_name), "ElBola");
    s_cache = *cfg;
    s_cache_valid = true;
    return ESP_OK;
}

esp_err_t config_store_set(const elbola_config_t *cfg) {
    if (!cfg) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    /* Keep legacy fields in sync with the first saved network. */
    if (cfg->wifi_network_count > 0 && cfg->wifi_networks[0].ssid[0]) {
        strncpy(cfg->wifi_ssid, cfg->wifi_networks[0].ssid, sizeof(cfg->wifi_ssid) - 1);
        strncpy(cfg->wifi_pass, cfg->wifi_networks[0].pass, sizeof(cfg->wifi_pass) - 1);
    }
    nvs_set_str(h, "wifi_ssid", cfg->wifi_ssid);
    nvs_set_str(h, "wifi_pass", cfg->wifi_pass);
    for (int i = 0; i < ELBOLA_MAX_WIFI_NETWORKS; i++) {
        char key[16];
        snprintf(key, sizeof(key), "wifi%d_ssid", i);
        nvs_set_str(h, key, i < cfg->wifi_network_count ? cfg->wifi_networks[i].ssid : "");
        snprintf(key, sizeof(key), "wifi%d_pass", i);
        nvs_set_str(h, key, i < cfg->wifi_network_count ? cfg->wifi_networks[i].pass : "");
    }
    nvs_set_str(h, "endpoint_url", cfg->endpoint_url);
    nvs_set_str(h, "api_key", cfg->api_key);
    nvs_set_str(h, "llm_model", cfg->llm_model);
    nvs_set_str(h, "stt_model", cfg->stt_model);
    nvs_set_str(h, "stt_language", cfg->stt_language);
    nvs_set_str(h, "tts_voice", cfg->tts_voice);
    nvs_set_i32(h, "tts_steps", cfg->tts_num_step > 0 ? cfg->tts_num_step : 8);
    nvs_set_u8(h, "greet_boot", cfg->boot_greeting ? 1 : 0);
    nvs_set_u8(h, "dbg_myv", cfg->debug_my_voice ? 1 : 0);
    nvs_set_str(h, "bot_name", cfg->bot_name);
    nvs_set_str(h, "sys_context", cfg->system_context);
    nvs_set_str(h, "tz", cfg->tz);
    err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) {
        s_cache = *cfg;
        s_cache_valid = true;
        ESP_LOGI(TAG, "Configuracio guardada (SSID='%s')", cfg->wifi_ssid);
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

esp_err_t config_store_add_wifi(const char *ssid, const char *pass) {
    if (!ssid || !ssid[0]) return ESP_ERR_INVALID_ARG;
    elbola_config_t cfg;
    if (config_store_get(&cfg) != ESP_OK) return ESP_FAIL;
    for (int i = 0; i < cfg.wifi_network_count; i++) {
        if (strcmp(cfg.wifi_networks[i].ssid, ssid) == 0) {
            strncpy(cfg.wifi_networks[i].pass, pass ? pass : "", sizeof(cfg.wifi_networks[i].pass) - 1);
            return config_store_set(&cfg);
        }
    }
    if (cfg.wifi_network_count >= ELBOLA_MAX_WIFI_NETWORKS) return ESP_ERR_NO_MEM;
    int i = cfg.wifi_network_count++;
    strncpy(cfg.wifi_networks[i].ssid, ssid, sizeof(cfg.wifi_networks[i].ssid) - 1);
    strncpy(cfg.wifi_networks[i].pass, pass ? pass : "", sizeof(cfg.wifi_networks[i].pass) - 1);
    return config_store_set(&cfg);
}

esp_err_t config_store_remove_wifi(const char *ssid) {
    if (!ssid || !ssid[0]) return ESP_ERR_INVALID_ARG;
    elbola_config_t cfg;
    if (config_store_get(&cfg) != ESP_OK) return ESP_FAIL;
    for (int i = 0; i < cfg.wifi_network_count; i++) {
        if (strcmp(cfg.wifi_networks[i].ssid, ssid) == 0) {
            for (int j = i; j + 1 < cfg.wifi_network_count; j++)
                cfg.wifi_networks[j] = cfg.wifi_networks[j + 1];
            cfg.wifi_network_count--;
            memset(&cfg.wifi_networks[cfg.wifi_network_count], 0, sizeof(cfg.wifi_networks[0]));
            return config_store_set(&cfg);
        }
    }
    return ESP_ERR_NOT_FOUND;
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
