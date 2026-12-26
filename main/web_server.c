#include "web_server.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <time.h>
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_sntp.h"
#include "esp_chip_info.h"
#include "esp_mac.h"
#include "esp_psram.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "config_store.h"
#include "wifi_manager.h"
#include "session_store.h"
#include "conversation.h"
#include "llm_client.h"
#include "file_manager.h"
#include "mcp_server.h"
#include "plugin_manager.h"
#include "ota_manager.h"
#include "sd_manager.h"
#include "esp_spiffs.h"
#include "esp_vfs_fat.h"
#include "audio_manager.h"
#include "display_manager.h"
#include "log_ring.h"
#include "sd_manager.h"
#include "voice_turn.h"
#include "touch_manager.h"

static const char *TAG = "web_server";

extern const uint8_t _binary_index_html_start[] asm("_binary_index_html_start");
extern const uint8_t _binary_index_html_end[] asm("_binary_index_html_end");
extern const uint8_t _binary_app_js_start[] asm("_binary_app_js_start");
extern const uint8_t _binary_app_js_end[] asm("_binary_app_js_end");
extern const uint8_t _binary_style_css_start[] asm("_binary_style_css_start");
extern const uint8_t _binary_style_css_end[] asm("_binary_style_css_end");

static httpd_handle_t s_server = NULL;

static esp_err_t send_embedded(httpd_req_t *req, const uint8_t *start, const uint8_t *end, const char *ctype) {
    /* esp_embed_files appends a NUL terminator after the file content;
     * strip it or JS parsing fails with "Invalid or unexpected token". */
    size_t len = (size_t)(end - start);
    if (len > 0 && start[len - 1] == '\0') len--;
    httpd_resp_set_type(req, ctype);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)start, len);
}

static esp_err_t send_json(httpd_req_t *req, const char *json) {
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t handle_root(httpd_req_t *req) {
    return send_embedded(req, _binary_index_html_start, _binary_index_html_end, "text/html; charset=utf-8");
}
static esp_err_t handle_app_js(httpd_req_t *req) {
    return send_embedded(req, _binary_app_js_start, _binary_app_js_end, "application/javascript; charset=utf-8");
}
static esp_err_t handle_style_css(httpd_req_t *req) {
    return send_embedded(req, _binary_style_css_start, _binary_style_css_end, "text/css; charset=utf-8");
}

static esp_err_t handle_device_info(httpd_req_t *req) {
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char ip[16];
    wifi_manager_get_ip(ip, sizeof(ip));
    char ssid[64] = "";
    wifi_manager_get_sta_ssid(ssid, sizeof(ssid));

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "chip", "esp32s3");
    cJSON_AddNumberToObject(root, "cores", chip.cores);
    char rev[8];
    snprintf(rev, sizeof(rev), "%d.%d", chip.revision / 100, chip.revision % 100);
    cJSON_AddStringToObject(root, "revision", rev);
    char macstr[18];
    snprintf(macstr, sizeof(macstr), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    cJSON_AddStringToObject(root, "mac", macstr);
    char fw[32];
    snprintf(fw, sizeof(fw), "elbola %s", ota_current_version());
    cJSON_AddStringToObject(root, "firmware", fw);
    cJSON_AddNumberToObject(root, "uptime_s", (double)(esp_timer_get_time() / 1000000LL));
    cJSON_AddNumberToObject(root, "wifi_mode", wifi_manager_get_mode());
    cJSON_AddBoolToObject(root, "wifi_connected", wifi_manager_is_connected());
    cJSON_AddStringToObject(root, "wifi_ip", ip);
    cJSON_AddStringToObject(root, "wifi_ssid", ssid);
    cJSON_AddNumberToObject(root, "wifi_rssi", wifi_manager_get_rssi());

    /* RAM: internal DRAM (used/total) and PSRAM (used/total). */
    size_t ram_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
    size_t ram_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t psram_total = esp_psram_get_size();
    size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    cJSON_AddNumberToObject(root, "ram_total", (double)ram_total);
    cJSON_AddNumberToObject(root, "ram_free", (double)ram_free);
    cJSON_AddNumberToObject(root, "psram_bytes", (double)psram_total);
    cJSON_AddNumberToObject(root, "psram_free", (double)psram_free);
    cJSON_AddNumberToObject(root, "free_heap", (double)esp_get_free_heap_size());
    char uif[16] = "", uib[16] = "";
    config_store_get_str("ui_face", uif, sizeof(uif));
    config_store_get_str("ui_bg", uib, sizeof(uib));
    cJSON_AddStringToObject(root, "ui_face", uif);
    cJSON_AddStringToObject(root, "ui_bg", uib);
    cJSON_AddNumberToObject(root, "min_free_heap", (double)esp_get_minimum_free_heap_size());

    /* Sessions stored on the device. */
    char *slist = malloc(8192);
    if (slist && session_store_list_json(slist, 8192) == ESP_OK) {
        cJSON *arr = cJSON_Parse(slist);
        if (cJSON_IsArray(arr)) cJSON_AddNumberToObject(root, "sessions", cJSON_GetArraySize(arr));
        cJSON_Delete(arr);
    }
    free(slist);

    /* Disk: SD card when mounted, otherwise the webdata SPIFFS partition. */
    size_t disk_total = 0, disk_free = 0;
    const char *disk_name = "webdata";
    if (sd_manager_is_mounted()) {
        uint64_t total = 0, free_b = 0;
        if (esp_vfs_fat_info(SD_MOUNT_POINT, &total, &free_b) == ESP_OK) {
            disk_total = (size_t)total;
            disk_free = (size_t)free_b;
            disk_name = "sd";
        }
    }
    if (disk_total == 0) {
        size_t total = 0, used = 0;
        if (esp_spiffs_info("webdata", &total, &used) == ESP_OK) {
            disk_total = total;
            disk_free = total - used;
        }
    }
    cJSON_AddStringToObject(root, "disk_name", disk_name);
    cJSON_AddNumberToObject(root, "disk_total", (double)disk_total);
    cJSON_AddNumberToObject(root, "disk_free", (double)disk_free);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    esp_err_t err = json ? send_json(req, json) : httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    free(json);
    return err;
}

/* JSON-escaped string value (malloc'd; caller frees). */
static char *json_str(const char *s) {
    cJSON *o = cJSON_CreateString(s ? s : "");
    char *out = o ? cJSON_PrintUnformatted(o) : NULL;
    if (o) cJSON_Delete(o);
    return out;
}

static esp_err_t handle_config_get(httpd_req_t *req) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    char *name = json_str(cfg.bot_name);
    char *ctx = json_str(cfg.system_context);
    char buf[1664];
    snprintf(buf, sizeof(buf),
        "{\"wifi_ssid\":\"%s\",\"endpoint_url\":\"%s\",\"llm_model\":\"%s\","
        "\"stt_model\":\"%s\",\"stt_language\":\"%s\",\"tts_voice\":\"%s\","
        "\"tts_num_step\":%d,\"boot_greeting\":%s,\"debug_my_voice\":%s,"
        "\"bot_name\":%s,\"system_context\":%s,\"tz\":\"%s\","
        "\"api_key_set\":%s}",
        cfg.wifi_ssid, cfg.endpoint_url, cfg.llm_model, cfg.stt_model, cfg.stt_language,
        cfg.tts_voice, cfg.tts_num_step > 0 ? cfg.tts_num_step : 8,
        cfg.boot_greeting ? "true" : "false",
        cfg.debug_my_voice ? "true" : "false",
        name ? name : "\"\"", ctx ? ctx : "\"\"", cfg.tz,
        cfg.api_key[0] ? "true" : "false");
    free(name);
    free(ctx);
    return send_json(req, buf);
}

static esp_err_t handle_config_post(httpd_req_t *req) {
    char body[2048];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "JSON invalid");
    elbola_config_t cfg;
    config_store_get(&cfg);
    cJSON *item;
    #define GET_STR(field, key) do { item = cJSON_GetObjectItem(root, key); if (cJSON_IsString(item) && item->valuestring) strncpy(cfg.field, item->valuestring, sizeof(cfg.field) - 1); } while (0)
    #define GET_BOOL(field, key) do { item = cJSON_GetObjectItem(root, key); if (cJSON_IsBool(item)) cfg.field = cJSON_IsTrue(item); } while (0)
    bool wifi_changed = cJSON_IsString(cJSON_GetObjectItem(root, "wifi_ssid"));
    GET_STR(wifi_ssid, "wifi_ssid");
    GET_STR(wifi_pass, "wifi_pass");
    GET_STR(endpoint_url, "endpoint_url");
    GET_STR(api_key, "api_key");
    GET_STR(llm_model, "llm_model");
    GET_STR(stt_model, "stt_model");
    GET_STR(stt_language, "stt_language");
    GET_STR(tts_voice, "tts_voice");
    item = cJSON_GetObjectItem(root, "tts_num_step");
    if (cJSON_IsNumber(item) && item->valueint > 0) cfg.tts_num_step = item->valueint;
    item = cJSON_GetObjectItem(root, "boot_greeting");
    if (cJSON_IsBool(item)) cfg.boot_greeting = cJSON_IsTrue(item);
    GET_BOOL(debug_my_voice, "debug_my_voice");
    GET_STR(bot_name, "bot_name");
    GET_STR(system_context, "system_context");
    GET_STR(tz, "tz");
    #undef GET_STR
    cJSON_Delete(root);
    esp_err_t err = config_store_set(&cfg);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut guardar");
    wifi_manager_apply_tz(); /* TZ change takes effect immediately */
    if (wifi_changed && cfg.wifi_ssid[0]) wifi_manager_connect_sta(cfg.wifi_ssid, cfg.wifi_pass);
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_wifi_scan(httpd_req_t *req) {
    char *buf = malloc(8192);
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    esp_err_t err = wifi_manager_scan_json(buf, 8192);
    esp_err_t send_err = send_json(req, buf);
    free(buf);
    return err == ESP_OK ? send_err : send_err;
}

static esp_err_t handle_wifi_networks_get(httpd_req_t *req) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    char buf[1024];
    size_t pos = snprintf(buf, sizeof(buf), "[");
    for (int i = 0; i < cfg.wifi_network_count && pos + 80 < sizeof(buf); i++) {
        pos += snprintf(buf + pos, sizeof(buf) - pos, "%s{\"ssid\":\"%s\"}",
                        i ? "," : "", cfg.wifi_networks[i].ssid);
    }
    snprintf(buf + pos, sizeof(buf) - pos, "]");
    return send_json(req, buf);
}

static esp_err_t handle_wifi_networks_post(httpd_req_t *req) {
    char body[512];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    cJSON *ssid = root ? cJSON_GetObjectItem(root, "ssid") : NULL;
    cJSON *pass = root ? cJSON_GetObjectItem(root, "pass") : NULL;
    if (!cJSON_IsString(ssid) || !ssid->valuestring || !*ssid->valuestring) {
        if (root) cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta ssid");
    }
    char ssid_copy[64];
    char pass_copy[64] = "";
    strncpy(ssid_copy, ssid->valuestring, sizeof(ssid_copy) - 1);
    if (cJSON_IsString(pass) && pass->valuestring)
        strncpy(pass_copy, pass->valuestring, sizeof(pass_copy) - 1);
    cJSON_Delete(root);
    esp_err_t err = config_store_add_wifi(ssid_copy, pass_copy);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut guardar la xarxa");
    /* Join immediately (works from hotspot too: switches to STA). */
    wifi_manager_connect_auto();
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_wifi_networks_delete(httpd_req_t *req) {
    char body[256];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    cJSON *ssid = root ? cJSON_GetObjectItem(root, "ssid") : NULL;
    if (!cJSON_IsString(ssid) || !ssid->valuestring) {
        if (root) cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta ssid");
    }
    char ssid_copy[64];
    strncpy(ssid_copy, ssid->valuestring, sizeof(ssid_copy) - 1);
    cJSON_Delete(root);
    esp_err_t err = config_store_remove_wifi(ssid_copy);
    if (err == ESP_ERR_NOT_FOUND) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Xarxa no trobada");
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut esborrar");
    elbola_config_t cfg;
    config_store_get(&cfg);
    if (cfg.wifi_network_count > 0) wifi_manager_connect_auto();
    else wifi_manager_start_ap();
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_health(httpd_req_t *req) {
    return send_json(req, "{\"ok\":true,\"service\":\"elbola-web\"}");
}

static esp_err_t handle_sessions_list(httpd_req_t *req) {
    char *buf = malloc(8192);
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    session_store_list_json(buf, 8192);
    esp_err_t err = send_json(req, buf);
    free(buf);
    return err;
}

static esp_err_t handle_sessions_create(httpd_req_t *req) {
    char drain[64];
    int remaining = req->content_len;
    while (remaining > 0) {
        int r = httpd_req_recv(req, drain, remaining < (int)sizeof(drain) ? remaining : (int)sizeof(drain));
        if (r <= 0) break;
        remaining -= r;
    }
    char id[24] = {0};
    if (session_store_create_id(id, sizeof(id)) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut crear");
    char buf[128];
    snprintf(buf, sizeof(buf), "{\"id\":\"%s\"}", id);
    return send_json(req, buf);
}

static const char *session_id_from_uri(httpd_req_t *req, char *out, size_t len) {
    const char *uri = req->uri;
    const char *slash = strrchr(uri, '/');
    if (!slash || !slash[1]) return NULL;
    strncpy(out, slash + 1, len - 1);
    out[len - 1] = '\0';
    return out[0] ? out : NULL;
}

static esp_err_t handle_session_get(httpd_req_t *req) {
    char id[24];
    if (!session_id_from_uri(req, id, sizeof(id)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta l'id");
    chat_session_t *s = NULL;
    if (session_store_get_alloc(id, &s) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Sessió no trobada");
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "id", s->id);
    cJSON_AddStringToObject(root, "title", s->title);
    cJSON_AddNumberToObject(root, "created", (double)s->created);
    cJSON_AddNumberToObject(root, "updated", (double)s->updated);
    cJSON *msgs = cJSON_CreateArray();
    for (int i = 0; i < s->message_count; i++) {
        cJSON *m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "role", s->messages[i].role);
        cJSON_AddStringToObject(m, "content", s->messages[i].content);
        cJSON_AddStringToObject(m, "source", s->messages[i].source);
        cJSON_AddNumberToObject(m, "ts", (double)s->messages[i].ts);
        cJSON_AddItemToArray(msgs, m);
    }
    cJSON_AddItemToObject(root, "messages", msgs);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    esp_err_t err = send_json(req, json);
    free(json);
    free(s);
    return err;
}

static esp_err_t handle_session_delete(httpd_req_t *req) {
    char id[24];
    if (!session_id_from_uri(req, id, sizeof(id)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta l'id");
    if (session_store_delete(id) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Sessió no trobada");
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_session_update(httpd_req_t *req) {
    char body[512];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    cJSON *id = root ? cJSON_GetObjectItem(root, "id") : NULL;
    cJSON *title = root ? cJSON_GetObjectItem(root, "title") : NULL;
    if (!cJSON_IsString(id) || !id->valuestring || !*id->valuestring ||
        !cJSON_IsString(title) || !title->valuestring) {
        if (root) cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falten id o title");
    }
    char id_copy[24];
    char title_copy[80];
    strncpy(id_copy, id->valuestring, sizeof(id_copy) - 1);
    strncpy(title_copy, title->valuestring, sizeof(title_copy) - 1);
    cJSON_Delete(root);
    esp_err_t err = session_store_set_title(id_copy, title_copy);
    if (err == ESP_ERR_NOT_FOUND) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Sessió no trobada");
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut actualitzar");
    return send_json(req, "{\"ok\":true}");
}

typedef struct {
    httpd_req_t *req;
    char session_id[24];
} chat_sse_ctx_t;

static void chat_sse_token(const char *token, void *ctx_) {
    chat_sse_ctx_t *c = (chat_sse_ctx_t *)ctx_;
    cJSON *ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, "type", "token");
    cJSON_AddStringToObject(ev, "text", token);
    char *json = cJSON_PrintUnformatted(ev);
    cJSON_Delete(ev);
    char line[4200];
    snprintf(line, sizeof(line), "data: %s\n\n", json);
    free(json);
    httpd_resp_send_chunk(c->req, line, strlen(line));
}

static void chat_sse_done(void *ctx_) {
    chat_sse_ctx_t *c = (chat_sse_ctx_t *)ctx_;
    char line[128];
    snprintf(line, sizeof(line), "data: {\"type\":\"done\",\"session_id\":\"%s\"}\n\n", c->session_id);
    httpd_resp_send_chunk(c->req, line, strlen(line));
}

static void chat_sse_error(const char *msg, void *ctx_) {
    chat_sse_ctx_t *c = (chat_sse_ctx_t *)ctx_;
    cJSON *ev = cJSON_CreateObject();
    cJSON_AddStringToObject(ev, "type", "error");
    cJSON_AddStringToObject(ev, "message", msg);
    char *json = cJSON_PrintUnformatted(ev);
    cJSON_Delete(ev);
    char line[512];
    snprintf(line, sizeof(line), "data: %s\n\n", json);
    free(json);
    httpd_resp_send_chunk(c->req, line, strlen(line));
}

static esp_err_t handle_chat(httpd_req_t *req) {
    char body[2048];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "JSON invalid");
    cJSON *msg = cJSON_GetObjectItem(root, "message");
    cJSON *sid = cJSON_GetObjectItem(root, "session_id");
    if (!cJSON_IsString(msg) || !msg->valuestring || !*msg->valuestring) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta message");
    }
    char message[1024];
    strncpy(message, msg->valuestring, sizeof(message) - 1);
    char session_id[24] = {0};
    if (cJSON_IsString(sid) && sid->valuestring) strncpy(session_id, sid->valuestring, sizeof(session_id) - 1);
    cJSON_Delete(root);

    httpd_resp_set_type(req, "text/event-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "Connection", "keep-alive");
    ESP_LOGI(TAG, "Chat: sessio='%s' missatge='%s'", session_id, message);
    chat_sse_ctx_t sse_ctx = { .req = req, .session_id = {0} };
    conversation_cb_t cb = { .on_token = chat_sse_token, .on_done = chat_sse_done, .on_error = chat_sse_error };
    char out_id[24] = {0};
    esp_err_t err = conversation_send(session_id, message, "web", &cb, &sse_ctx, out_id, sizeof(out_id));
    if (!err) {
        /* Ensure the done event carries the final session id. */
        char line[128];
        snprintf(line, sizeof(line), "data: {\"type\":\"session\",\"session_id\":\"%s\"}\n\n", out_id);
        httpd_resp_send_chunk(req, line, strlen(line));
    }
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t handle_tts(httpd_req_t *req) {
    char body[2048];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "JSON invalid");
    cJSON *text = cJSON_GetObjectItem(root, "text");
    cJSON *voice = cJSON_GetObjectItem(root, "voice");
    if (!cJSON_IsString(text) || !text->valuestring) { cJSON_Delete(root); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta text"); }
    char text_copy[1024];
    strncpy(text_copy, text->valuestring, sizeof(text_copy) - 1);
    char voice_copy[48] = {0};
    if (cJSON_IsString(voice) && voice->valuestring) strncpy(voice_copy, voice->valuestring, sizeof(voice_copy) - 1);
    cJSON_Delete(root);
    uint8_t *wav = NULL;
    size_t wav_len = 0;
    if (llm_tts_multi(text_copy, voice_copy[0] ? voice_copy : NULL, &wav, &wav_len) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "TTS fallit");
    /* Wrap the raw PCM in a WAV header so browsers can play it. */
    uint8_t *out = malloc(44 + wav_len);
    if (!out) { free(wav); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria"); }
    static const uint32_t rates[1] = { 24000 };
    memcpy(out, "RIFF", 4);
    uint32_t riff = 36 + (uint32_t)wav_len; memcpy(out + 4, &riff, 4);
    memcpy(out + 8, "WAVE", 4);
    memcpy(out + 12, "fmt ", 4);
    uint32_t fmt_sz = 16; memcpy(out + 16, &fmt_sz, 4);
    uint16_t audio_fmt = 1, ch = 1, bits = 16;
    memcpy(out + 20, &audio_fmt, 2); memcpy(out + 22, &ch, 2);
    memcpy(out + 24, rates, 4);
    uint32_t byte_rate = rates[0] * ch * bits / 8; memcpy(out + 28, &byte_rate, 4);
    uint16_t block_align = ch * bits / 8; memcpy(out + 32, &block_align, 2);
    memcpy(out + 34, &bits, 2);
    memcpy(out + 36, "data", 4);
    uint32_t dsize = (uint32_t)wav_len; memcpy(out + 40, &dsize, 4);
    memcpy(out + 44, wav, wav_len);
    free(wav);
    httpd_resp_set_type(req, "audio/wav");
    esp_err_t err = httpd_resp_send(req, (const char *)out, 44 + wav_len);
    free(out);
    return err;
}

static esp_err_t handle_stt(httpd_req_t *req) {
    size_t content_len = req->content_len;
    if (content_len <= 0 || content_len > 1048576)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Mida d'àudio no vàlida");
    uint8_t *body = malloc(content_len);
    if (!body) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    int received = 0;
    while ((size_t)received < content_len) {
        int r = httpd_req_recv(req, (char *)body + received, content_len - received);
        if (r <= 0) { free(body); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Rebuig incomplet"); }
        received += r;
    }
    /* Extract the first file part: bytes after the first CRLFCRLF up to CRLF--. */
    uint8_t *start = NULL;
    for (size_t i = 0; i + 3 < (size_t)received; i++) {
        if (body[i] == '\r' && body[i + 1] == '\n' && body[i + 2] == '\r' && body[i + 3] == '\n') { start = body + i + 4; break; }
    }
    uint8_t *end = NULL;
    for (size_t i = (size_t)received; i > 3; i--) {
        if (body[i - 3] == '\r' && body[i - 2] == '\n' && body[i - 1] == '-' && body[i] == '-') { end = body + i - 3; break; }
    }
    if (!start || !end || end <= start) { free(body); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Multipart invàlid"); }
    char text[2048];
    esp_err_t err = llm_transcribe(start, end - start, "upload.wav", "ca", text, sizeof(text));
    free(body);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "STT fallit");
    char buf[2200];
    snprintf(buf, sizeof(buf), "{\"text\":\"%s\"}", text);
    return send_json(req, buf);
}

static esp_err_t handle_audio_status(httpd_req_t *req) {
    char buf[160];
    snprintf(buf, sizeof(buf),
             "{\"ready\":%s,\"speaking\":%s,\"mic_level\":%d,\"aec\":%s}",
             audio_manager_is_ready() ? "true" : "false",
             audio_manager_is_speaking() ? "true" : "false",
             audio_manager_mic_level(),
             audio_manager_aec_enabled() ? "true" : "false");
    return send_json(req, buf);
}

static esp_err_t handle_state(httpd_req_t *req) {
    char buf[192];
    snprintf(buf, sizeof(buf),
             "{\"turn_running\":%s,\"recording\":%s,\"speaking\":%s}",
             display_manager_turn_running() ? "true" : "false",
             audio_manager_is_recording() ? "true" : "false",
             audio_manager_is_speaking() ? "true" : "false");
    return send_json(req, buf);
}

/* Test hook: inject a tap at (x,y) through the exact same path as the
 * CST816D callback, so the touch/voice flow can be verified from a PC. */
static esp_err_t handle_touch_tap(httpd_req_t *req) {
    char body[128];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    int x = 120, y = 120;
    if (len > 0) {
        body[len] = '\0';
        cJSON *root = cJSON_Parse(body);
        if (root) {
            cJSON *jx = cJSON_GetObjectItem(root, "x");
            cJSON *jy = cJSON_GetObjectItem(root, "y");
            if (cJSON_IsNumber(jx)) x = jx->valueint;
            if (cJSON_IsNumber(jy)) y = jy->valueint;
            cJSON_Delete(root);
        }
    }
    ESP_LOGI(TAG, "Simulated tap (%d,%d)", x, y);
    display_manager_simulate_tap(x, y);
    return send_json(req, "{\"ok\":true}");
}

/* Test hook: run the sentence-pipelined LLM+TTS for a given text without
 * recording/STT, to verify the pipeline from a PC. */
static esp_err_t handle_voice_pipeline(httpd_req_t *req) {
    char body[1024];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    cJSON *jt = root ? cJSON_GetObjectItem(root, "text") : NULL;
    if (!cJSON_IsString(jt)) { if (root) cJSON_Delete(root); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta text"); }
    char text[1024];
    strncpy(text, jt->valuestring, sizeof(text) - 1);
    text[sizeof(text) - 1] = '\0';
    cJSON_Delete(root);
    char *reply = NULL;
    char sess[24] = {0};
    esp_err_t err = voice_turn_pipeline(text, "veu", sess, sizeof(sess), &reply);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Pipeline fallit");
    char buf[4200];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"session\":\"%s\",\"reply\":\"", sess);
    size_t bl = strlen(buf);
    for (char *p = reply; *p && bl < sizeof(buf) - 8; p++) {
        if (*p == '"' || *p == '\\') buf[bl++] = '\\';
        buf[bl++] = *p;
    }
    free(reply);
    snprintf(buf + bl, sizeof(buf) - bl, "\"}");
    return send_json(req, buf);
}

static esp_err_t handle_touch_swipe(httpd_req_t *req) {
    char body[128];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    int dx = 0, dy = -60;
    if (len > 0) {
        body[len] = '\0';
        cJSON *root = cJSON_Parse(body);
        if (root) {
            cJSON *jdx = cJSON_GetObjectItem(root, "dx");
            cJSON *jdy = cJSON_GetObjectItem(root, "dy");
            if (cJSON_IsNumber(jdx)) dx = jdx->valueint;
            if (cJSON_IsNumber(jdy)) dy = jdy->valueint;
            cJSON_Delete(root);
        }
    }
    ESP_LOGI(TAG, "Simulated swipe (%d,%d)", dx, dy);
    display_manager_simulate_swipe(dx, dy);
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_audio_aec(httpd_req_t *req) {
    char body[128];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len > 0) {
        body[len] = '\0';
        cJSON *root = cJSON_Parse(body);
        if (root) {
            cJSON *en = cJSON_GetObjectItem(root, "enabled");
            if (cJSON_IsBool(en)) audio_manager_set_aec_enabled(cJSON_IsTrue(en));
            cJSON_Delete(root);
        }
    }
    char buf[48];
    snprintf(buf, sizeof(buf), "{\"aec\":%s}", audio_manager_aec_enabled() ? "true" : "false");
    return send_json(req, buf);
}

static esp_err_t handle_display_screenshot(httpd_req_t *req) {
    uint8_t *bmp = NULL;
    size_t len = 0;
    if (display_manager_capture_bmp(&bmp, &len) != ESP_OK || !bmp)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Captura fallida");
    httpd_resp_set_type(req, "image/bmp");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, (const char *)bmp, len);
    free(bmp);
    return err;
}

static esp_err_t handle_voice_speak(httpd_req_t *req) {
    if (!audio_manager_is_ready())
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Àudio no disponible");
    char body[2048];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    cJSON *text = root ? cJSON_GetObjectItem(root, "text") : NULL;
    if (!cJSON_IsString(text) || !text->valuestring) {
        if (root) cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta text");
    }
    char text_copy[1024];
    strncpy(text_copy, text->valuestring, sizeof(text_copy) - 1);
    cJSON_Delete(root);
    uint8_t *wav = NULL;
    size_t wav_len = 0;
    display_manager_set_phase("RX");
    if (llm_tts_multi(text_copy, NULL, &wav, &wav_len) != ESP_OK) {
        display_manager_set_phase("IDLE");
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "TTS fallit");
    }
    display_manager_set_face(FACE_SPEAKING);
    display_manager_set_text(text_copy);
    display_manager_set_phase("TTS");
    esp_err_t err = audio_manager_play_pcm(wav, wav_len);
    free(wav);
    display_manager_set_face(FACE_IDLE);
    display_manager_set_phase("IDLE");
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Reproducció fallida");
    return send_json(req, "{\"ok\":true,\"played\":true}");
}

typedef struct {
    char text[1024];
} play_async_arg_t;

static void play_async_task(void *arg) {
    play_async_arg_t *a = (play_async_arg_t *)arg;
    uint8_t *wav = NULL;
    size_t wav_len = 0;
    display_manager_set_phase("RX");
    if (llm_tts_multi(a->text, NULL, &wav, &wav_len) == ESP_OK) {
        display_manager_set_face(FACE_SPEAKING);
        display_manager_set_phase("TTS");
        audio_manager_play_pcm(wav, wav_len);
        free(wav);
        display_manager_set_face(FACE_IDLE);
    }
    display_manager_set_phase("IDLE");
    free(a);
    vTaskDelete(NULL);
}

/* Synthesize + play in a background task (returns immediately), so a
 * concurrent voice/listen can record the speaker output. */
static esp_err_t handle_voice_speak_async(httpd_req_t *req) {
    if (!audio_manager_is_ready())
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Àudio no disponible");
    char body[2048];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    cJSON *text = root ? cJSON_GetObjectItem(root, "text") : NULL;
    if (!cJSON_IsString(text) || !text->valuestring) {
        if (root) cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta text");
    }
    play_async_arg_t *a = heap_caps_malloc(sizeof(*a), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!a) {
        if (root) cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    }
    strncpy(a->text, text->valuestring, sizeof(a->text) - 1);
    a->text[sizeof(a->text) - 1] = '\0';
    if (root) cJSON_Delete(root);
    if (xTaskCreate(play_async_task, "play_async", 8192, a, 4, NULL) != pdPASS) {
        free(a);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut crear la tasca");
    }
    return send_json(req, "{\"ok\":true,\"async\":true}");
}

/* DEBUG: synthesize + play the last LLM reply of a voice turn through the
 * device speaker (same TTS endpoint as normal replies). */
static esp_err_t handle_debug_tts_last(httpd_req_t *req) {
    if (!audio_manager_is_ready())
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Àudio no disponible");
    const char *txt = voice_turn_last_reply();
    if (!txt || !*txt)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Encara no hi ha cap resposta de la LLM");
    play_async_arg_t *a = heap_caps_malloc(sizeof(*a), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!a) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    strncpy(a->text, txt, sizeof(a->text) - 1);
    a->text[sizeof(a->text) - 1] = '\0';
    if (xTaskCreate(play_async_task, "play_async", 8192, a, 4, NULL) != pdPASS) {
        free(a);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut crear la tasca");
    }
    return send_json(req, "{\"ok\":true,\"async\":true}");
}

static esp_err_t handle_voice_listen(httpd_req_t *req) {
    if (!audio_manager_is_ready())
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Àudio no disponible");
    char body[1024];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    char session_id[24] = "veu"; /* shared with touch voice turns */
    uint32_t duration_ms = 6000;
    if (root) {
        cJSON *sid = cJSON_GetObjectItem(root, "session_id");
        if (cJSON_IsString(sid) && sid->valuestring) strncpy(session_id, sid->valuestring, sizeof(session_id) - 1);
        cJSON *dur = cJSON_GetObjectItem(root, "duration_ms");
        if (cJSON_IsNumber(dur) && dur->valuedouble > 0) duration_ms = (uint32_t)dur->valuedouble;
        cJSON_Delete(root);
    }
    voice_turn_result_t res;
    esp_err_t err = voice_turn_run(session_id, duration_ms, false, &res);
    if (err != ESP_OK) {
        if (res.reply) free(res.reply);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Torn de veu fallit");
    }
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "transcript", res.transcript);
    cJSON_AddStringToObject(resp, "reply", res.reply);
    cJSON_AddStringToObject(resp, "session_id", res.session_id);
    char *json = cJSON_PrintUnformatted(resp);
    cJSON_Delete(resp);
    free(res.reply);
    esp_err_t send_err = send_json(req, json);
    free(json);
    return send_err;
}

/* httpd_query_key_value returns the raw value: decode %XX (and '+'). */
static void url_decode(char *s) {
    char *dst = s;
    for (char *src = s; *src; src++) {
        if (*src == '%' && src[1] && src[2]) {
            char hex[3] = { src[1], src[2], '\0' };
            char *endp = NULL;
            long v = strtol(hex, &endp, 16);
            if (endp && *endp == '\0') { *dst++ = (char)v; src += 2; continue; }
        }
        *dst++ = (*src == '+') ? ' ' : *src;
    }
    *dst = '\0';
}

static esp_err_t handle_touch_status(httpd_req_t *req) {
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"ready\":%s,\"taps\":%lu}",
             touch_manager_is_ready() ? "true" : "false", (unsigned long)touch_manager_tap_count());
    return send_json(req, buf);
}

static esp_err_t handle_sd_status(httpd_req_t *req) {
    char buf[256];
    sd_manager_status_json(buf, sizeof(buf));
    return send_json(req, buf);
}

/* Debug probe: raw results of stat/fopen/opendir on a resolved path, to
 * diagnose which syscall misbehaves on this VFS (file sizes in listings). */
/* Logs over HTTP: tail of the RAM ring (JSON or plain text) + clear. */
static esp_err_t handle_logs(httpd_req_t *req) {
    char query[64] = "";
    httpd_req_get_url_query_str(req, query, sizeof(query));
    int tail = 250;
    char tv[8] = {0};
    if (httpd_query_key_value(query, "tail", tv, sizeof(tv))) tail = atoi(tv);
    if (tail < 1) tail = 1;
    if (tail > LOG_RING_LINES) tail = LOG_RING_LINES;
    char (*buf)[LOG_RING_LINE_LEN] = heap_caps_malloc(sizeof(*buf) * (size_t)tail,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    int n = log_ring_snapshot(buf, tail);
    bool raw = false;
    char rv[4] = {0};
    if (httpd_query_key_value(query, "raw", rv, sizeof(rv)) && rv[0] == '1') raw = true;
    esp_err_t err;
    if (raw) {
        size_t cap = (size_t)n * LOG_RING_LINE_LEN + n + 1;
        char *out = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!out) { free(buf); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria"); }
        size_t o = 0;
        for (int i = 0; i < n; i++) {
            int w = snprintf(out + o, cap - o, "%s\n", buf[i]);
            if (w > 0 && (size_t)w < cap - o) o += (size_t)w; else break;
        }
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        err = httpd_resp_send(req, out, (int)o);
        free(out);
    } else {
        cJSON *arr = cJSON_CreateArray();
        for (int i = 0; i < n; i++) cJSON_AddItemToArray(arr, cJSON_CreateString(buf[i]));
        char *json = cJSON_PrintUnformatted(arr);
        err = send_json(req, json);
        free(json);
        cJSON_Delete(arr);
    }
    free(buf);
    return err;
}

static esp_err_t handle_logs_clear(httpd_req_t *req) {
    size_t n = log_ring_clear();
    char buf[48];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"cleared\":%u}", (unsigned)n);
    return send_json(req, buf);
}

static esp_err_t handle_files_probe(httpd_req_t *req) {
    char query[256];
    char path[128] = "/";
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "path", path, sizeof(path));
        url_decode(path);
    }
    char full[256];
    if (fm_resolve(path, full, sizeof(full)) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Path invalid");
    struct stat st;
    int r_stat = stat(full, &st);
    FILE *f = fopen(full, "rb");
    long fsize = -1;
    if (f) { fseek(f, 0, SEEK_END); fsize = ftell(f); fclose(f); }
    DIR *d = opendir(full);
    int r_dir = d != NULL;
    if (d) closedir(d);
    /* list=1: replay fm_list's exact computation (readdir + built paths) so
     * we can see which syscall misbehaves inside the listing loop. */
    char q2[64];
    httpd_query_key_value(query, "list", q2, sizeof(q2));
    if (q2[0] == '1') {
        DIR *rd = opendir(full);
        char out[1536];
        int o = snprintf(out, sizeof(out), "{\"walk\":\"%s\",\"entries\":[", full);
        if (rd) {
            struct dirent *e;
            int n = 0;
            while ((e = readdir(rd)) != NULL && n < 6) {
                char f2[512];
                snprintf(f2, sizeof(f2), "%s/%s", full, e->d_name);
                struct stat s2;
                int rs = stat(f2, &s2);
                FILE *ff = fopen(f2, "rb");
                long fsz = -1;
                if (ff) { fseek(ff, 0, SEEK_END); fsz = ftell(ff); fclose(ff); }
                o += snprintf(out + o, sizeof(out) - (size_t)o,
                              "%s{\"name\":\"%s\",\"stat\":%d,\"size\":%ld,\"fopen\":%ld}",
                              n ? "," : "", e->d_name, rs, rs == 0 ? (long)s2.st_size : -1, fsz);
                if (o < 0 || (size_t)o >= sizeof(out) - 64) break;
                n++;
            }
            closedir(rd);
        }
        snprintf(out + o, sizeof(out) - (size_t)o, "]}");
        return send_json(req, out);
    }
    char buf[640];
    snprintf(buf, sizeof(buf),
             "{\"path\":\"%s\",\"full\":\"%s\",\"stat_ret\":%d,\"mode\":%ld,\"st_size\":%ld,"
             "\"fopen_size\":%ld,\"opendir_ok\":%d}",
             path, full, r_stat, r_stat == 0 ? (long)st.st_mode : -1,
             r_stat == 0 ? (long)st.st_size : -1, fsize, r_dir);
    return send_json(req, buf);
}

static esp_err_t handle_files_list(httpd_req_t *req) {
    char query[256];
    char path[128] = "/";
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "path", path, sizeof(path));
        url_decode(path);
    }
    fm_entry_t entries[FM_MAX_ENTRIES];
    int count = 0;
    if (fm_list(path, entries, &count) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Carpeta no trobada");
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "path", path);
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "name", entries[i].name);
        cJSON_AddBoolToObject(e, "is_dir", entries[i].is_dir);
        cJSON_AddNumberToObject(e, "size", (double)entries[i].size);
        cJSON_AddNumberToObject(e, "mtime", (double)entries[i].mtime);
        cJSON_AddItemToArray(arr, e);
    }
    cJSON_AddItemToObject(root, "entries", arr);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    esp_err_t err = send_json(req, json);
    free(json);
    return err;
}

static esp_err_t handle_files_raw(httpd_req_t *req) {
    char query[256];
    char path[128] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "path", path, sizeof(path)) != ESP_OK || !path[0])
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta path");
    url_decode(path);
    uint8_t *data = NULL;
    size_t len = 0;
    if (fm_read(path, &data, &len) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Fitxer no trobat");
    httpd_resp_set_type(req, fm_content_type(path));
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, (const char *)data, len);
    free(data);
    return err;
}

static esp_err_t handle_files_write(httpd_req_t *req) {
    char body[16384];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "JSON invalid");
    cJSON *path = cJSON_GetObjectItem(root, "path");
    cJSON *content = cJSON_GetObjectItem(root, "content");
    if (!cJSON_IsString(path) || !cJSON_IsString(content)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falten path/content");
    }
    esp_err_t err = fm_write(path->valuestring, (const uint8_t *)content->valuestring, strlen(content->valuestring));
    cJSON_Delete(root);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut escriure");
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_files_mkdir(httpd_req_t *req) {
    char body[512];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    cJSON *path = root ? cJSON_GetObjectItem(root, "path") : NULL;
    if (!cJSON_IsString(path)) { if (root) cJSON_Delete(root); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta path"); }
    esp_err_t err = fm_mkdir(path->valuestring);
    cJSON_Delete(root);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut crear la carpeta");
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_files_rename(httpd_req_t *req) {
    char body[512];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    cJSON *from = root ? cJSON_GetObjectItem(root, "from") : NULL;
    cJSON *to = root ? cJSON_GetObjectItem(root, "to") : NULL;
    if (!cJSON_IsString(from) || !cJSON_IsString(to)) { if (root) cJSON_Delete(root); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falten from/to"); }
    esp_err_t err = fm_rename(from->valuestring, to->valuestring);
    cJSON_Delete(root);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut renombrar");
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_files_delete(httpd_req_t *req) {
    char body[512];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    cJSON *path = root ? cJSON_GetObjectItem(root, "path") : NULL;
    if (!cJSON_IsString(path)) { if (root) cJSON_Delete(root); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta path"); }
    esp_err_t err = fm_delete(path->valuestring);
    cJSON_Delete(root);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut esborrar");
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_files_upload(httpd_req_t *req) {
    /* Multipart: extract filename from first part header, save bytes after
     * the first CRLFCRLF up to the trailing CRLF--boundary. */
    size_t content_len = req->content_len;
    if (content_len <= 0 || content_len > 1048576)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Mida no vàlida");
    uint8_t *body = malloc(content_len);
    if (!body) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    int received = 0;
    while ((size_t)received < content_len) {
        int r = httpd_req_recv(req, (char *)body + received, content_len - received);
        if (r <= 0) { free(body); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Rebuig incomplet"); }
        received += r;
    }
    char filename[128] = {0};
    char *hdr = (char *)body;
    char *fn = strstr(hdr, "filename=\"");
    if (fn) {
        fn += 10;
        char *end = strchr(fn, '"');
        if (end) { size_t n = end - fn; if (n >= sizeof(filename)) n = sizeof(filename) - 1; memcpy(filename, fn, n); }
    }
    uint8_t *start = NULL;
    for (size_t i = 0; i + 3 < (size_t)received; i++) {
        if (body[i] == '\r' && body[i + 1] == '\n' && body[i + 2] == '\r' && body[i + 3] == '\n') { start = body + i + 4; break; }
    }
    uint8_t *end = NULL;
    for (size_t i = (size_t)received; i > 3; i--) {
        if (body[i - 3] == '\r' && body[i - 2] == '\n' && body[i - 1] == '-' && body[i] == '-') { end = body + i - 3; break; }
    }
    if (!filename[0] || !start || !end || end <= start) { free(body); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Multipart invàlid"); }
    char dest[160];
    snprintf(dest, sizeof(dest), "/%s", filename);
    esp_err_t err = fm_write(dest, start, end - start);
    free(body);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut pujar");
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_mcp(httpd_req_t *req) {
    /* Heap buffers: httpd stack is only 12 KB. */
    char *body = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *out = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body || !out) {
        free(body); free(out);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    }
    int len = httpd_req_recv(req, body, 8191);
    if (len <= 0) {
        free(body); free(out);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    }
    body[len] = '\0';
    mcp_handle_request(body, out, 8192);
    if (!out[0]) { free(body); free(out); return httpd_resp_send(req, NULL, 0); } /* notification */
    esp_err_t err = send_json(req, out);
    free(body); free(out);
    return err;
}

static esp_err_t handle_plugins_list(httpd_req_t *req) {
    char *buf = malloc(8192);
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    plugin_list_json(buf, 8192);
    esp_err_t err = send_json(req, buf);
    free(buf);
    return err;
}

static esp_err_t handle_plugin_file(httpd_req_t *req) {
    uint8_t *data = NULL;
    size_t len = 0;
    const char *ctype = NULL;
    esp_err_t err = plugin_serve(req->uri, &data, &len, &ctype);
    ESP_LOGI(TAG, "plugin_file uri='%s' err=%s len=%d", req->uri, esp_err_to_name(err), (int)len);
    if (err != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Plugin no trobat");
    httpd_resp_set_type(req, ctype);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    err = httpd_resp_send(req, (const char *)data, len);
    free(data);
    return err;
}

static esp_err_t handle_ota_status(httpd_req_t *req) {
    char latest[32] = {0};
    char url[256] = {0};
    esp_err_t err = ota_check_latest(latest, sizeof(latest), url, sizeof(url));
    char buf[512];
    if (err != ESP_OK) {
        snprintf(buf, sizeof(buf), "{\"current\":\"%s\",\"latest\":null,\"update_available\":false,\"error\":\"no s'ha pogut consultar GitHub\"}",
                 ota_current_version());
    } else {
        snprintf(buf, sizeof(buf), "{\"current\":\"%s\",\"latest\":\"%s\",\"update_available\":%s,\"download_url\":\"%s\"}",
                 ota_current_version(), latest,
                 strcmp(latest, ota_current_version()) != 0 ? "true" : "false", url);
    }
    return send_json(req, buf);
}

static esp_err_t handle_ota_update(httpd_req_t *req) {
    char body[512];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    cJSON *url = root ? cJSON_GetObjectItem(root, "url") : NULL;
    if (!cJSON_IsString(url) || !url->valuestring) {
        if (root) cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta url");
    }
    char url_copy[256];
    strncpy(url_copy, url->valuestring, sizeof(url_copy) - 1);
    cJSON_Delete(root);
    /* Respond first, then update (ota_update_from_url reboots). */
    httpd_resp_sendstr(req, "{\"ok\":true,\"updating\":true}");
    vTaskDelay(pdMS_TO_TICKS(100));
    ota_update_from_url(url_copy);
    return ESP_OK;
}

static esp_err_t handle_time(httpd_req_t *req) {
    time_t t = time(NULL);
    char buf[160];
    snprintf(buf, sizeof(buf), "{\"epoch\":%lld,\"sntp_status\":%d}",
             (long long)t, (int)esp_sntp_get_sync_status());
    return send_json(req, buf);
}

static esp_err_t handle_llm_health(httpd_req_t *req) {
    bool ok = false;
    llm_health(&ok);
    return send_json(req, ok ? "{\"ok\":true,\"endpoint\":\"up\"}" : "{\"ok\":false,\"endpoint\":\"down\"}");
}

esp_err_t web_server_start(void) {
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.max_open_sockets = 7;
    cfg.max_uri_handlers = 64; /* 49+ routes registered; keep headroom */
    cfg.lru_purge_enable = true;
    cfg.stack_size = 24576; /* LLM streaming + cJSON parse needs headroom */
    /* Stack must be internal: handlers read NVS (flash cache disable
     * asserts on PSRAM stacks). Internal heap is tight but fits. */
    cfg.task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    ESP_LOGI(TAG, "httpd_start: heap=%u intern=%u intern_min=%u",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    ESP_ERROR_CHECK(httpd_start(&s_server, &cfg));

    const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = handle_root },
        { .uri = "/app.js", .method = HTTP_GET, .handler = handle_app_js },
        { .uri = "/style.css", .method = HTTP_GET, .handler = handle_style_css },
        { .uri = "/api/health", .method = HTTP_GET, .handler = handle_health },
        { .uri = "/api/device/info", .method = HTTP_GET, .handler = handle_device_info },
        { .uri = "/api/config", .method = HTTP_GET, .handler = handle_config_get },
        { .uri = "/api/config", .method = HTTP_POST, .handler = handle_config_post },
        { .uri = "/api/wifi/scan", .method = HTTP_GET, .handler = handle_wifi_scan },
        { .uri = "/api/wifi/networks", .method = HTTP_GET, .handler = handle_wifi_networks_get },
        { .uri = "/api/wifi/networks", .method = HTTP_POST, .handler = handle_wifi_networks_post },
        { .uri = "/api/wifi/networks/delete", .method = HTTP_POST, .handler = handle_wifi_networks_delete },
        { .uri = "/api/sessions", .method = HTTP_GET, .handler = handle_sessions_list },
        { .uri = "/api/sessions", .method = HTTP_POST, .handler = handle_sessions_create },
        { .uri = "/api/sessions/*", .method = HTTP_GET, .handler = handle_session_get },
        { .uri = "/api/sessions/*", .method = HTTP_DELETE, .handler = handle_session_delete },
        { .uri = "/api/sessions/update", .method = HTTP_POST, .handler = handle_session_update },
        { .uri = "/api/chat", .method = HTTP_POST, .handler = handle_chat },
        { .uri = "/api/tts", .method = HTTP_POST, .handler = handle_tts },
        { .uri = "/api/stt", .method = HTTP_POST, .handler = handle_stt },
        { .uri = "/api/llm/health", .method = HTTP_GET, .handler = handle_llm_health },
        { .uri = "/api/time", .method = HTTP_GET, .handler = handle_time },
        { .uri = "/api/files", .method = HTTP_GET, .handler = handle_files_list },
    { .uri = "/api/files/probe", .method = HTTP_GET, .handler = handle_files_probe },
    { .uri = "/api/logs", .method = HTTP_GET, .handler = handle_logs },
    { .uri = "/api/logs/clear", .method = HTTP_POST, .handler = handle_logs_clear },
        { .uri = "/api/files/raw", .method = HTTP_GET, .handler = handle_files_raw },
        { .uri = "/api/files/write", .method = HTTP_POST, .handler = handle_files_write },
        { .uri = "/api/files/mkdir", .method = HTTP_POST, .handler = handle_files_mkdir },
        { .uri = "/api/files/rename", .method = HTTP_POST, .handler = handle_files_rename },
        { .uri = "/api/files/delete", .method = HTTP_POST, .handler = handle_files_delete },
        { .uri = "/api/files/upload", .method = HTTP_POST, .handler = handle_files_upload },
        { .uri = "/mcp", .method = HTTP_POST, .handler = handle_mcp },
        { .uri = "/api/plugins", .method = HTTP_GET, .handler = handle_plugins_list },
        { .uri = "/plugins/*", .method = HTTP_GET, .handler = handle_plugin_file },
        { .uri = "/api/ota/status", .method = HTTP_GET, .handler = handle_ota_status },
        { .uri = "/api/ota/update", .method = HTTP_POST, .handler = handle_ota_update },
        { .uri = "/api/sd/status", .method = HTTP_GET, .handler = handle_sd_status },
        { .uri = "/api/touch/status", .method = HTTP_GET, .handler = handle_touch_status },
        { .uri = "/api/state", .method = HTTP_GET, .handler = handle_state },
        { .uri = "/api/touch/tap", .method = HTTP_POST, .handler = handle_touch_tap },
        { .uri = "/api/touch/swipe", .method = HTTP_POST, .handler = handle_touch_swipe },
        { .uri = "/api/voice/pipeline", .method = HTTP_POST, .handler = handle_voice_pipeline },
        { .uri = "/api/debug/tts_last", .method = HTTP_POST, .handler = handle_debug_tts_last },
        { .uri = "/api/audio/status", .method = HTTP_GET, .handler = handle_audio_status },
        { .uri = "/api/audio/aec", .method = HTTP_POST, .handler = handle_audio_aec },
        { .uri = "/api/display/screenshot", .method = HTTP_GET, .handler = handle_display_screenshot },
        { .uri = "/api/voice/speak", .method = HTTP_POST, .handler = handle_voice_speak },
        { .uri = "/api/voice/speak_async", .method = HTTP_POST, .handler = handle_voice_speak_async },
        { .uri = "/api/voice/listen", .method = HTTP_POST, .handler = handle_voice_listen },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &uris[i]));
    }
    ESP_LOGI(TAG, "Web ElBola servida al port 80");
    return ESP_OK;
}
