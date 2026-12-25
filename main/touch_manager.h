#pragma once
#include <stdbool.h>
#include "esp_err.h"

/* CST816D capacitive touch (I2C1: SDA=GPIO11, SCL=GPIO7, RST=GPIO6,
 * INT=GPIO12). Polls for taps; a short tap starts a voice turn
 * (record -> STT -> chat -> TTS) on the shared "veu" session. */
esp_err_t touch_manager_init(void);
bool touch_manager_is_ready(void);
uint32_t touch_manager_tap_count(void);
