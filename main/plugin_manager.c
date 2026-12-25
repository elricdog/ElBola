#include "plugin_manager.h"
#include <string.h>
#include <stdio.h>
#include <dirent.h>
#include "esp_log.h"
#include "cJSON.h"
#include "file_manager.h"

static const char *TAG = "plugin_manager";

esp_err_t plugin_list_json(char *buf, size_t len) {
    cJSON *arr = cJSON_CreateArray();
    /* SPIFFS is a flat namespace: entries under /plugins look like
     * "rellotge/manifest.json". The plugin id is the first component. */
    fm_entry_t entries[FM_MAX_ENTRIES];
    int count = 0;
    char seen[16][64];
    int seen_count = 0;
    if (fm_list("/plugins", entries, &count) == ESP_OK) {
        for (int ei = 0; ei < count; ei++) {
            const char *slash = strchr(entries[ei].name, '/');
            if (!slash || slash == entries[ei].name) continue;
            char pid[64];
            size_t plen = slash - entries[ei].name;
            if (plen >= sizeof(pid)) continue;
            memcpy(pid, entries[ei].name, plen);
            pid[plen] = '\0';
            bool dup = false;
            for (int si = 0; si < seen_count; si++)
                if (strcmp(seen[si], pid) == 0) dup = true;
            if (dup) continue;
            if (seen_count < 16) { strncpy(seen[seen_count], pid, sizeof(seen[0]) - 1); seen_count++; }
            char manifest[320];
            strncpy(manifest, "/webdata/plugins/", sizeof(manifest) - 1);
            manifest[sizeof(manifest) - 1] = '\0';
            strncat(manifest, pid, sizeof(manifest) - strlen(manifest) - 1);
            strncat(manifest, "/manifest.json", sizeof(manifest) - strlen(manifest) - 1);
            FILE *f = fopen(manifest, "r");
            if (!f) continue;
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (size <= 0 || size > 8192) { fclose(f); continue; }
            char *text = malloc(size + 1);
            if (!text) { fclose(f); continue; }
            fread(text, 1, size, f);
            text[size] = '\0';
            fclose(f);
            cJSON *m = cJSON_Parse(text);
            free(text);
            if (!m) continue;
            cJSON *id = cJSON_GetObjectItem(m, "id");
            cJSON *name = cJSON_GetObjectItem(m, "name");
            cJSON *version = cJSON_GetObjectItem(m, "version");
            cJSON *entry = cJSON_GetObjectItem(m, "entry");
            if (!cJSON_IsString(id) || !cJSON_IsString(name)) { cJSON_Delete(m); continue; }
            cJSON *item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "id", id->valuestring);
            cJSON_AddStringToObject(item, "name", name->valuestring);
            cJSON_AddStringToObject(item, "version", cJSON_IsString(version) ? version->valuestring : "1.0");
            cJSON_AddStringToObject(item, "entry", cJSON_IsString(entry) ? entry->valuestring : "index.html");
            cJSON *tools = cJSON_GetObjectItem(m, "tools");
            if (cJSON_IsArray(tools)) {
                cJSON *tarr = cJSON_CreateArray();
                for (int i = 0; i < cJSON_GetArraySize(tools); i++) {
                    cJSON *t = cJSON_GetArrayItem(tools, i);
                    cJSON *tn = cJSON_GetObjectItem(t, "name");
                    cJSON *td = cJSON_GetObjectItem(t, "description");
                    if (cJSON_IsString(tn)) {
                        cJSON *ti = cJSON_CreateObject();
                        cJSON_AddStringToObject(ti, "name", tn->valuestring);
                        cJSON_AddStringToObject(ti, "description", cJSON_IsString(td) ? td->valuestring : "");
                        cJSON_AddItemToArray(tarr, ti);
                    }
                }
                cJSON_AddItemToObject(item, "tools", tarr);
            }
            cJSON_AddItemToArray(arr, item);
            cJSON_Delete(m);
        }
    }
    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    strncpy(buf, json, len - 1);
    buf[len - 1] = '\0';
    free(json);
    return ESP_OK;
}

esp_err_t plugin_serve(const char *web_path, uint8_t **out, size_t *out_len, const char **content_type) {
    /* web_path must be /plugins/<id>/<file...> */
    if (strncmp(web_path, "/plugins/", 9) != 0) return ESP_ERR_INVALID_ARG;
    const char *rest = web_path + 9;
    const char *slash = strchr(rest, '/');
    if (!slash || slash == rest || !slash[1]) return ESP_ERR_INVALID_ARG;
    return fm_read(web_path, out, out_len) == ESP_OK
        ? (*content_type = fm_content_type(web_path), ESP_OK)
        : ESP_ERR_NOT_FOUND;
}
