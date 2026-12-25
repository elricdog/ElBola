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
