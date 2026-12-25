#pragma once
#include <stdbool.h>
#include "esp_err.h"

/* CST816D capacitive touch (I2C1: SDA=GPIO11, SCL=GPIO7, RST=GPIO6,
 * INT=GPIO12). Polls for short taps and reports them (with coordinates)
 * through a callback registered by the display manager, which decides
 * whether a tap is a widget action or a voice turn. */
typedef void (*touch_tap_cb_t)(int x, int y, void *ctx);

esp_err_t touch_manager_init(void);
bool touch_manager_is_ready(void);
uint32_t touch_manager_tap_count(void);
void touch_manager_set_tap_cb(touch_tap_cb_t cb, void *ctx);
