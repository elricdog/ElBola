#include "session_store.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_spiffs.h"
#include "cJSON.h"

static const char *TAG = "session_store";
#define SESSIONS_PATH "/webdata/sessions.json"
#define MAX_SESSIONS 16

static int64_t now_s(void) { return esp_timer_get_time() / 1000000LL; }

static void make_id(char *out, size_t len) {
    snprintf(out, len, "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
}

static int find_index(chat_session_t *sessions, int count, const char *id) {
    for (int i = 0; i < count; i++)
        if (strcmp(sessions[i].id, id) == 0) return i;
    return -1;
}

static esp_err_t save_sessions(chat_session_t *sessions, int count) {
    cJSON *root = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        cJSON *s = cJSON_CreateObject();
        cJSON_AddStringToObject(s, "id", sessions[i].id);
        cJSON_AddStringToObject(s, "title", sessions[i].title);
        cJSON_AddNumberToObject(s, "created", (double)sessions[i].created);
        cJSON_AddNumberToObject(s, "updated", (double)sessions[i].updated);
        cJSON *msgs = cJSON_CreateArray();
        for (int m = 0; m < sessions[i].message_count; m++) {
            cJSON *msg = cJSON_CreateObject();
            cJSON_AddStringToObject(msg, "role", sessions[i].messages[m].role);
            cJSON_AddStringToObject(msg, "content", sessions[i].messages[m].content);
            cJSON_AddStringToObject(msg, "source", sessions[i].messages[m].source);
            cJSON_AddNumberToObject(msg, "ts", (double)sessions[i].messages[m].ts);
            cJSON_AddItemToArray(msgs, msg);
        }
        cJSON_AddItemToObject(s, "messages", msgs);
        cJSON_AddItemToArray(root, s);
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    FILE *f = fopen(SESSIONS_PATH, "w");
    if (!f) { free(json); ESP_LOGW(TAG, "No es pot escriure %s", SESSIONS_PATH); return ESP_FAIL; }
    fwrite(json, 1, strlen(json), f);
    fclose(f);
    free(json);
    return ESP_OK;
}

/* Loads all sessions into a malloc'd array (caller frees). Returns count or -1. */
static int load_sessions(chat_session_t **out) {
    *out = NULL;
    FILE *f = fopen(SESSIONS_PATH, "r");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 262144) { fclose(f); return 0; }
    char *buf = malloc(size + 1);
    if (!buf) { fclose(f); return -1; }
    fread(buf, 1, size, f);
    buf[size] = '\0';
    fclose(f);
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!cJSON_IsArray(root)) { if (root) cJSON_Delete(root); return 0; }
    int n = cJSON_GetArraySize(root);
    if (n > MAX_SESSIONS) n = MAX_SESSIONS;
    chat_session_t *sessions = calloc(n ? n : 1, sizeof(chat_session_t));
    if (!sessions) { cJSON_Delete(root); return -1; }
    int count = 0;
    for (int i = 0; i < n; i++) {
        cJSON *s = cJSON_GetArrayItem(root, i);
        chat_session_t *o = &sessions[count];
        cJSON *id = cJSON_GetObjectItem(s, "id");
        if (!cJSON_IsString(id) || !id->valuestring) continue;
        strncpy(o->id, id->valuestring, sizeof(o->id) - 1);
        cJSON *title = cJSON_GetObjectItem(s, "title");
        if (cJSON_IsString(title)) strncpy(o->title, title->valuestring, sizeof(o->title) - 1);
        cJSON *created = cJSON_GetObjectItem(s, "created");
        if (cJSON_IsNumber(created)) o->created = (int64_t)created->valuedouble;
        cJSON *updated = cJSON_GetObjectItem(s, "updated");
        if (cJSON_IsNumber(updated)) o->updated = (int64_t)updated->valuedouble;
        cJSON *msgs = cJSON_GetObjectItem(s, "messages");
        if (cJSON_IsArray(msgs)) {
            for (int m = 0; m < cJSON_GetArraySize(msgs) && o->message_count < SESSION_MAX_MESSAGES; m++) {
                cJSON *msg = cJSON_GetArrayItem(msgs, m);
                session_message_t *mm = &o->messages[o->message_count++];
                cJSON *r = cJSON_GetObjectItem(msg, "role");
                if (cJSON_IsString(r)) strncpy(mm->role, r->valuestring, sizeof(mm->role) - 1);
                cJSON *c = cJSON_GetObjectItem(msg, "content");
                if (cJSON_IsString(c)) strncpy(mm->content, c->valuestring, sizeof(mm->content) - 1);
                cJSON *src = cJSON_GetObjectItem(msg, "source");
                if (cJSON_IsString(src)) strncpy(mm->source, src->valuestring, sizeof(mm->source) - 1);
                cJSON *ts = cJSON_GetObjectItem(msg, "ts");
                if (cJSON_IsNumber(ts)) mm->ts = (int64_t)ts->valuedouble;
            }
        }
        count++;
    }
    cJSON_Delete(root);
    *out = sessions;
    return count;
}

esp_err_t session_store_init(void) {
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/webdata",
        .partition_label = "webdata",
        .max_files = 8,
        .format_if_mount_failed = true,
    };
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) { ESP_LOGW(TAG, "SPIFFS webdata no disponible: %s", esp_err_to_name(err)); return err; }
    chat_session_t *sessions = NULL;
    int count = load_sessions(&sessions);
    ESP_LOGI(TAG, "%d sessions carregades", count < 0 ? 0 : count);
    free(sessions);
    return ESP_OK;
}

esp_err_t session_store_create_id_pref(const char *preferred, char *out_id, size_t out_len) {
    chat_session_t *sessions = NULL;
    int count = load_sessions(&sessions);
    if (count < 0) return ESP_FAIL;
    if (preferred && *preferred && find_index(sessions, count, preferred) >= 0) {
        if (out_id && out_len) strncpy(out_id, preferred, out_len - 1);
        free(sessions);
        return ESP_OK;
    }
    if (count >= MAX_SESSIONS) {
        /* Evict the oldest session to make room. */
        int oldest = 0;
        for (int i = 1; i < count; i++)
            if (sessions[i].updated < sessions[oldest].updated) oldest = i;
        for (int i = oldest; i < count - 1; i++) sessions[i] = sessions[i + 1];
        count--;
    }
    chat_session_t *grown = realloc(sessions, (count + 1) * sizeof(chat_session_t));
    if (!grown) { free(sessions); return ESP_ERR_NO_MEM; }
    sessions = grown;
    memset(&sessions[count], 0, sizeof(chat_session_t));
    if (preferred && *preferred) strncpy(sessions[count].id, preferred, sizeof(sessions[count].id) - 1);
    else make_id(sessions[count].id, sizeof(sessions[count].id));
    snprintf(sessions[count].title, sizeof(sessions[count].title), "Conversa %lld", (long long)now_s());
    sessions[count].created = sessions[count].updated = now_s();
    esp_err_t err = save_sessions(sessions, count + 1);
    if (out_id && out_len && err == ESP_OK) strncpy(out_id, sessions[count].id, out_len - 1);
    free(sessions);
    return err;
}

esp_err_t session_store_create_id(char *out_id, size_t out_len) {
    return session_store_create_id_pref(NULL, out_id, out_len);
}

esp_err_t session_store_get_alloc(const char *id, chat_session_t **out) {
    *out = NULL;
    chat_session_t *sessions = NULL;
    int count = load_sessions(&sessions);
    if (count < 0) return ESP_FAIL;
    int idx = find_index(sessions, count, id);
    if (idx < 0) { free(sessions); return ESP_ERR_NOT_FOUND; }
    chat_session_t *copy = malloc(sizeof(chat_session_t));
    if (!copy) { free(sessions); return ESP_ERR_NO_MEM; }
    *copy = sessions[idx];
    free(sessions);
    *out = copy;
    return ESP_OK;
}

esp_err_t session_store_append(const char *id, const char *role, const char *content, const char *source) {
    chat_session_t *sessions = NULL;
    int count = load_sessions(&sessions);
    if (count < 0) return ESP_FAIL;
    int idx = find_index(sessions, count, id);
    if (idx < 0) { free(sessions); return ESP_ERR_NOT_FOUND; }
    chat_session_t *s = &sessions[idx];
    if (s->message_count >= SESSION_MAX_MESSAGES) {
        memmove(&s->messages[0], &s->messages[1], sizeof(session_message_t) * (SESSION_MAX_MESSAGES - 1));
        s->message_count = SESSION_MAX_MESSAGES - 1;
    }
    session_message_t *m = &s->messages[s->message_count++];
    memset(m, 0, sizeof(*m));
    strncpy(m->role, role, sizeof(m->role) - 1);
    strncpy(m->content, content, sizeof(m->content) - 1);
    strncpy(m->source, source ? source : "web", sizeof(m->source) - 1);
    m->ts = now_s();
    s->updated = m->ts;
    if (strcmp(role, "user") == 0 && s->message_count == 1) {
        strncpy(s->title, content, 39);
        s->title[39] = '\0';
    }
    esp_err_t err = save_sessions(sessions, count);
    free(sessions);
    return err;
}

esp_err_t session_store_delete(const char *id) {
    chat_session_t *sessions = NULL;
    int count = load_sessions(&sessions);
    if (count < 0) return ESP_FAIL;
    int idx = find_index(sessions, count, id);
    if (idx < 0) { free(sessions); return ESP_ERR_NOT_FOUND; }
    for (int i = idx; i < count - 1; i++) sessions[i] = sessions[i + 1];
    esp_err_t err = save_sessions(sessions, count - 1);
    free(sessions);
    return err;
}

esp_err_t session_store_set_title(const char *id, const char *title) {
    if (!id || !title || !*title) return ESP_ERR_INVALID_ARG;
    chat_session_t *sessions = NULL;
    int count = load_sessions(&sessions);
    if (count < 0) return ESP_FAIL;
    int idx = find_index(sessions, count, id);
    if (idx < 0) { free(sessions); return ESP_ERR_NOT_FOUND; }
    strncpy(sessions[idx].title, title, sizeof(sessions[idx].title) - 1);
    sessions[idx].title[sizeof(sessions[idx].title) - 1] = '\0';
    esp_err_t err = save_sessions(sessions, count);
    free(sessions);
    return err;
}

esp_err_t session_store_list_json(char *buf, size_t len) {
    chat_session_t *sessions = NULL;
    int count = load_sessions(&sessions);
    if (count < 0) { snprintf(buf, len, "[]"); return ESP_FAIL; }
    cJSON *root = cJSON_CreateArray();
    for (int i = count - 1; i >= 0; i--) {
        cJSON *s = cJSON_CreateObject();
        cJSON_AddStringToObject(s, "id", sessions[i].id);
        cJSON_AddStringToObject(s, "title", sessions[i].title);
        cJSON_AddNumberToObject(s, "created", (double)sessions[i].created);
        cJSON_AddNumberToObject(s, "updated", (double)sessions[i].updated);
        cJSON_AddNumberToObject(s, "message_count", sessions[i].message_count);
        cJSON_AddItemToArray(root, s);
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    free(sessions);
    strncpy(buf, json, len - 1);
    buf[len - 1] = '\0';
    free(json);
    return ESP_OK;
}
