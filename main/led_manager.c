#include "led_manager.h"
#include <math.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/ledc.h"
#include "board_config.h"
#include "display_manager.h"

static const char *TAG = "led_manager";

#define LEDC_TIMER  LEDC_TIMER_0
#define LEDC_MODE   LEDC_LOW_SPEED_MODE
#define LEDC_CH     LEDC_CHANNEL_0
#define LEDC_FREQ   5000
#define LEDC_RES    LEDC_TIMER_10_BIT

static volatile int s_state = FACE_IDLE;

/* Brightness pattern per state, t in 40 ms ticks. The LED is monochrome,
 * so states are told apart by rhythm and brightness. */
static float duty_for(int state, unsigned t) {
    switch (state) {
        case FACE_LISTENING: /* fast pulse while recording/transcribing */
            return 0.15f + 0.75f * (sinf(2.0f * (float)M_PI * t / 10.0f) > 0 ? 1.0f : 0.15f);
        case FACE_THINKING: /* radar sweep while STT/LLM run */
            return 0.1f + 0.8f * ((t % 25) / 25.0f);
        case FACE_SPEAKING: /* shimmer while TTS plays */
            return 0.3f + 0.6f * fabsf(sinf(2.0f * (float)M_PI * t / 4.0f)) *
                   (0.6f + 0.4f * sinf(2.0f * (float)M_PI * t / 13.0f));
        case FACE_HAPPY: /* two quick flashes, then rest */
            if (t < 4 || (t >= 8 && t < 12)) return 1.0f;
            return 0.25f + 0.2f * sinf(2.0f * (float)M_PI * t / 60.0f);
        case FACE_SAD: /* dim, very slow */
            return 0.05f + 0.15f * (1.0f + sinf(2.0f * (float)M_PI * t / 150.0f)) * 0.5f;
        case FACE_SURPRISED: /* three full flashes */
            if ((t % 8) < 3 && t < 24) return 1.0f;
            return 0.2f;
        case FACE_IDLE:
        default: /* slow breathing, never fully off */
            return 0.08f + 0.35f * (1.0f + sinf(2.0f * (float)M_PI * t / 75.0f)) * 0.5f;
    }
}

static void led_task(void *arg) {
    (void)arg;
    unsigned t = 0;
    while (1) {
        float duty = duty_for(s_state, t);
        if (duty < 0) duty = 0;
        if (duty > 1) duty = 1;
        ledc_set_duty(LEDC_MODE, LEDC_CH, (int)(duty * 1023));
        ledc_update_duty(LEDC_MODE, LEDC_CH);
        t++;
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}

void led_manager_set_state(face_state_t state) { s_state = state; }

esp_err_t led_manager_init(void) {
    ledc_timer_config_t tc = {
        .speed_mode = LEDC_MODE, .duty_resolution = LEDC_RES,
        .timer_num = LEDC_TIMER, .freq_hz = LEDC_FREQ, .clk_cfg = LEDC_AUTO_CLK };
    esp_err_t err = ledc_timer_config(&tc);
    if (err != ESP_OK) { ESP_LOGE(TAG, "ledc_timer: %s", esp_err_to_name(err)); return err; }
    ledc_channel_config_t ch = {
        .gpio_num = BUILTIN_LED_GPIO, .speed_mode = LEDC_MODE, .channel = LEDC_CH,
        .intr_type = LEDC_INTR_DISABLE, .timer_sel = LEDC_TIMER, .duty = 0, .hpoint = 0 };
    err = ledc_channel_config(&ch);
    if (err != ESP_OK) { ESP_LOGE(TAG, "ledc_channel: %s", esp_err_to_name(err)); return err; }
    xTaskCreate(led_task, "led", 2048, NULL, 3, NULL);
    ESP_LOGI(TAG, "LED d'estat actiu (GPIO%d)", BUILTIN_LED_GPIO);
    return ESP_OK;
}
