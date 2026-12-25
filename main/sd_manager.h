#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

/* TF card (integrated slot, 1-bit SDMMC) for bulk storage:
 * plugins, documents, logs. Pins from the Spotpear TF wiring:
 * CLK=GPIO17, CMD=GPIO21, D0=GPIO18 (D1/D2/D3 and CD not wired).
 * Mounting is non-fatal: without a card the device falls back to SPIFFS. */
#define SD_MOUNT_POINT "/sdcard"

esp_err_t sd_manager_init(void);
bool sd_manager_is_mounted(void);
esp_err_t sd_manager_status_json(char *buf, size_t len);

/* Appends a timestamped line to /sdcard/logs/elbola.log (no-op if unmounted). */
void sd_log(const char *fmt, ...);
