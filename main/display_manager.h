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
void display_manager_set_face(face_state_t state);
void display_manager_set_text(const char *text); /* teleprompter (STT/TTS) */
void display_manager_set_recording(bool recording); /* wave indicator */
void display_manager_button_press(void *ctx); /* BOOT button state machine */
void display_manager_show_toast(const char *text); /* STT result, 4 s */
esp_err_t display_manager_capture_bmp(uint8_t **out, size_t *len); /* debug screenshot */
void display_manager_tick(void); /* call periodically: clock/date + widgets */
