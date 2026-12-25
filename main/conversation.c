#include "conversation.h"
#include <string.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_psram.h"
#include "cJSON.h"
#include "config_store.h"
#include "llm_client.h"
#include "session_store.h"
#include "wifi_manager.h"
#include "ble_manager.h"
#include "file_manager.h"
#include "plugin_manager.h"
#include "display_manager.h"

static const char *TAG = "conversation";

static const char *SYSTEM_PROMPT =
    "Ets l'ElBola, un assistent de veu i de xat que viu dins un dispositiu ESP32-S3. "
    "Respon SEMPRE en català, de forma clara i concisa. Si et demanen una acció sobre "
    "el dispositiu (estat, Bluetooth, escaneig), usa les eines disponibles. "
    "No inventis dades del dispositiu: consulta-les amb les eines.";

static cJSON *build_tools(void) {
    cJSON *tools = cJSON_CreateArray();
    cJSON *t = cJSON_CreateObject();
    cJSON_AddStringToObject(t, "type", "function");
    cJSON *fn = cJSON_AddObjectToObject(t, "function");
    cJSON_AddStringToObject(fn, "name", "get_device_status");
    cJSON_AddStringToObject(fn, "description", "Obté l'estat del dispositiu: IP, WiFi, heap, PSRAM, uptime.");
    cJSON *params = cJSON_AddObjectToObject(fn, "parameters");
    cJSON_AddStringToObject(params, "type", "object");
    cJSON_AddItemToArray(tools, t);

    t = cJSON_CreateObject();
    cJSON_AddStringToObject(t, "type", "function");
    fn = cJSON_AddObjectToObject(t, "function");
    cJSON_AddStringToObject(fn, "name", "get_ble_status");
    cJSON_AddStringToObject(fn, "description", "Obté l'estat Bluetooth LE: activat, estat, adreça, connexió.");
    params = cJSON_AddObjectToObject(fn, "parameters");
    cJSON_AddStringToObject(params, "type", "object");
    cJSON_AddItemToArray(tools, t);

    t = cJSON_CreateObject();
    cJSON_AddStringToObject(t, "type", "function");
    fn = cJSON_AddObjectToObject(t, "function");
    cJSON_AddStringToObject(fn, "name", "ble_scan");
    cJSON_AddStringToObject(fn, "description", "Escaneja dispositius Bluetooth LE durant uns segons i retorna la llista.");
    params = cJSON_AddObjectToObject(fn, "parameters");
    cJSON_AddStringToObject(params, "type", "object");
    cJSON_AddItemToArray(tools, t);

    {
        t = cJSON_CreateObject();
        cJSON_AddStringToObject(t, "type", "function");
        fn = cJSON_AddObjectToObject(t, "function");
        cJSON_AddStringToObject(fn, "name", "list_plugins");
        cJSON_AddStringToObject(fn, "description", "Llista els plugins instal·lats al dispositiu i les seves eines.");
        params = cJSON_AddObjectToObject(fn, "parameters");
        cJSON_AddStringToObject(params, "type", "object");
        cJSON_AddItemToArray(tools, t);
    }
    struct {
        const char *name;
        const char *desc;
        const char *prop;
        const char *prop_desc;
    } file_tools[] = {
        {"file_list", "Llista els fitxers d'una carpeta del dispositiu (webdata).", "path", "Carpeta, ex: / o /plugins"},
        {"file_read", "Llegeix el contingut d'un fitxer de text del dispositiu.", "path", "Fitxer, ex: /plugins/index.html"},
        {"file_write", "Crea o sobrescriu un fitxer de text del dispositiu (guarda .bak si existia).", "path", "Fitxer, ex: /plugins/index.html"},
        {"file_delete", "Esborra un fitxer o carpeta del dispositiu.", "path", "Fitxer o carpeta"},
    };
    for (size_t i = 0; i < sizeof(file_tools) / sizeof(file_tools[0]); i++) {
        t = cJSON_CreateObject();
        cJSON_AddStringToObject(t, "type", "function");
        fn = cJSON_AddObjectToObject(t, "function");
        cJSON_AddStringToObject(fn, "name", file_tools[i].name);
        cJSON_AddStringToObject(fn, "description", file_tools[i].desc);
        params = cJSON_AddObjectToObject(fn, "parameters");
        cJSON_AddStringToObject(params, "type", "object");
        cJSON *props = cJSON_AddObjectToObject(params, "properties");
        cJSON *p = cJSON_AddObjectToObject(props, file_tools[i].prop);
        cJSON_AddStringToObject(p, "type", "string");
        cJSON_AddStringToObject(p, "description", file_tools[i].prop_desc);
        if (strcmp(file_tools[i].name, "file_write") == 0) {
            cJSON *cp = cJSON_AddObjectToObject(props, "content");
            cJSON_AddStringToObject(cp, "type", "string");
            cJSON_AddStringToObject(cp, "description", "Contingut complet del fitxer");
        }
        cJSON *req_arr = cJSON_CreateArray();
        cJSON_AddItemToArray(req_arr, cJSON_CreateString(file_tools[i].prop));
        if (strcmp(file_tools[i].name, "file_write") == 0)
            cJSON_AddItemToArray(req_arr, cJSON_CreateString("content"));
        cJSON_AddItemToObject(params, "required", req_arr);
        cJSON_AddItemToArray(tools, t);
    }
    return tools;
}

static char *exec_tool(const char *name, const char *arguments) {
    if (strcmp(name, "get_device_status") == 0) {
        char ip[16];
        wifi_manager_get_ip(ip, sizeof(ip));
        char *out = malloc(512);
        snprintf(out, 512, "{\"ip\":\"%s\",\"wifi_mode\":%d,\"wifi_connected\":%s,\"wifi_rssi\":%d,"
                           "\"free_heap\":%u,\"psram_bytes\":%u}",
                 ip, (int)wifi_manager_get_mode(), wifi_manager_is_connected() ? "true" : "false",
                 wifi_manager_get_rssi(), (unsigned)esp_get_free_heap_size(),
                 (unsigned)esp_psram_get_size());
        return out;
    }
    if (strcmp(name, "get_ble_status") == 0) {
        char *out = malloc(1024);
        ble_manager_status_json(out, 1024);
        return out;
    }
    if (strcmp(name, "ble_scan") == 0) {
        ble_manager_start_scan(5000);
        /* Return immediately; results are visible via get_ble_status/devices. */
        char *out = malloc(128);
        snprintf(out, 128, "{\"scanning\":true,\"duration_ms\":5000}");
        return out;
    }
    if (strcmp(name, "list_plugins") == 0) {
        char *buf = malloc(4096);
        if (!buf) return NULL;
        plugin_list_json(buf, 4096);
        return buf;
    }
    if (strcmp(name, "file_list") == 0) {
        char path[128] = "/";
        cJSON *args = cJSON_Parse(arguments);
        if (args) {
            cJSON *p = cJSON_GetObjectItem(args, "path");
            if (cJSON_IsString(p) && p->valuestring) strncpy(path, p->valuestring, sizeof(path) - 1);
            cJSON_Delete(args);
        }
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
        char *json = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        return json;
    }
    if (strcmp(name, "file_read") == 0) {
        char path[128] = {0};
        cJSON *args = cJSON_Parse(arguments);
        if (args) {
            cJSON *p = cJSON_GetObjectItem(args, "path");
            if (cJSON_IsString(p) && p->valuestring) strncpy(path, p->valuestring, sizeof(path) - 1);
            cJSON_Delete(args);
        }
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
        char *content = NULL;
        cJSON *args = cJSON_Parse(arguments);
        if (args) {
            cJSON *p = cJSON_GetObjectItem(args, "path");
            if (cJSON_IsString(p) && p->valuestring) strncpy(path, p->valuestring, sizeof(path) - 1);
            cJSON *c = cJSON_GetObjectItem(args, "content");
            if (cJSON_IsString(c) && c->valuestring) content = strdup(c->valuestring);
            cJSON_Delete(args);
        }
        char *out = malloc(128);
        if (!path[0] || !content) {
            snprintf(out, 128, "{\"error\":\"falten path o content\"}");
            free(content);
            return out;
        }
        esp_err_t err = fm_write(path, (const uint8_t *)content, strlen(content));
        free(content);
        snprintf(out, 128, err == ESP_OK ? "{\"ok\":true,\"path\":\"%s\"}" : "{\"error\":\"no s'ha pogut escriure\"}", path);
        return out;
    }
    if (strcmp(name, "file_delete") == 0) {
        char path[128] = {0};
        cJSON *args = cJSON_Parse(arguments);
        if (args) {
            cJSON *p = cJSON_GetObjectItem(args, "path");
            if (cJSON_IsString(p) && p->valuestring) strncpy(path, p->valuestring, sizeof(path) - 1);
            cJSON_Delete(args);
        }
        char *out = malloc(128);
        esp_err_t err = path[0] ? fm_delete(path) : ESP_ERR_INVALID_ARG;
        snprintf(out, 128, err == ESP_OK ? "{\"ok\":true}" : "{\"error\":\"no s'ha pogut esborrar\"}");
        return out;
    }
    char *out = malloc(64);
    snprintf(out, 64, "{\"error\":\"eina desconeguda: %s\"}", name);
    return out;
}

typedef struct {
    cJSON *messages; /* array owned by caller */
} round_ctx_t;

static esp_err_t run_round(cJSON *messages, const conversation_cb_t *cb, void *ctx,
                           char *content_out, size_t content_out_len,
                           llm_tool_call_t *tool_calls, int *tool_call_count) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "model", cfg.llm_model);
    cJSON_AddItemToObject(body, "messages", cJSON_Duplicate(messages, true));
    cJSON_AddBoolToObject(body, "stream", true);
    cJSON_AddStringToObject(body, "reasoning_effort", "low");
    cJSON_AddNumberToObject(body, "temperature", 0.7);
    cJSON_AddItemToObject(body, "tools", build_tools());
    cJSON_AddStringToObject(body, "tool_choice", "auto");
    char *json = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    ESP_LOGI(TAG, "run_round: cos de %d bytes", json ? (int)strlen(json) : -1);
    llm_stream_cb_t s_cb = { .on_token = cb ? cb->on_token : NULL,
                             .on_done = NULL,
                             .on_error = cb ? cb->on_error : NULL };
    esp_err_t err = llm_chat_stream(json, &s_cb, ctx, content_out, content_out_len,
                                    tool_calls, tool_call_count);
    free(json);
    return err;
}

esp_err_t conversation_send(const char *session_id, const char *message, const char *source,
                            const conversation_cb_t *cb, void *ctx, char *out_session_id, size_t out_len) {
    if (!message || !*message) return ESP_ERR_INVALID_ARG;
    char my_id[24] = {0};
    bool exists = false;
    if (session_id && *session_id) {
        chat_session_t *probe = NULL;
        if (session_store_get_alloc(session_id, &probe) == ESP_OK) {
            exists = true;
            free(probe);
        }
    }
    if (!exists) {
        if (session_store_create_id(my_id, sizeof(my_id)) != ESP_OK) return ESP_FAIL;
    } else {
        strncpy(my_id, session_id, sizeof(my_id) - 1);
    }
    if (out_session_id && out_len) strncpy(out_session_id, my_id, out_len - 1);
    display_manager_set_face(FACE_THINKING);
    ESP_LOGI(TAG, "Append usuari a %s", my_id);
    session_store_append(my_id, "user", message, source ? source : "web");

    /* Re-read to include the new user message. */
    chat_session_t *session = NULL;
    if (session_store_get_alloc(my_id, &session) != ESP_OK) { ESP_LOGE(TAG, "get_alloc fallit"); return ESP_FAIL; }
    ESP_LOGI(TAG, "Sessio carregada: %d missatges", session->message_count);
    cJSON *messages = cJSON_CreateArray();
    cJSON *sys = cJSON_CreateObject();
    cJSON_AddStringToObject(sys, "role", "system");
    cJSON_AddStringToObject(sys, "content", SYSTEM_PROMPT);
    cJSON_AddItemToArray(messages, sys);
    int start = session->message_count > 20 ? session->message_count - 20 : 0;
    for (int i = start; i < session->message_count; i++) {
        cJSON *m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "role", session->messages[i].role);
        cJSON_AddStringToObject(m, "content", session->messages[i].content);
        cJSON_AddItemToArray(messages, m);
    }

    char *content = malloc(4096);
    llm_tool_call_t *tool_calls = malloc(sizeof(llm_tool_call_t) * LLM_MAX_TOOL_CALLS);
    if (!content || !tool_calls) { free(content); free(tool_calls); free(session); cJSON_Delete(messages); return ESP_ERR_NO_MEM; }
    int tool_call_count = 0;
    esp_err_t err = ESP_OK;
    for (int round = 0; round < 3; round++) {
        content[0] = '\0';
        tool_call_count = 0;
        memset(tool_calls, 0, sizeof(llm_tool_call_t) * LLM_MAX_TOOL_CALLS);
        err = run_round(messages, cb, ctx, content, 4096, tool_calls, &tool_call_count);
        if (err != ESP_OK) break;
        if (tool_call_count == 0) {
            if (*content) session_store_append(my_id, "assistant", content, "web");
            break;
        }
        /* Record the assistant tool-call turn and execute each tool. */
        cJSON *assistant = cJSON_CreateObject();
        cJSON_AddStringToObject(assistant, "role", "assistant");
        cJSON_AddNullToObject(assistant, "content");
        cJSON *tcs = cJSON_CreateArray();
        for (int i = 0; i < tool_call_count; i++) {
            cJSON *tc = cJSON_CreateObject();
            cJSON_AddStringToObject(tc, "id", tool_calls[i].id);
            cJSON_AddStringToObject(tc, "type", "function");
            cJSON *fn = cJSON_CreateObject();
            cJSON_AddStringToObject(fn, "name", tool_calls[i].name);
            cJSON_AddStringToObject(fn, "arguments", tool_calls[i].arguments);
            cJSON_AddItemToObject(tc, "function", fn);
            cJSON_AddItemToArray(tcs, tc);
        }
        cJSON_AddItemToObject(assistant, "tool_calls", tcs);
        cJSON_AddItemToArray(messages, assistant);
        for (int i = 0; i < tool_call_count; i++) {
            char *result = exec_tool(tool_calls[i].name, tool_calls[i].arguments);
            ESP_LOGI(TAG, "Tool %s -> %s", tool_calls[i].name, result ? result : "(null)");
            cJSON *tm = cJSON_CreateObject();
            cJSON_AddStringToObject(tm, "role", "tool");
            cJSON_AddStringToObject(tm, "tool_call_id", tool_calls[i].id);
            cJSON_AddStringToObject(tm, "content", result ? result : "{\"error\":\"sense resultat\"}");
            cJSON_AddItemToArray(messages, tm);
            free(result);
        }
        if (round == 2 && *content) session_store_append(my_id, "assistant", content, "web");
    }
    cJSON_Delete(messages);
    if (content && *content) display_manager_set_text(content);
    free(content);
    free(tool_calls);
    free(session);
    display_manager_set_face(FACE_IDLE);
    if (cb && cb->on_done) cb->on_done(ctx);
    return err;
}
