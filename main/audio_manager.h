#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

/* ES8311 full-duplex audio (I2S 24 kHz, mono, 16-bit) for the jarvis-ball.
 * Playback is barge-in aware: while speaking, the mic is sampled and loud
 * sustained energy stops playback. This is an energy-based echo guard;
 * full AEC (esp-sr AFE) is a later refinement. */
esp_err_t audio_manager_init(void);
bool audio_manager_is_ready(void);
bool audio_manager_is_speaking(void);
bool audio_manager_is_recording(void);
/* True when playback was stopped by the user's voice (barge-in). */
bool audio_manager_bargein_triggered(void);
void audio_manager_clear_bargein(void);
/* True when the last play_pcm ended early (user stop button or barge-in):
 * the sentence pipeline uses it to drop the rest of the reply. */
bool audio_manager_playback_cut(void);
int audio_manager_mic_level(void);

/* Plays a WAV buffer (any PCM rate/channels; resampled to 24 kHz mono).
 * Blocks until done or interrupted by audio_manager_stop_playback(). */
esp_err_t audio_manager_play_wav(const uint8_t *wav, size_t len);
/* Raw 24 kHz mono int16 (TTS pcm): no parsing/resampling. */
esp_err_t audio_manager_play_pcm(const uint8_t *pcm, size_t len);

/* Sentence pipeline: while hold is set, play_pcm keeps I2S/PA alive between
 * clips (back-to-back speech, no per-sentence gap/pop). Call idle() after
 * the last clip to power down again. */
void audio_manager_set_hold(bool hold);
void audio_manager_idle(void);

/* Records up to duration_ms (clamped 1..30 s). With early_stop, stops
 * after 1200 ms of silence once speech was detected. Returns a malloc'd
 * WAV (24 kHz mono 16-bit); caller frees. */
esp_err_t audio_manager_record_wav(uint8_t **wav_out, size_t *wav_len, uint32_t duration_ms, bool early_stop);

/* VAD record: stops on silence after speech, on
 * audio_manager_request_stop() (second tap), or at max_ms. */
esp_err_t audio_manager_record_until_silence(uint8_t **wav_out, size_t *wav_len, uint32_t max_ms);

/* Stops an in-progress recording (and playback). */
void audio_manager_request_stop(void);

/* Cancels an in-progress recording (record returns ESP_ERR_INVALID_STATE). */
void audio_manager_request_cancel(void);

/* Toggle the adaptive echo canceller (default on). Off for echo tests. */
void audio_manager_set_aec_enabled(bool enabled);
bool audio_manager_aec_enabled(void);

void audio_manager_stop_playback(void);
