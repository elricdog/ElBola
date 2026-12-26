#include "file_manager.h"
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_log.h"

static const char *TAG = "file_manager";
static const char *s_base = "/webdata";

void fm_set_base(const char *base) {
    if (base && base[0] == '/') s_base = base;
}
const char *fm_base(void) { return s_base; }

esp_err_t fm_resolve(const char *web_path, char *out, size_t out_len) {
    if (!web_path || !out || out_len < 16) return ESP_ERR_INVALID_ARG;
    /* Normalize: must be absolute, no ".." segments. */
    if (web_path[0] != '/') return ESP_ERR_INVALID_ARG;
    char tmp[256];
    strncpy(tmp, web_path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';
    /* Collapse duplicate slashes and reject parent traversal. */
    char *p = tmp;
    while (*p) {
        if (p[0] == '/' && p[1] == '/' ) { memmove(p, p + 1, strlen(p + 1) + 1); continue; }
        if (p[0] == '/' && strncmp(p + 1, "..", 2) == 0 &&
            (p[3] == '/' || p[3] == '\0')) return ESP_ERR_INVALID_ARG;
        p++;
    }
    size_t n = strlen(tmp);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = '\0';
    if (strcmp(tmp, "/") == 0) { /* root: base alone, no trailing slash */
        if (strlen(s_base) + 1 > out_len) return ESP_ERR_INVALID_ARG;
        strcpy(out, s_base);
        return ESP_OK;
    }
    if (strlen(s_base) + strlen(tmp) + 1 > out_len) return ESP_ERR_INVALID_ARG;
    strcpy(out, s_base);
    strcat(out, tmp);
    return ESP_OK;
}

esp_err_t fm_list(const char *web_path, fm_entry_t *entries, int *count) {
    char path[256];
    if (fm_resolve(web_path, path, sizeof(path)) != ESP_OK) return ESP_ERR_INVALID_ARG;
    DIR *d = opendir(path);
    if (!d) return ESP_ERR_NOT_FOUND;
    int n = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && n < FM_MAX_ENTRIES) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char full[320];
        strncpy(full, path, sizeof(full) - 1);
        full[sizeof(full) - 1] = '\0';
        strncat(full, "/", sizeof(full) - strlen(full) - 1);
        strncat(full, ent->d_name, sizeof(full) - strlen(full) - 1);
        struct stat st;
        bool is_dir = false;
        size_t size = 0;
        int64_t mtime = 0;
        if (stat(full, &st) == 0) {
            is_dir = S_ISDIR(st.st_mode);
            size = is_dir ? 0 : (size_t)st.st_size;
            mtime = st.st_mtime;
        }
        /* This VFS answers stat() with zeros and opendir() succeeds even on
         * files, so probe with fopen first: a readable path is a file with a
         * real byte size; only when it cannot be opened do we test for dir. */
        if (size == 0 && !is_dir) {
            FILE *f = fopen(full, "rb");
            if (f) {
                fseek(f, 0, SEEK_END);
                long s = ftell(f);
                fclose(f);
                if (s > 0) size = (size_t)s;
            } else {
                DIR *t = opendir(full);
                if (t) { closedir(t); is_dir = true; }
            }
        }
        strncpy(entries[n].name, ent->d_name, sizeof(entries[n].name) - 1);
        entries[n].is_dir = is_dir;
        entries[n].size = size;
        entries[n].mtime = mtime;
        n++;
    }
    closedir(d);
    *count = n;
    return ESP_OK;
}

esp_err_t fm_read(const char *web_path, uint8_t **out, size_t *out_len) {
    char path[256];
    if (fm_resolve(web_path, path, sizeof(path)) != ESP_OK) return ESP_ERR_INVALID_ARG;
    FILE *f = fopen(path, "rb");
    if (!f) return ESP_ERR_NOT_FOUND;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0 || size > 1048576) { fclose(f); return ESP_ERR_INVALID_SIZE; }
    uint8_t *buf = malloc(size ? size : 1);
    if (!buf) { fclose(f); return ESP_ERR_NO_MEM; }
    if (size && fread(buf, 1, size, f) != (size_t)size) { free(buf); fclose(f); return ESP_FAIL; }
    fclose(f);
    *out = buf;
    *out_len = (size_t)size;
    return ESP_OK;
}

esp_err_t fm_write(const char *web_path, const uint8_t *data, size_t len) {
    char path[256];
    if (fm_resolve(web_path, path, sizeof(path)) != ESP_OK) return ESP_ERR_INVALID_ARG;
    /* Backup existing file as .bak */
    FILE *test = fopen(path, "rb");
    if (test) {
        fclose(test);
        char bak[264];
        strncpy(bak, path, sizeof(bak) - 5);
        bak[sizeof(bak) - 5] = '\0';
        strcat(bak, ".bak");
        remove(bak);
        rename(path, bak);
    }
    FILE *f = fopen(path, "wb");
    if (!f) return ESP_FAIL;
    if (len && fwrite(data, 1, len, f) != len) { fclose(f); return ESP_FAIL; }
    fclose(f);
    return ESP_OK;
}

esp_err_t fm_mkdir(const char *web_path) {
    char path[256];
    if (fm_resolve(web_path, path, sizeof(path)) != ESP_OK) return ESP_ERR_INVALID_ARG;
    if (mkdir(path, 0775) == 0) return ESP_OK;
    if (errno == EEXIST) return ESP_OK;
    /* SPIFFS (ESP-IDF 5.3 VFS) has a flat namespace: directories are
     * virtual prefixes, so ENOTSUP means "virtual dir" — fine. */
    if (errno == ENOTSUP) return ESP_OK;
    return ESP_FAIL;
}

esp_err_t fm_rename(const char *from_web, const char *to_web) {
    char from[256], to[256];
    if (fm_resolve(from_web, from, sizeof(from)) != ESP_OK) return ESP_ERR_INVALID_ARG;
    if (fm_resolve(to_web, to, sizeof(to)) != ESP_OK) return ESP_ERR_INVALID_ARG;
    if (rename(from, to) != 0) return ESP_FAIL;
    return ESP_OK;
}

static esp_err_t delete_recursive(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return ESP_ERR_NOT_FOUND;
    if (!S_ISDIR(st.st_mode)) return remove(path) == 0 ? ESP_OK : ESP_FAIL;
    DIR *d = opendir(path);
    if (!d) return ESP_FAIL;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char child[320];
        strncpy(child, path, sizeof(child) - 1);
        child[sizeof(child) - 1] = '\0';
        strncat(child, "/", sizeof(child) - strlen(child) - 1);
        strncat(child, ent->d_name, sizeof(child) - strlen(child) - 1);
        delete_recursive(child);
    }
    closedir(d);
    return ESP_OK; /* directories are virtual prefixes in SPIFFS */
}

esp_err_t fm_delete(const char *web_path) {
    char path[256];
    if (fm_resolve(web_path, path, sizeof(path)) != ESP_OK) return ESP_ERR_INVALID_ARG;
    if (strcmp(path, s_base) == 0) return ESP_ERR_INVALID_ARG; /* never wipe root */
    return delete_recursive(path);
}

bool fm_exists(const char *web_path) {
    char path[256];
    if (fm_resolve(web_path, path, sizeof(path)) != ESP_OK) return false;
    struct stat st;
    return stat(path, &st) == 0;
}

const char *fm_content_type(const char *web_path) {
    const char *dot = strrchr(web_path, '.');
    if (!dot) return "application/octet-stream";
    if (strcmp(dot, ".html") == 0 || strcmp(dot, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcmp(dot, ".css") == 0) return "text/css; charset=utf-8";
    if (strcmp(dot, ".js") == 0) return "application/javascript; charset=utf-8";
    if (strcmp(dot, ".json") == 0) return "application/json";
    if (strcmp(dot, ".txt") == 0 || strcmp(dot, ".md") == 0) return "text/plain; charset=utf-8";
    if (strcmp(dot, ".png") == 0) return "image/png";
    if (strcmp(dot, ".jpg") == 0 || strcmp(dot, ".jpeg") == 0) return "image/jpeg";
    if (strcmp(dot, ".gif") == 0) return "image/gif";
    if (strcmp(dot, ".svg") == 0) return "image/svg+xml";
    if (strcmp(dot, ".wav") == 0) return "audio/wav";
    if (strcmp(dot, ".mp3") == 0) return "audio/mpeg";
    if (strcmp(dot, ".mp4") == 0) return "video/mp4";
    if (strcmp(dot, ".pdf") == 0) return "application/pdf";
    return "application/octet-stream";
}
