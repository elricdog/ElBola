#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    FACE_IDLE = 0,
    FACE_LISTENING,
    FACE_THINKING,
    FACE_SPEAKING,
    FACE_HAPPY,
    FACE_SAD,
    FACE_SURPRISED,
} face_state_t;

esp_err_t display_manager_init(void);
/* Pause/resume the LVGL task (holds the LVGL lock). Used around BT
 * controller init, which panics if SPI DMA flushes run concurrently. */
void display_manager_pause(void);
void display_manager_resume(void);
void display_manager_set_face(face_state_t state);
void display_manager_set_text(const char *text); /* teleprompter (STT/TTS) */
void display_manager_set_battery(int percent, bool charging);
void display_manager_set_wifi(int rssi, bool connected);
void display_manager_tick(void); /* call periodically: clock + battery poll */
