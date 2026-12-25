#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

typedef struct {
    void (*on_token)(const char *token, void *ctx);
    void (*on_done)(void *ctx);
    void (*on_error)(const char *msg, void *ctx);
} conversation_cb_t;

/* Sends a user message in a session (creates one if id is NULL/empty),
 * runs the LLM with tool-calling, stores the exchange and streams tokens.
 * On success, out_session_id holds the session used. */
esp_err_t conversation_send(const char *session_id, const char *message, const char *source,
                            const conversation_cb_t *cb, void *ctx, char *out_session_id, size_t out_len);
