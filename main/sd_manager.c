#include "sd_manager.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "file_manager.h"

static const char *TAG = "sd_manager";
static bool s_mounted = false;
static sdmmc_card_t *s_card = NULL;

/* The 1.28 BOX TF pinout is not published; probe free GPIO triples
 * with a VFS mount attempt (the mount deinitializes the host on
 * failure) until the card answers. */
/* Only GPIOs valid on ESP32-S3 QFN56 (22-25 are not bonded out). */
/* Only pins that fail fast (no card) and never hang the driver:
 * 27-36 overlap PSRAM/flash strapping and hang sdmmc_host_init_slot.
 * 38 is the display RST pin and 41 the battery-charging pin: probing
 * them reset the panel (black screen) / broke battery detection. */
static const struct { int clk, cmd, d0; } s_candidates[] = {
    { 17, 21, 18 }, /* DualEye guide */
    { 18, 21, 17 },
    { 21, 17, 18 },
};

static esp_err_t try_mount(int clk, int cmd, int d0, bool format_if_failed) {
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.flags = SDMMC_HOST_FLAG_1BIT;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = 1;
    slot_config.clk = clk;
    slot_config.cmd = cmd;
    slot_config.d0 = d0;
    slot_config.d1 = -1;
    slot_config.d2 = -1;
    slot_config.d3 = -1;
    slot_config.cd = -1;
    slot_config.wp = -1;
    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = format_if_failed,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
    };
    return esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot_config,
                                   &mount_config, &s_card);
}

/* Probe in a background task: repeated mount attempts can take
 * seconds, which would trip the task watchdog on app_main. */
static void sd_probe_task(void *arg) {
    (void)arg;
    for (size_t i = 0; i < sizeof(s_candidates) / sizeof(s_candidates[0]); i++) {
        int clk = s_candidates[i].clk, cmd = s_candidates[i].cmd, d0 = s_candidates[i].d0;
        if (!GPIO_IS_VALID_GPIO(clk) || !GPIO_IS_VALID_GPIO(cmd) || !GPIO_IS_VALID_GPIO(d0)) continue;
        ESP_LOGI(TAG, "Prova TF CLK=%d CMD=%d D0=%d...", clk, cmd, d0);
        /* format_if_mount_failed only formats when the card answers
         * but has no FAT filesystem (blank card). */
        if (try_mount(clk, cmd, d0, true) == ESP_OK) {
            ESP_LOGI(TAG, "TF detectada: CLK=%d CMD=%d D0=%d", clk, cmd, d0);
            s_mounted = true;
            sdmmc_card_print_info(stdout, s_card);
            /* Bulk storage becomes the file-manager base (plugins, documents). */
            fm_set_base(SD_MOUNT_POINT);
            mkdir("/sdcard/plugins", 0775);
            mkdir("/sdcard/logs", 0775);
            mkdir("/sdcard/docs", 0775);
            ESP_LOGI(TAG, "TF muntada a %s (base de fitxers/plugins)", SD_MOUNT_POINT);
            sd_log("Boot ElBola (TF muntada)");
            break;
        }
    }
    if (!s_mounted)
        ESP_LOGW(TAG, "TF no detectada a cap candidat: segueixo amb SPIFFS");
    vTaskDelete(NULL);
}

esp_err_t sd_manager_init(void) {
    if (s_mounted) return ESP_OK;
    if (xTaskCreate(sd_probe_task, "sd_probe", 8192, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "No s'ha pogut crear la tasca de TF");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool sd_manager_is_mounted(void) { return s_mounted; }

esp_err_t sd_manager_status_json(char *buf, size_t len) {
    if (!s_mounted || !s_card) {
        snprintf(buf, len, "{\"mounted\":false,\"base\":\"/webdata\"}");
        return ESP_OK;
    }
    uint64_t total = 0, free_b = 0;
    esp_err_t err = esp_vfs_fat_info(SD_MOUNT_POINT, &total, &free_b);
    if (err != ESP_OK) {
        snprintf(buf, len, "{\"mounted\":true,\"base\":\"%s\",\"info_error\":\"%s\"}",
                 SD_MOUNT_POINT, esp_err_to_name(err));
        return ESP_OK;
    }
    snprintf(buf, len,
             "{\"mounted\":true,\"base\":\"%s\",\"total_bytes\":%llu,\"free_bytes\":%llu,"
             "\"is_mem\":%s,\"max_freq_khz\":%u}",
             SD_MOUNT_POINT, (unsigned long long)total, (unsigned long long)free_b,
             s_card->is_mem ? "true" : "false", (unsigned)s_card->max_freq_khz);
    return ESP_OK;
}

void sd_log(const char *fmt, ...) {
    if (!s_mounted) return;
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    time_t t = time(NULL);
    struct tm tmv;
    char ts[64] = "";
    if (localtime_r(&t, &tmv) && tmv.tm_year >= 124)
        snprintf(ts, sizeof(ts), "%04u-%02u-%02u %02u:%02u:%02u  ",
                 (unsigned)(tmv.tm_year + 1900), (unsigned)(tmv.tm_mon + 1),
                 (unsigned)tmv.tm_mday, (unsigned)tmv.tm_hour,
                 (unsigned)tmv.tm_min, (unsigned)tmv.tm_sec);
    FILE *f = fopen("/sdcard/logs/elbola.log", "a");
    if (!f) return;
    fprintf(f, "%s%s\n", ts, line);
    fclose(f);
}
