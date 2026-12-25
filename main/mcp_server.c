#include "mcp_server.h"
#include <string.h>
#include <stdio.h>
#include <time.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_psram.h"
#include "esp_sntp.h"
#include "cJSON.h"
#include "wifi_manager.h"
#include "ble_manager.h"
#include "file_manager.h"
#include "config_store.h"

static const char *TAG = "mcp_server";

typedef struct {
    const char *name;
    const char *description;
    const char *param_name;   /* single optional string param, or NULL */
    const char *param_desc;
} mcp_tool_def_t;

static const mcp_tool_def_t TOOLS[] = {
    {"get_device_status", "Estat del dispositiu: IP, WiFi, heap, PSRAM, uptime.", NULL, NULL},
    {"get_ble_status", "Estat Bluetooth LE: activat, estat, adreça, connexió.", NULL, NULL},
    {"ble_scan", "Escaneja dispositius Bluetooth LE durant uns segons.", NULL, NULL},
    {"get_time", "Hora actual (SNTP) i estat de sincronització.", NULL, NULL},
    {"set_ble_enabled", "Activa o desactiva el Bluetooth LE.", "enabled", "true o false"},
    {"file_list", "Llista els fitxers d'una carpeta del dispositiu (webdata).", "path", "Carpeta, ex: / o /plugins"},
    {"file_read", "Llegeix el contingut d'un fitxer de text del dispositiu.", "path", "Fitxer, ex: /plugins/index.html"},
    {"file_write", "Crea o sobrescriu un fitxer de text del dispositiu.", "path", "Fitxer"},
    {"file_delete", "Esborra un fitxer o carpeta del dispositiu.", "path", "Fitxer o carpeta"},
};

static char *exec_mcp_tool(const char *name, cJSON *args) {
    if (strcmp(name, "get_device_status") == 0) {
        char ip[16];
        wifi_manager_get_ip(ip, sizeof(ip));
        char *out = malloc(512);
        snprintf(out, 512, "{\"ip\":\"%s\",\"wifi_mode\":%d,\"wifi_connected\":%s,\"wifi_rssi\":%d,"
                           "\"free_heap\":%u,\"psram_bytes\":%u,\"uptime_s\":%lld}",
                 ip, (int)wifi_manager_get_mode(), wifi_manager_is_connected() ? "true" : "false",
                 wifi_manager_get_rssi(), (unsigned)esp_get_free_heap_size(),
                 (unsigned)esp_psram_get_size(), (long long)(esp_timer_get_time() / 1000000LL));
        return out;
    }
    if (strcmp(name, "get_ble_status") == 0) {
        char *out = malloc(1024);
        ble_manager_status_json(out, 1024);
        return out;
    }
    if (strcmp(name, "ble_scan") == 0) {
        ble_manager_start_scan(5000);
        char *out = malloc(64);
        snprintf(out, 64, "{\"scanning\":true,\"duration_ms\":5000}");
        return out;
    }
    if (strcmp(name, "get_time") == 0) {
        time_t t = time(NULL);
        char *out = malloc(256);
        snprintf(out, 256, "{\"epoch\":%lld,\"sntp_status\":%d}", (long long)t, (int)esp_sntp_get_sync_status());
        return out;
    }
    if (strcmp(name, "set_ble_enabled") == 0) {
        cJSON *v = args ? cJSON_GetObjectItem(args, "enabled") : NULL;
        bool on = cJSON_IsBool(v) ? cJSON_IsTrue(v) : false;
        elbola_config_t cfg;
        config_store_get(&cfg);
        cfg.ble_enabled = on;
        config_store_set(&cfg);
        ble_manager_set_enabled(on);
        char *out = malloc(64);
        snprintf(out, 64, "{\"ble_enabled\":%s}", on ? "true" : "false");
        return out;
    }
    if (strcmp(name, "file_list") == 0) {
        char path[128] = "/";
        cJSON *p = args ? cJSON_GetObjectItem(args, "path") : NULL;
        if (cJSON_IsString(p) && p->valuestring) strncpy(path, p->valuestring, sizeof(path) - 1);
        fm_entry_t entries[FM_MAX_ENTRIES];
        int count = 0;
        if (fm_list(path, entries, &count) != ESP_OK) {
            char *out = malloc(256);
            snprintf(out, 256, "{\"error\":\"carpeta no trobada: %s\"}", path);
            return out;
        }
        cJSON *root = cJSON_CreateArray();
        for (int i = 0; i < count; i++) {
            cJSON *e = cJSON_CreateObject();
            cJSON_AddStringToObject(e, "name", entries[i].name);
            cJSON_AddBoolToObject(e, "is_dir", entries[i].is_dir);
            cJSON_AddNumberToObject(e, "size", (double)entries[i].size);
            cJSON_AddItemToArray(root, e);
        }
        return cJSON_PrintUnformatted(root);
    }
    if (strcmp(name, "file_read") == 0) {
        char path[128] = {0};
        cJSON *p = args ? cJSON_GetObjectItem(args, "path") : NULL;
        if (cJSON_IsString(p) && p->valuestring) strncpy(path, p->valuestring, sizeof(path) - 1);
        uint8_t *data = NULL;
        size_t len = 0;
        if (!path[0] || fm_read(path, &data, &len) != ESP_OK) {
            char *out = malloc(256);
            snprintf(out, 256, "{\"error\":\"fitxer no trobat: %s\"}", path);
            return out;
        }
        char *out = malloc(len + 3);
        memcpy(out, data, len);
        out[len] = '\0';
        free(data);
        return out;
    }
    if (strcmp(name, "file_write") == 0) {
        char path[128] = {0};
        cJSON *p = args ? cJSON_GetObjectItem(args, "path") : NULL;
        cJSON *c = args ? cJSON_GetObjectItem(args, "content") : NULL;
        if (cJSON_IsString(p) && p->valuestring) strncpy(path, p->valuestring, sizeof(path) - 1);
        char *out = malloc(256);
        if (!path[0] || !cJSON_IsString(c)) {
            snprintf(out, 256, "{\"error\":\"falten path o content\"}");
            return out;
        }
        esp_err_t err = fm_write(path, (const uint8_t *)c->valuestring, strlen(c->valuestring));
        snprintf(out, 256, err == ESP_OK ? "{\"ok\":true,\"path\":\"%s\"}" : "{\"error\":\"no s'ha pogut escriure\"}", path);
        return out;
    }
    if (strcmp(name, "file_delete") == 0) {
        char path[128] = {0};
        cJSON *p = args ? cJSON_GetObjectItem(args, "path") : NULL;
        if (cJSON_IsString(p) && p->valuestring) strncpy(path, p->valuestring, sizeof(path) - 1);
        char *out = malloc(256);
        esp_err_t err = path[0] ? fm_delete(path) : ESP_ERR_INVALID_ARG;
        snprintf(out, 256, err == ESP_OK ? "{\"ok\":true}" : "{\"error\":\"no s'ha pogut esborrar\"}");
        return out;
    }
    char *out = malloc(256);
    snprintf(out, 256, "{\"error\":\"eina desconeguda: %s\"}", name);
    return out;
}

static void send_result(cJSON *resp, cJSON *result) {
    cJSON_AddItemToObject(resp, "result", result);
}

static void send_error(cJSON *resp, int code, const char *message) {
    cJSON *err = cJSON_CreateObject();
    cJSON_AddNumberToObject(err, "code", code);
    cJSON_AddStringToObject(err, "message", message);
    cJSON_AddItemToObject(resp, "error", err);
}

esp_err_t mcp_handle_request(const char *body, char *out, size_t out_len) {
    cJSON *req = cJSON_Parse(body);
    if (!req) {
        snprintf(out, out_len, "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32700,\"message\":\"JSON invàlid\"}}");
        return ESP_OK;
    }
    cJSON *id = cJSON_GetObjectItem(req, "id");
    cJSON *method = cJSON_GetObjectItem(req, "method");
    cJSON *params = cJSON_GetObjectItem(req, "params");
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
    if (cJSON_IsNumber(id)) cJSON_AddNumberToObject(resp, "id", id->valuedouble);
    else if (cJSON_IsString(id)) cJSON_AddStringToObject(resp, "id", id->valuestring);
    else cJSON_AddNullToObject(resp, "id");

    if (!cJSON_IsString(method)) {
        send_error(resp, -32600, "Mètode absent");
    } else if (strcmp(method->valuestring, "initialize") == 0) {
        cJSON *result = cJSON_CreateObject();
        cJSON_AddStringToObject(result, "protocolVersion", "2024-11-05");
        cJSON *caps = cJSON_CreateObject();
        cJSON *tools = cJSON_CreateObject();
        cJSON_AddBoolToObject(tools, "listChanged", false);
        cJSON_AddItemToObject(caps, "tools", tools);
        cJSON_AddItemToObject(result, "capabilities", caps);
        cJSON *info = cJSON_CreateObject();
        cJSON_AddStringToObject(info, "name", "ElBola");
        cJSON_AddStringToObject(info, "version", "0.1.0");
        cJSON_AddItemToObject(result, "serverInfo", info);
        send_result(resp, result);
    } else if (strcmp(method->valuestring, "notifications/initialized") == 0 ||
               strcmp(method->valuestring, "notifications/cancelled") == 0) {
        /* Notifications have no response. */
        cJSON_Delete(resp);
        cJSON_Delete(req);
        out[0] = '\0';
        return ESP_OK;
    } else if (strcmp(method->valuestring, "ping") == 0) {
        send_result(resp, cJSON_CreateObject());
    } else if (strcmp(method->valuestring, "tools/list") == 0) {
        cJSON *result = cJSON_CreateObject();
        cJSON *arr = cJSON_CreateArray();
        for (size_t i = 0; i < sizeof(TOOLS) / sizeof(TOOLS[0]); i++) {
            cJSON *tool = cJSON_CreateObject();
            cJSON_AddStringToObject(tool, "name", TOOLS[i].name);
            cJSON_AddStringToObject(tool, "description", TOOLS[i].description);
            cJSON *schema = cJSON_CreateObject();
            cJSON_AddStringToObject(schema, "type", "object");
            cJSON *props = cJSON_CreateObject();
            if (TOOLS[i].param_name) {
                cJSON *p = cJSON_AddObjectToObject(props, TOOLS[i].param_name);
                cJSON_AddStringToObject(p, "type", "string");
                cJSON_AddStringToObject(p, "description", TOOLS[i].param_desc);
            }
            cJSON_AddItemToObject(schema, "properties", props);
            cJSON_AddItemToObject(tool, "inputSchema", schema);
            cJSON_AddItemToArray(arr, tool);
        }
        cJSON_AddItemToObject(result, "tools", arr);
        send_result(resp, result);
    } else if (strcmp(method->valuestring, "tools/call") == 0) {
        cJSON *name = params ? cJSON_GetObjectItem(params, "name") : NULL;
        cJSON *args = params ? cJSON_GetObjectItem(params, "arguments") : NULL;
        if (!cJSON_IsString(name)) {
            send_error(resp, -32602, "Falta el nom de l'eina");
        } else {
            char *result_text = exec_mcp_tool(name->valuestring, cJSON_IsObject(args) ? args : NULL);
            cJSON *result = cJSON_CreateObject();
            cJSON *content = cJSON_CreateArray();
            cJSON *item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "type", "text");
            cJSON_AddStringToObject(item, "text", result_text ? result_text : "");
            cJSON_AddItemToArray(content, item);
            cJSON_AddItemToObject(result, "content", content);
            cJSON_AddBoolToObject(result, "isError", false);
            free(result_text);
            send_result(resp, result);
        }
    } else {
        send_error(resp, -32601, "Mètode no trobat");
    }
    char *json = cJSON_PrintUnformatted(resp);
    cJSON_Delete(resp);
    cJSON_Delete(req);
    strncpy(out, json, out_len - 1);
    out[out_len - 1] = '\0';
    free(json);
    return ESP_OK;
}
