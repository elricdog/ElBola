#pragma once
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

esp_err_t voice_turn_run(const char *session_id, uint32_t duration_ms,
                         voice_turn_result_t *out);
