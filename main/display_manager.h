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
/* State acronym shown over the WiFi widget: IDLE/HEAR/STT/LLM/RX/TTS. */
void display_manager_set_phase(const char *phase);
void display_manager_hide_toast(void); /* tap on screen dismisses it */
esp_err_t display_manager_capture_bmp(uint8_t **out, size_t *len); /* debug screenshot */
void display_manager_tick(void); /* call periodically: clock/date + widgets */
void display_manager_simulate_tap(int x, int y); /* test hook: same path as a real tap */
void display_manager_simulate_swipe(int dx, int dy); /* test hook: same path as a real swipe */
bool display_manager_turn_running(void);
