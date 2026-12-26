#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define ELBOLA_DEFAULT_ENDPOINT "https://serveria.smi2000.net:9090/"
#define ELBOLA_DEFAULT_LLM_MODEL "qwen"
#define ELBOLA_DEFAULT_TTS_VOICE "omni-dona"
#define ELBOLA_DEFAULT_STT_MODEL "whisper-ca-3catparla" /* AINA Catalan-tuned Whisper */
#define ELBOLA_DEFAULT_STT_LANGUAGE "ca"
#define ELBOLA_DEFAULT_TZ "CET-1CEST,M3.5.0/2,M10.5.0/3" /* Europe/Madrid, DST auto */

#define ELBOLA_MAX_WIFI_NETWORKS 4

typedef struct {
    char ssid[64];
    char pass[64];
} wifi_network_t;

typedef struct {
    char wifi_ssid[64]; /* legacy: mirrors wifi_networks[0] */
    char wifi_pass[64];
    wifi_network_t wifi_networks[ELBOLA_MAX_WIFI_NETWORKS];
    int wifi_network_count;
    char endpoint_url[128];
    char api_key[128];       /* Stored in NVS only. Never committed to git. */
    char llm_model[32];
    char stt_model[32];
    char stt_language[8];
    char tts_voice[48];
    int tts_num_step;         /* OmniVoice diffusion steps (latency vs quality) */
    bool boot_greeting;       /* speak a self-introduction at boot (off by default) */
    bool debug_my_voice;      /* DEBUG: replay the recorded clip through the speaker before STT */
    char bot_name[32];        /* assistant name used in prompts and UI */
    char system_context[512]; /* extra instructions for the LLM */
    char tz[48];              /* POSIX TZ string (e.g. CET-1CEST,M3.5.0/2,M10.5.0/3) */
} elbola_config_t;

esp_err_t config_store_init(void);
esp_err_t config_store_get(elbola_config_t *cfg);
esp_err_t config_store_set(const elbola_config_t *cfg);
/* Adds a network (updates password if the SSID already exists). */
esp_err_t config_store_add_wifi(const char *ssid, const char *pass);
/* Removes a network by SSID. */
esp_err_t config_store_remove_wifi(const char *ssid);
esp_err_t config_store_set_str(const char *key, const char *value);
esp_err_t config_store_get_str(const char *key, char *out, size_t out_len);
