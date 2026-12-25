#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#define SESSION_MAX_MESSAGES 40
#define SESSION_CONTENT_LEN 2048

typedef struct {
    char role[16];       /* user | assistant | tool | system */
    char content[SESSION_CONTENT_LEN];
    char source[16];     /* web | voice */
    int64_t ts;
} session_message_t;

typedef struct {
    char id[24];
    char title[80];
    int64_t created;
    int64_t updated;
    session_message_t messages[SESSION_MAX_MESSAGES];
    int message_count;
} chat_session_t;

esp_err_t session_store_init(void);
/* Creates a session and returns its id. */
esp_err_t session_store_create_id(char *out_id, size_t out_len);
esp_err_t session_store_create_id_pref(const char *preferred, char *out_id, size_t out_len);
/* Returns a heap copy of the session (caller frees). */
esp_err_t session_store_get_alloc(const char *id, chat_session_t **out);
esp_err_t session_store_append(const char *id, const char *role, const char *content, const char *source);
esp_err_t session_store_delete(const char *id);
/* Renames a session. */
esp_err_t session_store_set_title(const char *id, const char *title);
esp_err_t session_store_list_json(char *buf, size_t len);
