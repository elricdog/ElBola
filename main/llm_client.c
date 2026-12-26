#include "llm_client.h"
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "config_store.h"

static const char *TAG = "llm_client";

/* Pinned leaf certificate for the fixed endpoint (expires 2027-03-15).
 * The ZeroSSL root is not in the ESP-IDF cert bundle, so we pin the leaf. */
extern const uint8_t _binary_server_ca_pem_start[] asm("_binary_server_ca_pem_start");
extern const uint8_t _binary_server_ca_pem_end[] asm("_binary_server_ca_pem_end");
#define SERVER_CA_PEM ((const char *)_binary_server_ca_pem_start)
#define SERVER_CA_LEN (_binary_server_ca_pem_end - _binary_server_ca_pem_start)

static bool is_https(const char *url) {
    return strncmp(url, "https://", 8) == 0;
}

/* Builds "<endpoint without trailing slash><path>". */
static void build_url(char *out, size_t out_len, const char *path) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    size_t n = strlen(cfg.endpoint_url);
    while (n > 0 && cfg.endpoint_url[n - 1] == '/') n--;
    snprintf(out, out_len, "%.*s%s", (int)n, cfg.endpoint_url, path);
}

typedef struct {
    const llm_stream_cb_t *cb;
    void *ctx;
    char *content_out;
    size_t content_out_len;
    size_t content_len;
    llm_tool_call_t *tool_calls;
    int *tool_call_count;
    char line_buf[4096];
    size_t line_len;
    bool saw_tool_calls;
} stream_ctx_t;

static void stream_append(stream_ctx_t *s, const char *token) {
    if (!s->content_out || !token || !*token) return;
    size_t room = s->content_out_len - 1 - s->content_len;
    size_t n = strlen(token);
    if (n > room) n = room;
    memcpy(s->content_out + s->content_len, token, n);
    s->content_len += n;
    s->content_out[s->content_len] = '\0';
}

static void stream_handle_data_line(stream_ctx_t *s, const char *line) {
    if (strncmp(line, "data:", 5) != 0) return;
    const char *payload = line + 5;
    while (*payload == ' ') payload++;
    if (strcmp(payload, "[DONE]") == 0) return;
    cJSON *root = cJSON_Parse(payload);
    if (!root) return;
    cJSON *choices = cJSON_GetObjectItem(root, "choices");
    if (cJSON_IsArray(choices) && cJSON_GetArraySize(choices) > 0) {
        cJSON *choice = cJSON_GetArrayItem(choices, 0);
        cJSON *delta = cJSON_GetObjectItem(choice, "delta");
        if (cJSON_IsObject(delta)) {
            cJSON *content = cJSON_GetObjectItem(delta, "content");
            if (cJSON_IsString(content) && content->valuestring && *content->valuestring) {
                stream_append(s, content->valuestring);
                if (s->cb && s->cb->on_token) s->cb->on_token(content->valuestring, s->ctx);
            }
            cJSON *tcs = cJSON_GetObjectItem(delta, "tool_calls");
            if (cJSON_IsArray(tcs)) {
                s->saw_tool_calls = true;
                for (int i = 0; i < cJSON_GetArraySize(tcs) && *s->tool_call_count < LLM_MAX_TOOL_CALLS; i++) {
                    cJSON *tc = cJSON_GetArrayItem(tcs, i);
                    int idx = cJSON_GetObjectItem(tc, "index") ? cJSON_GetObjectItem(tc, "index")->valueint : 0;
                    if (idx < 0) idx = 0;
                    if (idx >= LLM_MAX_TOOL_CALLS) continue;
                    llm_tool_call_t *out = &s->tool_calls[idx];
                    cJSON *id = cJSON_GetObjectItem(tc, "id");
                    if (cJSON_IsString(id) && id->valuestring) strncpy(out->id, id->valuestring, sizeof(out->id) - 1);
                    cJSON *fn = cJSON_GetObjectItem(tc, "function");
                    if (cJSON_IsObject(fn)) {
                        cJSON *name = cJSON_GetObjectItem(fn, "name");
                        if (cJSON_IsString(name) && name->valuestring) strncpy(out->name, name->valuestring, sizeof(out->name) - 1);
                        cJSON *args = cJSON_GetObjectItem(fn, "arguments");
                        if (cJSON_IsString(args) && args->valuestring) {
                            size_t cur = strlen(out->arguments);
                            strncat(out->arguments, args->valuestring, sizeof(out->arguments) - 1 - cur);
                        }
                    }
                    if (idx >= *s->tool_call_count) *s->tool_call_count = idx + 1;
                }
            }
        }
        cJSON *finish = cJSON_GetObjectItem(choice, "finish_reason");
        if (cJSON_IsString(finish) && strcmp(finish->valuestring, "tool_calls") == 0)
            s->saw_tool_calls = true;
    }
    cJSON_Delete(root);
}

/* Keep-alive: one cached esp_http_client per purpose. The event handler is
 * bound at init, so each purpose has its own static user-data slot that the
 * caller fills before the request (handlers dereference it). */
#define PURPOSE_CHAT 0
#define PURPOSE_TTS 1
static esp_err_t grow_event_handler(esp_http_client_event_t *evt); /* defined below */
static void *s_slot_chat = NULL;
static void *s_slot_tts = NULL;
static esp_http_client_handle_t s_cli[PURPOSE_TTS + 1] = {NULL, NULL};

static esp_err_t stream_event_handler(esp_http_client_event_t *evt) {
    stream_ctx_t *s = *(stream_ctx_t **)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        for (int i = 0; i < evt->data_len; i++) {
            char c = ((const char *)evt->data)[i];
            if (c == '\n') {
                s->line_buf[s->line_len] = '\0';
                stream_handle_data_line(s, s->line_buf);
                s->line_len = 0;
            } else if (s->line_len < sizeof(s->line_buf) - 1) {
                s->line_buf[s->line_len++] = c;
            }
        }
    }
    return ESP_OK;
}

/* Returns a cached client for the purpose (creating it on first use) or NULL. */
static esp_http_client_handle_t shared_get(int purpose, const char *url) {
    if (s_cli[purpose]) {
        esp_http_client_set_url(s_cli[purpose], url);
        return s_cli[purpose];
    }
    elbola_config_t cfg;
    config_store_get(&cfg);
    esp_http_client_config_t client_cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .event_handler = purpose == PURPOSE_CHAT ? stream_event_handler : grow_event_handler,
        .user_data = purpose == PURPOSE_CHAT ? &s_slot_chat : &s_slot_tts,
        .timeout_ms = 120000,
        .buffer_size_tx = 4096,
        .buffer_size = 16384,
    };
    if (is_https(url)) {
        /* Pinned chain: leaf + ZeroSSL + Sectigo R46 + USERTrust root. */
        client_cfg.cert_pem = SERVER_CA_PEM;
        client_cfg.cert_len = SERVER_CA_LEN;
    }
    s_cli[purpose] = esp_http_client_init(&client_cfg);
    return s_cli[purpose];
}

static void shared_reset(int purpose) {
    if (!s_cli[purpose]) return;
    esp_http_client_cleanup(s_cli[purpose]);
    s_cli[purpose] = NULL;
}

static esp_err_t post_json_purpose(int purpose, const char *url, const char *body, void *user_data) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    if (purpose == PURPOSE_CHAT) s_slot_chat = user_data; else s_slot_tts = user_data;
    esp_http_client_handle_t client = shared_get(purpose, url);
    if (!client) return ESP_FAIL;
    ESP_LOGI(TAG, "api_key len=%d endpoint=%s", (int)strlen(cfg.api_key), url);
    char auth[160];
    snprintf(auth, sizeof(auth), "Bearer %s", cfg.api_key);
    esp_http_client_set_header(client, "Authorization", auth);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "User-Agent", "ElBola/1.0");
    esp_http_client_set_post_field(client, body, strlen(body));
    ESP_LOGI(TAG, "POST %s (%d bytes)...", url, (int)strlen(body));
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "POST %s -> err=%s status=%d", url, esp_err_to_name(err), status);
    if (err != ESP_OK || status < 200 || status >= 300) {
        /* Broken connection: drop it so the next call re-handshakes. */
        shared_reset(purpose);
        ESP_LOGW(TAG, "POST %s -> err=%s status=%d", url, esp_err_to_name(err), status);
        return ESP_FAIL;
    }
    return ESP_OK; /* keep-alive: connection stays open for the next call */
}

static esp_err_t post_json(const char *url, const char *body, http_event_handle_cb handler, void *user_data) {
    (void)handler;
    return post_json_purpose(PURPOSE_CHAT, url, body, user_data);
}

esp_err_t llm_chat_stream(const char *request_body, const llm_stream_cb_t *cb, void *ctx,
                          char *content_out, size_t content_out_len,
                          llm_tool_call_t *tool_calls, int *tool_call_count) {
    char url[192];
    build_url(url, sizeof(url), "/v1/chat/completions");
    stream_ctx_t *s = calloc(1, sizeof(stream_ctx_t));
    if (!s) return ESP_ERR_NO_MEM;
    s->cb = cb;
    s->ctx = ctx;
    s->content_out = content_out;
    s->content_out_len = content_out_len;
    if (content_out && content_out_len) content_out[0] = '\0';
    s->tool_calls = tool_calls;
    s->tool_call_count = tool_call_count;
    if (tool_call_count) *tool_call_count = 0;
    esp_err_t err = post_json(url, request_body, stream_event_handler, s);
    free(s);
    if (err != ESP_OK) {
        if (cb && cb->on_error) cb->on_error("Error de connexio amb el LLM", ctx);
        return err;
    }
    if (cb && cb->on_done) cb->on_done(ctx);
    return ESP_OK;
}

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
} grow_buf_t;

static esp_err_t grow_event_handler(esp_http_client_event_t *evt) {
    grow_buf_t *g = *(grow_buf_t **)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value) {
        ESP_LOGI(TAG, "hdr: %s: %s", evt->header_key, evt->header_value);
    } else if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        if (g->len + evt->data_len > g->cap) {
            size_t ncap = g->cap ? g->cap * 2 : 8192;
            while (ncap < g->len + evt->data_len) ncap *= 2;
            /* PSRAM: TTS clips are hundreds of KB; internal realloc would
             * fragment the heap and fail (dropped sentences = cut audio). */
            uint8_t *nb = heap_caps_realloc(g->buf, ncap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!nb) { ESP_LOGW(TAG, "grow: realloc fallit a %u -> %u", (unsigned)g->len, (unsigned)ncap); return ESP_ERR_NO_MEM; }
            g->buf = nb;
            g->cap = ncap;
        }
        memcpy(g->buf + g->len, evt->data, evt->data_len);
        g->len += evt->data_len;
        ESP_LOGI(TAG, "grow: + %d bytes (total %u)", evt->data_len, (unsigned)g->len);
    } else if (evt->event_id == HTTP_EVENT_ON_FINISH) {
        ESP_LOGI(TAG, "grow: FINISH total=%u", (unsigned)g->len);
    } else if (evt->event_id == HTTP_EVENT_DISCONNECTED) {
        ESP_LOGW(TAG, "grow: DISCONNECTED total=%u", (unsigned)g->len);
    }
    return ESP_OK;
}

/* One TTS request: synthesizes `text` and appends the PCM to g (g.len keeps
 * accumulating across calls, used by llm_tts_multi for chunked long texts). */
static esp_err_t tts_request(const char *text, const char *voice, grow_buf_t *g) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    char url[192];
    build_url(url, sizeof(url), "/v1/audio/speech");
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "model", "tts-1");
    cJSON_AddStringToObject(body, "input", text);
    cJSON_AddStringToObject(body, "voice", voice ? voice : cfg.tts_voice);
    /* PCM at the device's native rate: no WAV header, no resampling. */
    cJSON_AddStringToObject(body, "response_format", "pcm");
    cJSON_AddNumberToObject(body, "sample_rate", 24000);
    /* OmniVoice diffusion steps: fewer = faster synthesis (web-configurable). */
    cJSON_AddNumberToObject(body, "num_step", cfg.tts_num_step > 0 ? cfg.tts_num_step : 8);
    char *json = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    size_t base = g->len; /* chunks appended so far (llm_tts_multi) */
    esp_err_t err = post_json_purpose(PURPOSE_TTS, url, json, &g);
    if (err != ESP_OK) {
        /* Keep-alive connections go stale on the server side: the first
         * request after an idle period can fail on a dead socket. Retry
         * once with a fresh connection, truncating back to `base` so a
         * partial clip is not duplicated. */
        ESP_LOGW(TAG, "tts: error (%s), reintentem amb connexió nova", esp_err_to_name(err));
        g->len = base;
        err = post_json_purpose(PURPOSE_TTS, url, json, &g);
    }
    free(json);
    ESP_LOGI(TAG, "tts: rebuts %u bytes (err=%s)", (unsigned)g->len, esp_err_to_name(err));
    if (err != ESP_OK) {
        if (g->buf && g->len > 0) ESP_LOGW(TAG, "tts error body: %.*s", (int)(g->len < 300 ? g->len : 300), (char *)g->buf);
        return err;
    }
    return ESP_OK;
}

esp_err_t llm_tts(const char *text, const char *voice, uint8_t **wav_out, size_t *wav_len) {
    grow_buf_t g = {0};
    esp_err_t err = tts_request(text, voice, &g);
    if (err != ESP_OK) { free(g.buf); return err; }
    *wav_out = g.buf;
    *wav_len = g.len;
    return ESP_OK;
}

/* Long texts are synthesized in sentence-sized chunks and the PCM is appended
 * into one buffer: a single request with a whole paragraph overloads the TTS
 * endpoint (truncated/garbled audio), while short chunks always succeed. */
esp_err_t llm_tts_multi(const char *text, const char *voice, uint8_t **wav_out, size_t *wav_len) {
    if (!text || !*text) return ESP_ERR_INVALID_ARG;
    grow_buf_t g = {0};
    esp_err_t err = ESP_OK;
    const char *p = text;
    while (*p) {
        /* End of chunk: sentence punctuation, or hard limit at 240 chars. */
        size_t n = 0;
        bool ended = false;
        while (p[n] && n < 240) {
            char c = p[n];
            if ((c == '.' || c == '!' || c == '?' || c == '\n') && n > 1) { ended = true; break; }
            if ((c == ',' || c == ':' || c == ';') && n >= 60) { ended = true; break; }
            n++;
        }
        if (p[n] == '\0' && !ended) ended = true; /* tail */
        char chunk[256];
        size_t clen = n < sizeof(chunk) - 1 ? n : sizeof(chunk) - 1;
        memcpy(chunk, p, clen);
        chunk[clen] = '\0';
        /* Trim leading whitespace of the chunk. */
        char *c0 = chunk;
        while (*c0 == ' ' || *c0 == '\n') c0++;
        if (*c0) {
            err = tts_request(c0, voice, &g);
            if (err != ESP_OK) break;
        }
        p += n;
    }
    free(g.buf);
    if (err != ESP_OK || !g.len) return err != ESP_OK ? err : ESP_FAIL;
    *wav_out = g.buf;
    *wav_len = g.len;
    return ESP_OK;
}

typedef struct {
    char boundary[48];
    const uint8_t *audio;
    size_t audio_len;
    const char *filename;
    const char *language;
    char text_out[2048];
    size_t text_len;
} stt_ctx_t;

static esp_err_t stt_event_handler(esp_http_client_event_t *evt) {
    stt_ctx_t *s = (stt_ctx_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        size_t room = sizeof(s->text_out) - 1 - s->text_len;
        size_t n = evt->data_len < room ? (size_t)evt->data_len : room;
        memcpy(s->text_out + s->text_len, evt->data, n);
        s->text_len += n;
        s->text_out[s->text_len] = '\0';
    }
    return ESP_OK;
}

esp_err_t llm_transcribe(const uint8_t *audio, size_t audio_len, const char *filename,
                         const char *language, char *text_out, size_t text_out_len) {
    elbola_config_t cfg;
    config_store_get(&cfg);
    char url[192];
    build_url(url, sizeof(url), "/v1/audio/transcriptions");
    stt_ctx_t s = {0};
    snprintf(s.boundary, sizeof(s.boundary), "----ElBolaSTT%08lx", (unsigned long)esp_random());
    s.audio = audio;
    s.audio_len = audio_len;
    s.filename = filename ? filename : "audio.wav";
    s.language = language ? language : cfg.stt_language;
    esp_http_client_config_t client_cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .event_handler = stt_event_handler,
        .user_data = &s,
        .timeout_ms = 25000, /* fail fast so the user gets feedback */
        .buffer_size_tx = 1024,
        .buffer_size = 4096,
    };
    if (is_https(url)) {
        client_cfg.cert_pem = SERVER_CA_PEM;
        client_cfg.cert_len = SERVER_CA_LEN;
        client_cfg.tls_version = ESP_HTTP_CLIENT_TLS_VER_TLS_1_2; /* serveria only accepts TLS 1.2 */
    }
    esp_http_client_handle_t client = esp_http_client_init(&client_cfg);
    if (!client) return ESP_FAIL;
    char ctype[96];
    snprintf(ctype, sizeof(ctype), "multipart/form-data; boundary=%s", s.boundary);
    char auth[160];
    snprintf(auth, sizeof(auth), "Bearer %s", cfg.api_key);
    esp_http_client_set_header(client, "Authorization", auth);
    esp_http_client_set_header(client, "Content-Type", ctype);
    char head[512];
    int head_len = snprintf(head, sizeof(head),
        "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\nContent-Type: audio/wav\r\n\r\n",
        s.boundary, s.filename);
    char tail[640];
    int tail_len = snprintf(tail, sizeof(tail),
        "\r\n--%s\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n%s\r\n"
        "--%s\r\nContent-Disposition: form-data; name=\"language\"\r\n\r\n%s\r\n"
        "--%s\r\nContent-Disposition: form-data; name=\"prompt\"\r\n\r\n"
        "Transcripció en català estàndard amb puntuació correcta.\r\n"
        "--%s--\r\n",
        s.boundary, cfg.stt_model, s.boundary, s.language, s.boundary, s.boundary);
    /* Must open the connection before writing the body. */
    esp_err_t err = esp_http_client_open(client, head_len + audio_len + tail_len);
    ESP_LOGI("stt", "open err=%s", esp_err_to_name(err));
    if (err != ESP_OK) { esp_http_client_cleanup(client); return ESP_FAIL; }
    int w1 = esp_http_client_write(client, head, head_len);
    int w2 = esp_http_client_write(client, (const char *)audio, audio_len);
    int w3 = esp_http_client_write(client, tail, tail_len);
    ESP_LOGI("stt", "writes head=%d audio=%d tail=%d (audio_len=%u)", w1, w2, w3, (unsigned)audio_len);
    if (w1 < 0 || w2 < 0 || w3 < 0) {
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }
    err = esp_http_client_fetch_headers(client);
    ESP_LOGI("stt", "fetch_headers err=%s", esp_err_to_name(err));
    /* fetch_headers may report ERROR (e.g. chunked/close-delimited
     * responses) while headers were received; always drain the body. */
    {
        char rbuf[1024];
        int n;
        while ((n = esp_http_client_read(client, rbuf, sizeof(rbuf))) > 0) { /* body via event handler */ }
        ESP_LOGI("stt", "read done, text_len=%u", (unsigned)s.text_len);
    }
    int status = esp_http_client_get_status_code(client);
    ESP_LOGI("stt", "status=%d", status);
    esp_http_client_cleanup(client);
    /* fetch_headers may report ERROR for chunked/close-delimited
     * responses even when the body was fully received: trust status. */
    if (status < 200 || status >= 300) return ESP_FAIL;
    cJSON *root = cJSON_Parse(s.text_out);
    if (!root) return ESP_FAIL;
    cJSON *text = cJSON_GetObjectItem(root, "text");
    if (cJSON_IsString(text) && text->valuestring) {
        strncpy(text_out, text->valuestring, text_out_len - 1);
        text_out[text_out_len - 1] = '\0';
    } else {
        text_out[0] = '\0';
    }
    cJSON_Delete(root);
    return ESP_OK;
}

esp_err_t llm_health(bool *ok) {
    if (ok) *ok = false;
    elbola_config_t cfg;
    config_store_get(&cfg);
    char url[192];
    build_url(url, sizeof(url), "/health");
    esp_http_client_config_t client_cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 10000,
        .buffer_size_tx = 1024,
        .buffer_size = 4096,
    };
    if (is_https(url)) {
        client_cfg.cert_pem = SERVER_CA_PEM;
        client_cfg.cert_len = SERVER_CA_LEN;
        client_cfg.tls_version = ESP_HTTP_CLIENT_TLS_VER_TLS_1_2; /* serveria only accepts TLS 1.2 */
    }
    esp_http_client_handle_t client = esp_http_client_init(&client_cfg);
    if (!client) return ESP_FAIL;
    char auth[160];
    snprintf(auth, sizeof(auth), "Bearer %s", cfg.api_key);
    esp_http_client_set_header(client, "Authorization", auth);
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (ok) *ok = (err == ESP_OK && status >= 200 && status < 300);
    return err;
}
