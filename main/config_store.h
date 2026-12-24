#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define ELBOLA_DEFAULT_ENDPOINT "https://serveria.smi2000.net:9090/"
#define ELBOLA_DEFAULT_LLM_MODEL "qwen"
#define ELBOLA_DEFAULT_TTS_VOICE "omni-dona"
#define ELBOLA_DEFAULT_STT_MODEL "whisper-1"
#define ELBOLA_DEFAULT_STT_LANGUAGE "ca"

typedef struct {
    char wifi_ssid[64];
    char wifi_pass[64];
    char endpoint_url[128];
    char api_key[128];       /* Stored in NVS only. Never committed to git. */
    char llm_model[32];
    char stt_model[32];
    char stt_language[8];
    char tts_voice[48];
    bool ble_enabled;
    bool ble_advertise;
    uint32_t ble_scan_duration_ms;
} elbola_config_t;

esp_err_t config_store_init(void);
esp_err_t config_store_get(elbola_config_t *cfg);
esp_err_t config_store_set(const elbola_config_t *cfg);
esp_err_t config_store_set_str(const char *key, const char *value);
esp_err_t config_store_get_str(const char *key, char *out, size_t out_len);
