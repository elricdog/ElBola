#pragma once
#include "esp_err.h"
#include "display_manager.h"

/* The jarvis-ball has a single monochrome LED (GPIO48). States are shown
 * with distinct brightness rhythms (PWM), since the LED cannot change hue. */
esp_err_t led_manager_init(void);
void led_manager_set_state(face_state_t state);
