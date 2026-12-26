#include <stdio.h>
#include <string.h>
#include "esp_random.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_ota_ops.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "session_store.h"
#include "web_server.h"
#include "display_manager.h"
#include "audio_manager.h"
#include "sd_manager.h"
#include "touch_manager.h"
#include "button_manager.h"
#include "led_manager.h"
#include "log_ring.h"
#include "llm_client.h"

static const char *TAG = "elbola";

/* Boot greeting: a short Catalan self-introduction, different each time. */
static void greet_task(void *arg) {
    (void)arg;
    static const char *greetings[] = {
        "Hola! Soc en ElBola, el teu assistent de veu.",
        "Bon dia! Soc en ElBola, a punt per ajudar-te.",
        "Hola, soc en ElBola. Què fem?",
        "Soc en ElBola i estic llest per treballar amb tu.",
        "Hola! En ElBola al comandament.",
        "Endavant! Soc en ElBola, digues el que necessites.",
        "Aquí estic: soc en ElBola, el teu company digital.",
        "Hola! Preparat per escoltar-te. Soc en ElBola.",
    };
    /* Wait for WiFi so the TTS endpoint is reachable (up to 30 s). */
    for (int i = 0; i < 60 && !wifi_manager_is_connected(); i++)
        vTaskDelay(pdMS_TO_TICKS(500));
    const char *phrase = greetings[esp_random() % (sizeof(greetings) / sizeof(greetings[0]))];
    ESP_LOGI(TAG, "Salutació: %s", phrase);
    display_manager_set_text(phrase);
    display_manager_set_face(FACE_HAPPY);
    uint8_t *wav = NULL;
    size_t wav_len = 0;
    display_manager_set_phase("RX");
    if (llm_tts(phrase, NULL, &wav, &wav_len) == ESP_OK && wav) {
        display_manager_set_phase("TTS");
        audio_manager_play_pcm(wav, wav_len);
        free(wav);
    } else {
        ESP_LOGW(TAG, "Salutació sense àudio (TTS no disponible)");
    }
    display_manager_set_face(FACE_IDLE);
    display_manager_set_phase("IDLE");
    vTaskDelete(NULL);
}

/* Serial provisioning fallback (useful when the PC has no WiFi to join the AP).
 * Commands: "wifi <ssid> <pass>", "help". */
static void serial_provision_task(void *arg) {
    (void)arg;
    uart_config_t cfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(UART_NUM_0, 1024, 0, 0, NULL, 0);
    if (err == ESP_OK) uart_param_config(UART_NUM_0, &cfg);
    ESP_LOGI(TAG, "Provisio serial llesta (uart_driver_install: %s)", esp_err_to_name(err));
    char line[128];
    size_t len = 0;
    while (1) {
        uint8_t b;
        int r = uart_read_bytes(UART_NUM_0, &b, 1, pdMS_TO_TICKS(200));
        if (r <= 0) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        if (b == '\n' || b == '\r') {
            if (len == 0) continue;
            line[len] = '\0';
            ESP_LOGI(TAG, "Serial cmd: %s", line);
            if (strncmp(line, "wifi ", 5) == 0) {
                char ssid[64] = {0};
                char pass[64] = {0};
                if (sscanf(line + 5, "%63s %63s", ssid, pass) >= 1) {
                    elbola_config_t c;
                    config_store_get(&c);
                    strncpy(c.wifi_ssid, ssid, sizeof(c.wifi_ssid) - 1);
                    strncpy(c.wifi_pass, pass, sizeof(c.wifi_pass) - 1);
                    if (config_store_set(&c) == ESP_OK) {
                        ESP_LOGI(TAG, "WiFi guardat: %s. Connectant...", ssid);
                        wifi_manager_connect_sta(ssid, pass);
                    }
                }
            } else if (strcmp(line, "help") == 0) {
                ESP_LOGI(TAG, "Comandes: wifi <ssid> <pass> | help");
            }
            len = 0;
        } else if (len < sizeof(line) - 1) {
            line[len++] = (char)b;
        }
    }
}

void app_main(void) {
    log_ring_init(); /* capture boot logs into the RAM ring for the web */
    ESP_LOGI(TAG, "=== ElBola (ESP32-S3, jarvis-ball) ===");
    ESP_ERROR_CHECK(config_store_init());
    wifi_manager_apply_tz(); /* TZ before anything prints local time */
    ESP_ERROR_CHECK(session_store_init());
    if (led_manager_init() != ESP_OK)
        ESP_LOGW(TAG, "LED d'estat no disponible");
    /* Order matters: internal DRAM (~190 KB) must hold WiFi + httpd
     * stack. Audio first (I2S DMA is idle between uses), then display
     * (its DMA buffers need contiguous internal RAM that the WiFi
     * driver fragments), then WiFi, then web (internal httpd stack;
     * flash access asserts on PSRAM stacks). */
    if (audio_manager_init() != ESP_OK)
        ESP_LOGW(TAG, "Àudio no disponible (continuant sense micròfon/altaveu)");
    ESP_LOGI(TAG, "heap intern després audio: %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    /* Display before WiFi: its DMA buffers need contiguous internal RAM
     * that the WiFi driver fragments. */
    if (touch_manager_init() != ESP_OK)
        ESP_LOGW(TAG, "Tàctil no disponible (continuant sense toc)");
    if (display_manager_init() != ESP_OK)
        ESP_LOGW(TAG, "Pantalla no disponible (continuant sense display)");
    if (button_manager_init() != ESP_OK)
        ESP_LOGW(TAG, "Botó BOOT no disponible");
    /* Greeting task created now, while internal DRAM is still contiguous
     * (later it fragments and an 8 KB stack cannot be allocated). It waits
     * for WiFi internally before speaking. Optional: web panel toggle. */
    elbola_config_t cfg_boot;
    config_store_get(&cfg_boot);
    if (cfg_boot.boot_greeting) {
        if (xTaskCreate(greet_task, "greet", 8192, NULL, 3, NULL) != pdPASS)
            ESP_LOGW(TAG, "Tasca de salutació no creada");
    } else {
        ESP_LOGI(TAG, "Salutació d'arrencada desactivada (configurable a la web)");
    }
    ESP_LOGI(TAG, "heap intern després display: %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    /* Web after WiFi: httpd_start needs lwIP/netif initialized first. */
    ESP_ERROR_CHECK(wifi_manager_init());
    ESP_LOGI(TAG, "heap intern després wifi: %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    ESP_ERROR_CHECK(web_server_start());
    /* TF card last (non-fatal): its failed mount attempt fragments the
     * heap, which would break httpd task allocation. When mounted,
     * file manager + plugins move to SD. */
    if (sd_manager_init() != ESP_OK)
        ESP_LOGW(TAG, "Sense TF: emmagatzematge a SPIFFS (/webdata)");
    ESP_LOGI(TAG, "heap intern final: %u bloc_max=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    esp_ota_mark_app_valid_cancel_rollback(); /* Confirm OTA: no rollback. */
    xTaskCreate(serial_provision_task, "serial_prov", 4096, NULL, 4, NULL);
    ESP_LOGI(TAG, "ElBola llest. Web: http://192.168.4.1/ (hotspot) o http://elbola.local/");
    while (1) {
        display_manager_tick(); /* rellotge, bateria, WiFi */
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
