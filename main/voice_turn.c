#include "voice_turn.h"
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "cJSON.h"
#include "audio_manager.h"
#include "llm_client.h"
#include "conversation.h"
#include "display_manager.h"
#include "sd_manager.h"

static const char *TAG = "voice_turn";

/* Sentence pipeline: LLM tokens are split into sentences on the fly; a
 * speaker task synthesizes + plays each sentence while the LLM keeps
 * generating, so voice starts after the first sentence instead of after
 * the whole reply. */
typedef struct {
    char *reply;      /* full accumulated reply (out->reply) */
    size_t len, cap;
    QueueHandle_t q;  /* sentences (char*), NULL = end */
    char pend[512];   /* current incomplete sentence */
    size_t plen;
} stream_t;

/* Keep printable ASCII + Latin-1 accents (UTF-8 2-byte); drop emoji and
 * other bytes the TTS turns into noise. */
static void sanitize_text(char *s) {
    char *w = s;
    for (char *r = s; *r;) {
        unsigned char c = (unsigned char)*r;
        if (c >= 0x20 && c <= 0x7E) { *w++ = *r++; }
        else if ((c == 0xC3 || c == 0xC4 || c == 0xC5) && (unsigned char)r[1] >= 0x80) {
            *w++ = *r++; *w++ = *r++;
        } else { r++; }
    }
    *w = '\0';
}

static void stream_push_sentence(stream_t *s) {
    if (s->plen == 0 || !s->q) return;
    s->pend[s->plen] = '\0';
    sanitize_text(s->pend);
    /* Skip sentences that are empty after cleaning. */
    bool has_word = false;
    for (char *p = s->pend; *p; p++)
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')) { has_word = true; break; }
    s->plen = 0;
    if (!has_word) return;
    char *copy = strdup(s->pend);
    ESP_LOGI(TAG, "frase en cua: '%.48s'", s->pend);
    if (copy) xQueueSend(s->q, &copy, 0);
}

static void stream_token(const char *token, void *ctx_) {
    stream_t *s = (stream_t *)ctx_;
    static int n_tokens = 0;
    n_tokens++;
    if (n_tokens % 10 == 1) ESP_LOGI(TAG, "stream_token #%d: '%.24s' plen=%u len=%u", n_tokens, token ? token : "(null)", (unsigned)s->plen, (unsigned)s->len);
    if (!token || !s->reply) return;
    size_t n = strlen(token);
    if (s->len + n < s->cap) {
        memcpy(s->reply + s->len, token, n);
        s->len += n;
        s->reply[s->len] = '\0';
    }
    for (size_t i = 0; i < n; i++) {
        if (s->plen < sizeof(s->pend) - 1) s->pend[s->plen++] = token[i];
        char c = token[i];
        if (c == '.' || c == '!' || c == '?' || c == '\n') stream_push_sentence(s);
        /* Long sentences: cut at commas/colons/spaces past ~64 chars so the
         * first audio starts sooner. */
        else if ((c == ',' || c == ':' || c == ' ') && s->plen >= 64) stream_push_sentence(s);
    }
}

typedef struct {
    QueueHandle_t q;
    SemaphoreHandle_t done;
} speak_ctx_t;

static void speaker_task(void *arg) {
    speak_ctx_t *p = (speak_ctx_t *)arg;
    for (;;) {
        char *s = NULL;
        if (xQueueReceive(p->q, &s, portMAX_DELAY) != pdTRUE) continue;
        if (!s) break; /* sentinel: end of reply */
        uint8_t *wav = NULL;
        size_t wav_len = 0;
        display_manager_set_phase("RX");
        if (llm_tts(s, NULL, &wav, &wav_len) == ESP_OK && wav) {
            display_manager_set_face(FACE_SPEAKING);
            display_manager_set_phase("TTS");
            audio_manager_play_pcm(wav, wav_len);
            free(wav);
        } else {
            ESP_LOGW(TAG, "TTS de frase fallit");
        }
        free(s);
        /* User interrupted with their voice: drop the rest of the reply. */
        if (audio_manager_bargein_triggered()) {
            ESP_LOGI(TAG, "Barge-in: es descarta la resta de la resposta");
            xQueueReset(p->q);
            break;
        }
    }
    display_manager_set_face(FACE_IDLE);
    display_manager_set_phase("IDLE");
    xSemaphoreGive(p->done);
    vTaskDelete(NULL);
}

esp_err_t voice_turn_run(const char *session_id, uint32_t duration_ms, bool vad_mode,
                         voice_turn_result_t *out) {
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (!audio_manager_is_ready()) return ESP_ERR_INVALID_STATE;

    ESP_LOGI(TAG, "gravant (%s, fins %u ms)...", vad_mode ? "VAD" : "fix", (unsigned)duration_ms);
    display_manager_set_face(FACE_LISTENING);
    display_manager_set_recording(true);
    display_manager_set_phase("HEAR");
    uint8_t *wav = NULL;
    size_t wav_len = 0;
    esp_err_t err = vad_mode
        ? audio_manager_record_until_silence(&wav, &wav_len, duration_ms)
        : audio_manager_record_wav(&wav, &wav_len, duration_ms, false);
    display_manager_set_recording(false);
    if (err != ESP_OK) { display_manager_set_phase("IDLE"); return err; }
    ESP_LOGI(TAG, "gravat %u bytes, transcrivint...", (unsigned)wav_len);
    display_manager_set_phase("STT");
    err = llm_transcribe(wav, wav_len, "mic.wav", "ca", out->transcript, sizeof(out->transcript));
    free(wav);
    if (err != ESP_OK || !*out->transcript) {
        sd_log("veu: STT fallit o buit (err=%s)", esp_err_to_name(err));
        /* Give feedback instead of a silent return to IDLE. */
        display_manager_set_face(FACE_SAD);
        display_manager_show_toast("No t'he entès, torna-ho a dir");
        vTaskDelay(pdMS_TO_TICKS(1500));
        display_manager_set_face(FACE_IDLE);
        display_manager_set_phase("IDLE");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "transcrit STT: '%s'", out->transcript);
    sd_log("veu: '%s'", out->transcript);
    display_manager_show_toast(out->transcript);
    display_manager_set_text(out->transcript);

    return voice_turn_pipeline(out->transcript, session_id, out->session_id,
                               sizeof(out->session_id), &out->reply);
}

esp_err_t voice_turn_pipeline(const char *user_text, const char *session_id,
                              char *session_out, size_t session_out_len, char **reply_out) {
    if (!user_text || !*user_text) return ESP_ERR_INVALID_ARG;
    stream_t st = {0};
    st.reply = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!st.reply) return ESP_ERR_NO_MEM;
    st.cap = 4096;
    st.reply[0] = '\0';
    speak_ctx_t spk = {0};
    spk.q = xQueueCreate(8, sizeof(char *));
    spk.done = xSemaphoreCreateBinary();
    if (!spk.q || !spk.done) { free(st.reply); return ESP_ERR_NO_MEM; }
    st.q = spk.q;
    if (xTaskCreate(speaker_task, "speak", 8192, &spk, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Tasca de parla no creada");
        free(st.reply);
        return ESP_ERR_NO_MEM;
    }

    conversation_cb_t cb = { .on_token = stream_token, .on_done = NULL, .on_error = NULL };
    display_manager_set_face(FACE_THINKING);
    display_manager_set_phase("LLM");
    char sess_buf[24] = {0};
    esp_err_t err = conversation_send(session_id, user_text, "veu", &cb, &st,
                                      session_out ? session_out : sess_buf,
                                      session_out_len ? session_out_len : sizeof(sess_buf));
    ESP_LOGI(TAG, "pipeline: conversation_send err=%s len=%u", esp_err_to_name(err), (unsigned)st.len);
    /* Flush any trailing sentence and stop the speaker. */
    stream_push_sentence(&st);
    char *end_marker = NULL;
    xQueueSend(spk.q, &end_marker, portMAX_DELAY);

    if (err == ESP_OK && st.len > 0) {
        sd_log("veu resposta (%s): '%s'", session_out ? session_out : "?", st.reply);
        if (reply_out) *reply_out = strdup(st.reply);
    } else {
        free(st.reply);
    }
    /* Wait for the speaker to drain (bounded so a stuck TTS cannot hang). */
    xSemaphoreTake(spk.done, pdMS_TO_TICKS(120000));
    vQueueDelete(spk.q);
    vSemaphoreDelete(spk.done);
    if (err != ESP_OK || st.len == 0) { display_manager_set_phase("IDLE"); return ESP_FAIL; }
    return ESP_OK;
}
