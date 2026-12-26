#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

/* One voice turn, shared by the HTTP handler and the touch button:
 * record (with AEC) -> STT (Catalan) -> chat (same session as web) ->
 * TTS -> play through the speaker. */
typedef struct {
    char transcript[2048];
    char *reply; /* malloc'd, caller frees */
    char session_id[24];
} voice_turn_result_t;

/* duration_ms: fixed window (vad_mode=false) or max wait (vad_mode=true:
 * stops on 800 ms of silence after speech, or on a second tap). */
esp_err_t voice_turn_run(const char *session_id, uint32_t duration_ms, bool vad_mode,
                         voice_turn_result_t *out);

/* Sentence-pipelined LLM+TTS for an already-transcribed user text (also used
 * by the /api/voice/pipeline test endpoint). session_out receives the id. */
esp_err_t voice_turn_pipeline(const char *user_text, const char *session_id,
                              char *session_out, size_t session_out_len, char **reply_out);

/* Last LLM reply text received by a voice turn ("" if none yet). Used by the
 * web Debug panel to replay it through the device speaker via TTS. */
const char *voice_turn_last_reply(void);
