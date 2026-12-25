#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#define FM_MAX_ENTRIES 64

typedef struct {
    char name[64];
    bool is_dir;
    size_t size;
    int64_t mtime;
} fm_entry_t;

/* Storage base: "/webdata" (SPIFFS) by default, "/sdcard" when the TF
 * card is mounted. Set once at boot via fm_set_base(). */
void fm_set_base(const char *base);
const char *fm_base(void);

/* Converts a web path ("/plugins/foo.html") to a storage path
 * (base + "/plugins/foo.html"). Rejects traversal outside the base. */
esp_err_t fm_resolve(const char *web_path, char *out, size_t out_len);

/* Lists a directory into entries (max FM_MAX_ENTRIES). Returns count. */
esp_err_t fm_list(const char *web_path, fm_entry_t *entries, int *count);

/* Reads a whole file into a malloc'd buffer (caller frees). */
esp_err_t fm_read(const char *web_path, uint8_t **out, size_t *out_len);

/* Writes (creates/truncates) a file. Makes a .bak copy if it exists. */
esp_err_t fm_write(const char *web_path, const uint8_t *data, size_t len);

esp_err_t fm_mkdir(const char *web_path);
esp_err_t fm_rename(const char *from_web, const char *to_web);
esp_err_t fm_delete(const char *web_path); /* file or directory (recursive) */
bool fm_exists(const char *web_path);
const char *fm_content_type(const char *web_path);
