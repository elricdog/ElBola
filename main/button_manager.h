#pragma once
#include "esp_err.h"

/* BOOT button (GPIO 0, active-low). Reports short presses (<500 ms)
 * through a callback; long presses are ignored. */
typedef void (*button_press_cb_t)(void *ctx);

esp_err_t button_manager_init(void);
void button_manager_set_press_cb(button_press_cb_t cb, void *ctx);
