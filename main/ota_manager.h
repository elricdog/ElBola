#pragma once
#include <stddef.h>
#include "esp_err.h"

#define ELBOLA_FIRMWARE_VERSION "0.4.15"
#define ELBOLA_GITHUB_REPO "elricdog/ElBola"

const char *ota_current_version(void);

/* Checks GitHub Releases for a newer version. On success fills latest
 * version and the direct download URL of elbola.bin. */
esp_err_t ota_check_latest(char *latest_version, size_t latest_len,
                           char *download_url, size_t url_len);

/* Downloads and installs firmware from url into the inactive OTA partition.
 * Reboots on success. */
esp_err_t ota_update_from_url(const char *url);
