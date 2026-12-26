#pragma once
#include "esp_err.h"

/* BOOT button (GPIO 0, active-low). Short presses (<500 ms) go through the
 * press callback; holds >=1200 ms fire the long-press callback once. */
typedef void (*button_press_cb_t)(void *ctx);

esp_err_t button_manager_init(void);
void button_manager_set_press_cb(button_press_cb_t cb, void *ctx);
void button_manager_set_long_press_cb(button_press_cb_t cb, void *ctx);
