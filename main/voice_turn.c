#include "voice_turn.h"
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "cJSON.h"
#include "audio_manager.h"
#include "llm_client.h"
#include "conversation.h"
#include "display_manager.h"
#include "sd_manager.h"

static const char *TAG = "voice_turn";

typedef struct {
    char *reply;
    size_t len;
    size_t cap;
} collect_t;

static void collect_token(const char *token, void *ctx_) {
    collect_t *c = (collect_t *)ctx_;
    if (!token || !c->reply) return;
    size_t n = strlen(token);
    if (c->len + n < c->cap) {
        memcpy(c->reply + c->len, token, n);
        c->len += n;
        c->reply[c->len] = '\0';
    }
}

esp_err_t voice_turn_run(const char *session_id, uint32_t duration_ms, bool vad_mode,
                         voice_turn_result_t *out) {
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (!audio_manager_is_ready()) return ESP_ERR_INVALID_STATE;

    ESP_LOGI(TAG, "gravant (%s, fins %u ms)...", vad_mode ? "VAD" : "fix", (unsigned)duration_ms);
    display_manager_set_face(FACE_LISTENING);
    display_manager_set_recording(true);
    uint8_t *wav = NULL;
    size_t wav_len = 0;
    esp_err_t err = vad_mode
        ? audio_manager_record_until_silence(&wav, &wav_len, duration_ms)
        : audio_manager_record_wav(&wav, &wav_len, duration_ms, false);
    display_manager_set_recording(false);
    if (err != ESP_OK) return err;
    ESP_LOGI(TAG, "gravat %u bytes, transcrivint...", (unsigned)wav_len);
    err = llm_transcribe(wav, wav_len, "mic.wav", "ca", out->transcript, sizeof(out->transcript));
    free(wav);
    if (err != ESP_OK || !*out->transcript) {
        sd_log("veu: STT fallit (err=%s)", esp_err_to_name(err));
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "transcrit STT: '%s'", out->transcript);
    sd_log("veu: '%s'", out->transcript);
    display_manager_show_toast(out->transcript);
    display_manager_set_text(out->transcript);

    collect_t collect = { .reply = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
                          .len = 0, .cap = 4096 };
    if (!collect.reply) return ESP_ERR_NO_MEM;
    collect.reply[0] = '\0';
    conversation_cb_t cb = { .on_token = collect_token, .on_done = NULL, .on_error = NULL };
    err = conversation_send(session_id, out->transcript, "veu", &cb, &collect,
                            out->session_id, sizeof(out->session_id));
    if (err != ESP_OK || !*collect.reply) {
        free(collect.reply);
        return ESP_FAIL;
    }
    out->reply = collect.reply;
    ESP_LOGI(TAG, "resposta='%s', sintetitzant TTS...", out->reply);
    uint8_t *reply_wav = NULL;
    size_t reply_len = 0;
    if (llm_tts(out->reply, NULL, &reply_wav, &reply_len) == ESP_OK) {
        display_manager_set_face(FACE_SPEAKING);
        audio_manager_play_wav(reply_wav, reply_len);
        free(reply_wav);
        display_manager_set_face(FACE_IDLE);
    }
    sd_log("veu resposta (%s): '%s'", out->session_id, out->reply);
    return ESP_OK;
}
