#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "cJSON.h"

#define LLM_MAX_TOOL_CALLS 4
#define LLM_TOOL_NAME_LEN 64
#define LLM_TOOL_ARGS_LEN 1024
#define LLM_TOOL_ID_LEN 64

typedef struct {
    char id[LLM_TOOL_ID_LEN];
    char name[LLM_TOOL_NAME_LEN];
    char arguments[LLM_TOOL_ARGS_LEN];
} llm_tool_call_t;

typedef struct {
    void (*on_token)(const char *token, void *ctx);
    void (*on_done)(void *ctx);
    void (*on_error)(const char *msg, void *ctx);
} llm_stream_cb_t;

/* Streams a chat completion. The request body is a complete JSON document
 * (built by the caller). Tool calls, if any, are returned in tool_calls. */
esp_err_t llm_chat_stream(const char *request_body, const llm_stream_cb_t *cb, void *ctx,
                          char *content_out, size_t content_out_len,
                          llm_tool_call_t *tool_calls, int *tool_call_count);

/* Transcribes audio (WAV/MP3 bytes) with language hint (e.g. "ca"). */
esp_err_t llm_transcribe(const uint8_t *audio, size_t audio_len, const char *filename,
                         const char *language, char *text_out, size_t text_out_len);

/* Synthesizes speech; returns WAV bytes in a malloc'd buffer (caller frees). */
esp_err_t llm_tts(const char *text, const char *voice, uint8_t **wav_out, size_t *wav_len);

/* Long texts: synthesizes in sentence chunks and concatenates the PCM into a
 * single buffer (caller frees). Avoids overloaded whole-paragraph requests. */
esp_err_t llm_tts_multi(const char *text, const char *voice, uint8_t **wav_out, size_t *wav_len);

esp_err_t llm_health(bool *ok);
