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
int audio_manager_mic_level(void);

/* Plays a WAV buffer (any PCM rate/channels; resampled to 24 kHz mono).
 * Blocks until done or interrupted by audio_manager_stop_playback(). */
esp_err_t audio_manager_play_wav(const uint8_t *wav, size_t len);

/* Records up to duration_ms (clamped 1..30 s), stopping early after
 * 800 ms of silence once speech was detected. Returns a malloc'd WAV
 * (24 kHz mono 16-bit); caller frees. */
esp_err_t audio_manager_record_wav(uint8_t **wav_out, size_t *wav_len, uint32_t duration_ms);

void audio_manager_stop_playback(void);
