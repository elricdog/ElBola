#include "web_server.h"
#include <string.h>
#include <stdio.h>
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
#include "ble_manager.h"
#include "session_store.h"
#include "conversation.h"
#include "llm_client.h"
#include "file_manager.h"
#include "mcp_server.h"
#include "plugin_manager.h"
#include "ota_manager.h"
#include "audio_manager.h"
#include "display_manager.h"
#include "sd_manager.h"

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
    char buf[1024];
    snprintf(buf, sizeof(buf),
        "{\"chip\":\"esp32s3\",\"cores\":%d,\"revision\":\"%d.%d\","
        "\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\","
        "\"psram_bytes\":%u,\"free_heap\":%u,\"min_free_heap\":%u,"
        "\"uptime_s\":%lld,\"firmware\":\"elbola 0.1.0-ble\","
        "\"wifi_mode\":%d,\"wifi_connected\":%s,\"wifi_ip\":\"%s\",\"wifi_rssi\":%d}",
        chip.cores, chip.revision / 100, chip.revision % 100,
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
        (unsigned)esp_psram_get_size(), (unsigned)esp_get_free_heap_size(),
        (unsigned)esp_get_minimum_free_heap_size(),
        (long long)(esp_timer_get_time() / 1000000LL),
        (int)wifi_manager_get_mode(), wifi_manager_is_connected() ? "true" : "false",
        ip, wifi_manager_get_rssi());
    return send_json(req, buf);
}

static esp_err_t handle_config_get(httpd_req_t *req) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    char buf[1024];
    snprintf(buf, sizeof(buf),
        "{\"wifi_ssid\":\"%s\",\"endpoint_url\":\"%s\",\"llm_model\":\"%s\","
        "\"stt_model\":\"%s\",\"stt_language\":\"%s\",\"tts_voice\":\"%s\","
        "\"api_key_set\":%s,\"ble_enabled\":%s,\"ble_advertise\":%s,\"ble_scan_duration_ms\":%lu}",
        cfg.wifi_ssid, cfg.endpoint_url, cfg.llm_model, cfg.stt_model, cfg.stt_language,
        cfg.tts_voice, cfg.api_key[0] ? "true" : "false",
        cfg.ble_enabled ? "true" : "false", cfg.ble_advertise ? "true" : "false",
        (unsigned long)cfg.ble_scan_ms);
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
    GET_STR(wifi_ssid, "wifi_ssid");
    GET_STR(wifi_pass, "wifi_pass");
    GET_STR(endpoint_url, "endpoint_url");
    GET_STR(api_key, "api_key");
    GET_STR(llm_model, "llm_model");
    GET_STR(stt_model, "stt_model");
    GET_STR(stt_language, "stt_language");
    GET_STR(tts_voice, "tts_voice");
    GET_BOOL(ble_enabled, "ble_enabled");
    GET_BOOL(ble_advertise, "ble_advertise");
    item = cJSON_GetObjectItem(root, "ble_scan_duration_ms");
    if (cJSON_IsNumber(item) && item->valuedouble >= 1000 && item->valuedouble <= 60000)
        cfg.ble_scan_ms = (uint32_t)item->valuedouble;
    #undef GET_STR
    #undef GET_BOOL
    cJSON_Delete(root);
    esp_err_t err = config_store_set(&cfg);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No s'ha pogut guardar");
    ble_manager_set_enabled(cfg.ble_enabled);
    if (cfg.wifi_ssid[0]) wifi_manager_connect_sta(cfg.wifi_ssid, cfg.wifi_pass);
    return send_json(req, "{\"ok\":true}");
}

static esp_err_t handle_ble_status(httpd_req_t *req) {
    char buf[1024];
    if (ble_manager_status_json(buf, sizeof(buf)) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "BLE no disponible");
    return send_json(req, buf);
}

static esp_err_t handle_ble_devices(httpd_req_t *req) {
    char *buf = malloc(8192);
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    esp_err_t err = ble_manager_devices_json(buf, 8192);
    if (err != ESP_OK) { free(buf); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "BLE no disponible"); }
    esp_err_t send_err = send_json(req, buf);
    free(buf);
    return send_err;
}

static esp_err_t handle_ble_services(httpd_req_t *req) {
    char *buf = malloc(8192);
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    esp_err_t err = ble_manager_services_json(buf, 8192);
    if (err != ESP_OK) { free(buf); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "BLE no disponible"); }
    esp_err_t send_err = send_json(req, buf);
    free(buf);
    return send_err;
}

static esp_err_t handle_ble_scan(httpd_req_t *req) {
    char body[256] = {0};
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    uint32_t duration = 10000;
    if (len > 0) {
        body[len] = '\0';
        cJSON *root = cJSON_Parse(body);
        if (root) {
            cJSON *item = cJSON_GetObjectItem(root, "duration_ms");
            if (cJSON_IsNumber(item)) duration = (uint32_t)item->valuedouble;
            cJSON_Delete(root);
        }
    }
    esp_err_t err = ble_manager_start_scan(duration);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Escaneig fallit");
    return send_json(req, "{\"ok\":true,\"scanning\":true}");
}

static esp_err_t handle_ble_stop_scan(httpd_req_t *req) {
    (void)httpd_req_recv(req, NULL, 0);
    esp_err_t err = ble_manager_stop_scan();
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Atura d'escaneig fallit");
    return send_json(req, "{\"ok\":true,\"scanning\":false}");
}

static esp_err_t handle_ble_connect(httpd_req_t *req) {
    char body[256];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "JSON invalid");
    cJSON *addr = cJSON_GetObjectItem(root, "address");
    if (!cJSON_IsString(addr) || !addr->valuestring) { cJSON_Delete(root); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Falta address"); }
    char addr_copy[18];
    strncpy(addr_copy, addr->valuestring, sizeof(addr_copy) - 1);
    addr_copy[sizeof(addr_copy) - 1] = '\0';
    cJSON_Delete(root);
    esp_err_t err = ble_manager_connect(addr_copy);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Connexió fallida");
    return send_json(req, "{\"ok\":true,\"connecting\":true}");
}

static esp_err_t handle_ble_disconnect(httpd_req_t *req) {
    (void)httpd_req_recv(req, NULL, 0);
    esp_err_t err = ble_manager_disconnect();
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Desconnexió fallida");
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
    if (llm_tts(text_copy, voice_copy[0] ? voice_copy : NULL, &wav, &wav_len) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "TTS fallit");
    httpd_resp_set_type(req, "audio/wav");
    esp_err_t err = httpd_resp_send(req, (const char *)wav, wav_len);
    free(wav);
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
             "{\"ready\":%s,\"speaking\":%s,\"mic_level\":%d}",
             audio_manager_is_ready() ? "true" : "false",
             audio_manager_is_speaking() ? "true" : "false",
             audio_manager_mic_level());
    return send_json(req, buf);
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
    if (llm_tts(text_copy, NULL, &wav, &wav_len) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "TTS fallit");
    display_manager_set_face(FACE_SPEAKING);
    display_manager_set_text(text_copy);
    esp_err_t err = audio_manager_play_wav(wav, wav_len);
    free(wav);
    display_manager_set_face(FACE_IDLE);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Reproducció fallida");
    return send_json(req, "{\"ok\":true,\"played\":true}");
}

typedef struct {
    char *reply; /* heap-allocated: httpd stack is only 12 KB */
    size_t len;
    size_t cap;
} voice_collect_t;

static void voice_collect_token(const char *token, void *ctx_) {
    voice_collect_t *c = (voice_collect_t *)ctx_;
    if (!token || !c->reply) return;
    size_t n = strlen(token);
    if (c->len + n < c->cap) {
        memcpy(c->reply + c->len, token, n);
        c->len += n;
        c->reply[c->len] = '\0';
    }
}

static esp_err_t handle_voice_listen(httpd_req_t *req) {
    if (!audio_manager_is_ready())
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Àudio no disponible");
    char body[1024];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    cJSON *root = cJSON_Parse(body);
    char session_id[24] = {0};
    uint32_t duration_ms = 6000;
    if (root) {
        cJSON *sid = cJSON_GetObjectItem(root, "session_id");
        if (cJSON_IsString(sid) && sid->valuestring) strncpy(session_id, sid->valuestring, sizeof(session_id) - 1);
        cJSON *dur = cJSON_GetObjectItem(root, "duration_ms");
        if (cJSON_IsNumber(dur) && dur->valuedouble > 0) duration_ms = (uint32_t)dur->valuedouble;
        cJSON_Delete(root);
    }
    /* 1) Record from the mic. */
    display_manager_set_face(FACE_LISTENING);
    ESP_LOGI(TAG, "voice/listen: gravant %u ms...", (unsigned)duration_ms);
    uint8_t *wav = NULL;
    size_t wav_len = 0;
    if (audio_manager_record_wav(&wav, &wav_len, duration_ms) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Gravació fallida");
    ESP_LOGI(TAG, "voice/listen: gravat %u bytes, transcrivint...", (unsigned)wav_len);
    /* 2) Transcribe (Catalan). */
    char transcript[2048] = {0};
    esp_err_t err = llm_transcribe(wav, wav_len, "mic.wav", "ca", transcript, sizeof(transcript));
    ESP_LOGI(TAG, "voice/listen: STT err=%s text='%s'", esp_err_to_name(err), transcript);
    free(wav);
    if (err != ESP_OK || !*transcript) {
        sd_log("veu: STT fallit (err=%s)", esp_err_to_name(err));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "STT fallit");
    }
    sd_log("veu: '%s'", transcript);
    display_manager_set_text(transcript);
    /* 3) Same conversation engine (and session) as the web chat. */
    voice_collect_t collect = { .reply = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT), .len = 0, .cap = 4096 };
    if (!collect.reply) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sense memòria");
    collect.reply[0] = '\0';
    conversation_cb_t cb = { .on_token = voice_collect_token, .on_done = NULL, .on_error = NULL };
    char out_id[24] = {0};
    err = conversation_send(session_id, transcript, "veu", &cb, &collect, out_id, sizeof(out_id));
    if (err != ESP_OK || !*collect.reply) {
        free(collect.reply);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Xat fallit");
    }
    /* 4) Speak the reply through the speaker. */
    ESP_LOGI(TAG, "voice/listen: resposta='%s', sintetitzant TTS...", collect.reply);
    uint8_t *reply_wav = NULL;
    size_t reply_len = 0;
    if (llm_tts(collect.reply, NULL, &reply_wav, &reply_len) == ESP_OK) {
        display_manager_set_face(FACE_SPEAKING);
        audio_manager_play_wav(reply_wav, reply_len);
        free(reply_wav);
        display_manager_set_face(FACE_IDLE);
    }
    sd_log("veu resposta (%s): '%s'", out_id, collect.reply);
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "transcript", transcript);
    cJSON_AddStringToObject(resp, "reply", collect.reply);
    cJSON_AddStringToObject(resp, "session_id", out_id);
    char *json = cJSON_PrintUnformatted(resp);
    cJSON_Delete(resp);
    free(collect.reply);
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

static esp_err_t handle_sd_status(httpd_req_t *req) {
    char buf[256];
    sd_manager_status_json(buf, sizeof(buf));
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
    char body[8192];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Cos buit");
    body[len] = '\0';
    char out[8192];
    mcp_handle_request(body, out, sizeof(out));
    if (!out[0]) return httpd_resp_send(req, NULL, 0); /* notification: no response */
    return send_json(req, out);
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
    cfg.max_uri_handlers = 48;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 12288;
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
        { .uri = "/api/ble/status", .method = HTTP_GET, .handler = handle_ble_status },
        { .uri = "/api/ble/devices", .method = HTTP_GET, .handler = handle_ble_devices },
        { .uri = "/api/ble/services", .method = HTTP_GET, .handler = handle_ble_services },
        { .uri = "/api/ble/scan", .method = HTTP_POST, .handler = handle_ble_scan },
        { .uri = "/api/ble/stop_scan", .method = HTTP_POST, .handler = handle_ble_stop_scan },
        { .uri = "/api/ble/connect", .method = HTTP_POST, .handler = handle_ble_connect },
        { .uri = "/api/ble/disconnect", .method = HTTP_POST, .handler = handle_ble_disconnect },
        { .uri = "/api/sessions", .method = HTTP_GET, .handler = handle_sessions_list },
        { .uri = "/api/sessions", .method = HTTP_POST, .handler = handle_sessions_create },
        { .uri = "/api/sessions/*", .method = HTTP_GET, .handler = handle_session_get },
        { .uri = "/api/sessions/*", .method = HTTP_DELETE, .handler = handle_session_delete },
        { .uri = "/api/chat", .method = HTTP_POST, .handler = handle_chat },
        { .uri = "/api/tts", .method = HTTP_POST, .handler = handle_tts },
        { .uri = "/api/stt", .method = HTTP_POST, .handler = handle_stt },
        { .uri = "/api/llm/health", .method = HTTP_GET, .handler = handle_llm_health },
        { .uri = "/api/time", .method = HTTP_GET, .handler = handle_time },
        { .uri = "/api/files", .method = HTTP_GET, .handler = handle_files_list },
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
        { .uri = "/api/audio/status", .method = HTTP_GET, .handler = handle_audio_status },
        { .uri = "/api/voice/speak", .method = HTTP_POST, .handler = handle_voice_speak },
        { .uri = "/api/voice/listen", .method = HTTP_POST, .handler = handle_voice_listen },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &uris[i]));
    }
    ESP_LOGI(TAG, "Web ElBola servida al port 80");
    return ESP_OK;
}
