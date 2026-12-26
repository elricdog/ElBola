#include "audio_manager.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8311_codec.h"
#include "board_config.h"

static const char *TAG = "audio";

static bool s_ready = false;
static bool s_speaking = false;
static volatile bool s_stop = false;
static volatile bool s_cancel = false;
static volatile int s_mic_level = 0;
static bool s_aec_enabled = true;
static volatile bool s_recording_active = false;
static volatile bool s_bargein = false; /* user interrupted playback with voice */
static bool s_hold = false; /* keep I2S/PA alive between back-to-back clips */
static volatile bool s_playback_cut = false; /* clip ended by user stop or barge-in */

bool audio_manager_bargein_triggered(void) { return s_bargein; }
void audio_manager_clear_bargein(void) { s_bargein = false; }
bool audio_manager_playback_cut(void) { return s_playback_cut; }
void audio_manager_set_hold(bool hold) { s_hold = hold; }
/* PA off + I2S idle: call after the last held clip of a sentence pipeline. */
static void audio_i2s_disable(void); /* defined below with the other helpers */
void audio_manager_idle(void) {
    gpio_set_level(AUDIO_CODEC_PA_PIN, 0);
    audio_i2s_disable();
}
static esp_codec_dev_handle_t s_dev = NULL;
static i2s_chan_handle_t s_tx = NULL, s_rx = NULL;
static bool s_i2s_enabled = false;

/* I2S stays disabled between uses: keeping the DMA running during BT
 * controller init triggers an interrupt-WDT panic in r_lld_core_init. */
static void audio_i2s_enable(void) {
    if (s_i2s_enabled || !s_tx) return;
    if (i2s_channel_enable(s_tx) == ESP_OK && i2s_channel_enable(s_rx) == ESP_OK)
        s_i2s_enabled = true;
}
static void audio_i2s_disable(void) {
    if (!s_i2s_enabled) return;
    i2s_channel_disable(s_tx);
    i2s_channel_disable(s_rx);
    s_i2s_enabled = false;
}

static int rms_of(const int16_t *samples, size_t n) {
    if (n == 0) return 0;
    uint64_t acc = 0;
    for (size_t i = 0; i < n; i++) {
        int32_t v = samples[i];
        acc += (uint64_t)(v * v);
    }
    return (int)sqrt((double)(acc / n));
}

esp_err_t audio_manager_init(void) {
    if (s_ready) return ESP_OK;
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
        .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .trans_queue_depth = 0,
        .flags = { .enable_internal_pullup = 1 },
    };
    i2c_master_bus_handle_t i2c_bus = NULL;
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &i2c_bus);
    if (err != ESP_OK) { ESP_LOGE(TAG, "I2C codec: %s", esp_err_to_name(err)); return err; }

    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0, .role = I2S_ROLE_MASTER,
        .dma_desc_num = 8, .dma_frame_num = 256, /* ~85 ms ring: 8x512 starved the TLS handshake (internal RAM) */
        .auto_clear_after_cb = true, .auto_clear_before_cb = false, .intr_priority = 0,
    };
    err = i2s_new_channel(&chan_cfg, &s_tx, &s_rx);
    if (err != ESP_OK) { ESP_LOGE(TAG, "i2s_new_channel: %s", esp_err_to_name(err)); return err; }

    i2s_std_config_t std_cfg = {
        .clk_cfg = { .sample_rate_hz = AUDIO_INPUT_SAMPLE_RATE,
                     .clk_src = I2S_CLK_SRC_DEFAULT,
                     .mclk_multiple = I2S_MCLK_MULTIPLE_256 },
        .slot_cfg = { .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
                      .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
                      .slot_mode = I2S_SLOT_MODE_STEREO,
                      .slot_mask = I2S_STD_SLOT_BOTH,
                      .ws_width = I2S_DATA_BIT_WIDTH_16BIT,
                      .ws_pol = false, .bit_shift = true },
        .gpio_cfg = { .mclk = AUDIO_I2S_GPIO_MCLK, .bclk = AUDIO_I2S_GPIO_BCLK,
                      .ws = AUDIO_I2S_GPIO_WS, .dout = AUDIO_I2S_GPIO_DOUT,
                      .din = AUDIO_I2S_GPIO_DIN,
                      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false } },
    };
    err = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (err == ESP_OK) err = i2s_channel_init_std_mode(s_rx, &std_cfg);
    if (err != ESP_OK) { ESP_LOGE(TAG, "i2s init std: %s", esp_err_to_name(err)); return err; }
    err = i2s_channel_enable(s_tx);
    if (err == ESP_OK) err = i2s_channel_enable(s_rx);
    if (err != ESP_OK) { ESP_LOGE(TAG, "i2s enable: %s", esp_err_to_name(err)); return err; }
    s_i2s_enabled = true;

    gpio_config_t pa_cfg = { .pin_bit_mask = 1ULL << AUDIO_CODEC_PA_PIN, .mode = GPIO_MODE_OUTPUT,
                             .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
                             .intr_type = GPIO_INTR_DISABLE };
    gpio_config(&pa_cfg);
    gpio_set_level(AUDIO_CODEC_PA_PIN, 0);

    audio_codec_i2c_cfg_t i2c_cfg = { .port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = i2c_bus };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    audio_codec_i2s_cfg_t i2s_cfg = { .port = I2S_NUM_0, .rx_handle = s_rx, .tx_handle = s_tx };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    if (!ctrl_if || !data_if || !gpio_if) { ESP_LOGE(TAG, "interfaces null"); return ESP_FAIL; }

    es8311_codec_cfg_t codec_cfg = {
        .ctrl_if = ctrl_if, .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin = AUDIO_CODEC_PA_PIN, .pa_reverted = false,
        .master_mode = false, .use_mclk = true,
        .hw_gain = { .pa_voltage = 5.0f, .codec_dac_voltage = 3.3f },
        .mclk_div = 256,
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&codec_cfg);
    if (!codec_if) { ESP_LOGE(TAG, "es8311_codec_new fallit"); return ESP_FAIL; }

    esp_codec_dev_cfg_t dev_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_IN_OUT, .codec_if = codec_if, .data_if = data_if };
    s_dev = esp_codec_dev_new(&dev_cfg);
    if (!s_dev) { ESP_LOGE(TAG, "esp_codec_dev_new fallit"); return ESP_FAIL; }

    /* Stereo capture: left = mic, right = DAC reference (no_dac_ref=false
     * by default). The reference feeds the adaptive echo canceller. */
    esp_codec_dev_sample_info_t fs = { .bits_per_sample = 16, .channel = 2, .channel_mask = 0,
                                       .sample_rate = AUDIO_INPUT_SAMPLE_RATE, .mclk_multiple = 0 };
    if (esp_codec_dev_open(s_dev, &fs) != ESP_CODEC_DEV_OK) { ESP_LOGE(TAG, "esp_codec_dev_open fallit"); return ESP_FAIL; }
    esp_codec_dev_set_in_gain(s_dev, 30.0f);
    esp_codec_dev_set_out_vol(s_dev, 80);
    audio_i2s_disable(); /* keep DMA idle until first play/record */
    s_ready = true;
    ESP_LOGI(TAG, "ES8311 llest (I2S 24 kHz estèreo mic+ref, full-duplex)");
    return ESP_OK;
}

bool audio_manager_is_ready(void) { return s_ready; }
bool audio_manager_is_speaking(void) { return s_speaking; }
bool audio_manager_is_recording(void) { return s_recording_active; }
int audio_manager_mic_level(void) { return s_mic_level; }
void audio_manager_stop_playback(void) { s_stop = true; }

static int16_t aec_cancel(int16_t mic, int16_t ref); /* defined below */

typedef struct {
    uint16_t format, channels, bits;
    uint32_t rate;
    const uint8_t *data;
    size_t data_len;
} wav_info_t;

static bool parse_wav(const uint8_t *wav, size_t len, wav_info_t *info) {
    if (len < 44 || memcmp(wav, "RIFF", 4) != 0 || memcmp(wav + 8, "WAVE", 4) != 0) return false;
    size_t off = 12;
    while (off + 8 <= len) {
        uint32_t chunk_size = (uint32_t)wav[off + 4] | ((uint32_t)wav[off + 5] << 8) |
                              ((uint32_t)wav[off + 6] << 16) | ((uint32_t)wav[off + 7] << 24);
        if (memcmp(wav + off, "fmt ", 4) == 0 && chunk_size >= 16) {
            info->format = (uint16_t)wav[off + 8] | ((uint16_t)wav[off + 9] << 8);
            info->channels = (uint16_t)wav[off + 10] | ((uint16_t)wav[off + 11] << 8);
            info->rate = (uint32_t)wav[off + 12] | ((uint32_t)wav[off + 13] << 8) |
                         ((uint32_t)wav[off + 14] << 16) | ((uint32_t)wav[off + 15] << 24);
            info->bits = (uint16_t)wav[off + 22] | ((uint16_t)wav[off + 23] << 8);
        } else if (memcmp(wav + off, "data", 4) == 0) {
            info->data = wav + off + 8;
            info->data_len = chunk_size;
            if (off + 8 + chunk_size > len) info->data_len = len - (off + 8);
            return info->format == 1 && info->channels >= 1 && info->bits == 16 && info->rate > 0 && info->data_len >= 4;
        }
        off += 8 + chunk_size + (chunk_size & 1);
    }
    return false;
}

/* Converts WAV PCM to 24 kHz mono int16 in PSRAM. Returns malloc'd buffer. */
static int16_t *wav_to_mono24k(const uint8_t *wav, size_t len, size_t *out_samples) {
    wav_info_t info = {0};
    if (!parse_wav(wav, len, &info)) return NULL;
    size_t frames = info.data_len / (info.channels * 2);
    int16_t *src = heap_caps_malloc(frames * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!src) return NULL;
    for (size_t i = 0; i < frames; i++) {
        const uint8_t *p = info.data + i * info.channels * 2;
        src[i] = (int16_t)(p[0] | (p[1] << 8));
    }
    if (info.rate == AUDIO_INPUT_SAMPLE_RATE) {
        *out_samples = frames;
        return src;
    }
    size_t out_n = frames * AUDIO_INPUT_SAMPLE_RATE / info.rate;
    int16_t *dst = heap_caps_malloc(out_n * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!dst) { free(src); return NULL; }
    for (size_t i = 0; i < out_n; i++) {
        double pos = (double)i * info.rate / AUDIO_INPUT_SAMPLE_RATE;
        size_t idx = (size_t)pos;
        double frac = pos - idx;
        int16_t a = src[idx < frames ? idx : frames - 1];
        int16_t b = src[idx + 1 < frames ? idx + 1 : frames - 1];
        dst[i] = (int16_t)(a + (b - a) * frac);
    }
    free(src);
    *out_samples = out_n;
    return dst;
}

/* Plays 24 kHz mono int16 through the speaker. Does NOT free pcm: callers
 * keep ownership (play_wav frees its converted copy, play_pcm the TTS buf). */
static esp_err_t play_mono24k(int16_t *pcm, size_t samples) {
    if (!s_ready || !pcm || !samples) return ESP_ERR_INVALID_STATE;
    /* Codec is opened stereo: duplicate mono into both channels. */
    int16_t *stereo = heap_caps_malloc(samples * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!stereo) return ESP_ERR_NO_MEM; /* caller keeps ownership of pcm */
    for (size_t i = 0; i < samples; i++) stereo[i * 2] = stereo[i * 2 + 1] = pcm[i];
    s_stop = false;
    s_bargein = false;
    s_playback_cut = false;
    s_speaking = true;
    bool was_enabled = s_i2s_enabled; /* first clip of a turn needs settling */
    audio_i2s_enable();
    gpio_set_level(AUDIO_CODEC_PA_PIN, 1);
    ESP_LOGI(TAG, "play: %u mostres (%.1f s)", (unsigned)samples, samples / 24000.0);
    /* Pre-roll silence (~280 ms): the codec/PA needs a moment to settle,
     * otherwise the first syllables of every clip are lost. Written in small
     * chunks: a big stack array would overflow the speaker task (8 KB).
     * Skipped when I2S was already running (held between sentences): the
     * codec never slept, so there is nothing to settle and no gap either. */
    if (!was_enabled) {
        int16_t pre[960 * 2] = {0};
        for (int i = 0; i < 7; i++) esp_codec_dev_write(s_dev, pre, sizeof(pre));
    }
    const size_t chunk = 960; /* 40 ms mono samples */
    int16_t mic_buf[480]; /* stereo frames */
    int loud_streak = 0;
    for (size_t off = 0; off < samples && !s_stop; off += chunk) {
        size_t n = samples - off < chunk ? samples - off : chunk;
        if (esp_codec_dev_write(s_dev, stereo + off * 2, (int)(n * 2 * sizeof(int16_t))) != ESP_CODEC_DEV_OK) break;
        /* Barge-in: sample the mic while speaking; sustained loud energy stops us.
         * Skip while a recording owns the RX channel (echo tests). The
         * mic sample goes through the echo canceller (DAC reference in
         * the right channel) so the speaker's own echo does not trip it.
         * Grace period: the AEC needs ~500 ms to converge at play start.
         * Non-blocking read: never stall the write loop (underruns). */
        size_t bytes_read = 0;
        /* Sample the mic every 3rd chunk: keeps the write loop moving. */
        if (off >= 1200 && !s_recording_active && (off / chunk) % 3 == 0 &&
            i2s_channel_read(s_rx, mic_buf, sizeof(mic_buf), &bytes_read, pdMS_TO_TICKS(5)) == ESP_OK &&
            bytes_read == sizeof(mic_buf)) {
            int16_t left[240], ref[240];
            for (int i = 0; i < 240; i++) {
                ref[i] = mic_buf[i * 2 + 1];
                left[i] = aec_cancel(mic_buf[i * 2], ref[i]);
            }
            int lvl = rms_of(left, 240);
            int ref_lvl = rms_of(ref, 240);
            s_mic_level = lvl;
            /* Only real speech trips barge-in: mic clearly above the DAC
             * reference AND not saturated (a saturated residual is echo /
             * clipping, never a user interrupting). */
            if (lvl > 6000 && lvl < 24000 && lvl > 2 * ref_lvl) {
                if (++loud_streak >= 12) {
                    ESP_LOGI(TAG, "Barge-in: aturada (lvl=%d ref=%d)", (int)lvl, (int)ref_lvl);
                    s_bargein = true;
                    s_stop = true;
                }
            } else {
                loud_streak = 0;
            }
        }
    }
    s_speaking = false;
    if (s_stop || s_bargein) s_playback_cut = true; /* caller drops the rest */
    if (!s_hold) { /* held: the next clip starts back-to-back, no pop/gap */
        gpio_set_level(AUDIO_CODEC_PA_PIN, 0);
        audio_i2s_disable();
    }
    free(stereo);
    return ESP_OK;
}

esp_err_t audio_manager_play_wav(const uint8_t *wav, size_t len) {
    if (!wav || len < 44) return ESP_ERR_INVALID_STATE;
    size_t samples = 0;
    int16_t *pcm = wav_to_mono24k(wav, len, &samples);
    if (!pcm) { ESP_LOGW(TAG, "WAV no vàlid o sense memòria"); return ESP_ERR_INVALID_ARG; }
    esp_err_t err = play_mono24k(pcm, samples);
    free(pcm);
    return err;
}

/* Raw 24 kHz mono int16 (TTS requested with response_format=pcm): no WAV
 * parsing and no resampling. */
esp_err_t audio_manager_play_pcm(const uint8_t *pcm, size_t len) {
    if (!pcm || len < 2) return ESP_ERR_INVALID_STATE;
    return play_mono24k((int16_t *)pcm, len / 2);
}

static void put_u32le(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put_u16le(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

/* Adaptive echo canceller: NLMS FIR (256 taps) fed with the DAC
 * reference (right channel), preceded by a fixed delay line that covers
 * the real acoustic+I2S latency (~85 ms DMA + codec). Without the delay
 * line the FIR cannot model the echo path and diverges (saturated
 * output), which made barge-in cut playback on its own echo. Weights
 * persist across calls; with a silent reference the output = mic. */
#define AEC_TAPS 256
#define AEC_DELAY 2048 /* samples (~85 ms at 24 kHz) */
#define AEC_RING (AEC_DELAY + AEC_TAPS)
static float s_aec_w[AEC_TAPS];
static int16_t s_aec_ring[AEC_RING];
static int s_aec_head = 0;       /* next write position in the ring */
static float s_aec_power = 0.0f; /* sum of ref^2 over the tapped window */

static int16_t aec_cancel(int16_t mic, int16_t ref) {
    /* Before overwriting ring[head]: it still holds the sample leaving
     * the tap window (head-RING == head-DELAY-TAPS), and ring[in_idx]
     * holds the sample entering it. Update power first, then write. */
    int in_idx = (s_aec_head - AEC_DELAY + AEC_RING) % AEC_RING;
    float in_v = s_aec_ring[in_idx], out_v = s_aec_ring[s_aec_head];
    s_aec_power += in_v * in_v - out_v * out_v;
    if (s_aec_power < 0.0f) s_aec_power = 0.0f;
    s_aec_ring[s_aec_head] = ref;
    float y = 0.0f;
    int idx = in_idx;
    for (int k = 0; k < AEC_TAPS; k++) {
        y += s_aec_w[k] * (float)s_aec_ring[idx];
        if (--idx < 0) idx += AEC_RING;
    }
    float e = (float)mic - y;
    if (s_aec_power > 100.0f) { /* adapt only when reference is present */
        float mu = 0.2f / (s_aec_power + 10.0f);
        idx = in_idx;
        for (int k = 0; k < AEC_TAPS; k++) {
            s_aec_w[k] += mu * e * (float)s_aec_ring[idx];
            if (--idx < 0) idx += AEC_RING;
        }
    }
    s_aec_head = (s_aec_head + 1) % AEC_RING;
    if (e > 32767.0f) e = 32767.0f;
    if (e < -32768.0f) e = -32768.0f;
    return (int16_t)e;
}

void audio_manager_request_stop(void) { s_stop = true; }

void audio_manager_request_cancel(void) { s_cancel = true; }

void audio_manager_set_aec_enabled(bool enabled) { s_aec_enabled = enabled; }
bool audio_manager_aec_enabled(void) { return s_aec_enabled; }

esp_err_t audio_manager_record_until_silence(uint8_t **wav_out, size_t *wav_len, uint32_t max_ms) {
    /* Same VAD loop as record_wav; the second tap sets s_stop. */
    return audio_manager_record_wav(wav_out, wav_len, max_ms, true);
}

esp_err_t audio_manager_record_wav(uint8_t **wav_out, size_t *wav_len, uint32_t duration_ms, bool early_stop) {
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    if (duration_ms < 1000) duration_ms = 1000;
    if (duration_ms > 30000) duration_ms = 30000;
    s_stop = false;
    s_cancel = false;
    s_recording_active = true;
    size_t max_frames = (size_t)duration_ms * AUDIO_INPUT_SAMPLE_RATE / 1000;
    int16_t *pcm = heap_caps_malloc(max_frames * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pcm) { s_recording_active = false; return ESP_ERR_NO_MEM; }
    audio_i2s_enable();
    ESP_LOGI(TAG, "record: i2s_enabled=%d", (int)s_i2s_enabled);
    /* Read the RX channel directly with a timeout: esp_codec_dev_read
     * blocks forever as the first operation after an I2S restart.
     * Frames are stereo 16-bit; keep the left channel. */
    const size_t chunk = 480; /* mono samples per iteration */
    int16_t *raw = heap_caps_malloc(chunk * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!raw) { audio_i2s_disable(); s_recording_active = false; return ESP_ERR_NO_MEM; }
    size_t got = 0;
    bool speech_seen = false;
    int silence_chunks = 0;
    int max_rms = 0, max_left = 0, max_right = 0;
    /* Adaptive VAD: measure the room noise floor before speech and derive
     * thresholds from it (absolute RMS 300 never fires in a noisy room). */
    float noise = 0.0f;
    bool noise_init = false;
    int floor_lvl = 32767; /* slow-tracking minimum level (silence reference) */
    while (got + chunk <= max_frames && !s_stop && !s_cancel) {
        size_t bytes_read = 0;
        esp_err_t rr = i2s_channel_read(s_rx, raw, chunk * 2 * sizeof(int16_t),
                                        &bytes_read, pdMS_TO_TICKS(200));
        if (rr != ESP_OK || bytes_read < chunk * 2 * sizeof(int16_t)) {
            if (got == 0) ESP_LOGI(TAG, "record: first read err=%s bytes=%u", esp_err_to_name(rr), (unsigned)bytes_read);
            break;
        }
        for (size_t i = 0; i < chunk; i++) {
            int16_t l = raw[i * 2], r = raw[i * 2 + 1];
            if (abs(l) > max_left) max_left = abs(l);
            if (abs(r) > max_right) max_right = abs(r);
            pcm[got + i] = s_aec_enabled ? aec_cancel(l, r) : l; /* mic, DAC ref */
        }
        int lvl = rms_of(pcm + got, chunk);
        if (lvl > max_rms) max_rms = lvl;
        s_mic_level = lvl;
        got += chunk;
        if (!speech_seen) { /* track the noise floor until speech starts */
            if (!noise_init) { noise = (float)lvl; noise_init = true; }
            else noise = noise * 0.9f + lvl * 0.1f;
        }
        /* Slow-tracking minimum of the level: the silence threshold follows
         * the CURRENT quiet passages, so a room that gets noisier after the
         * first words still ends the turn (fixed pre-speech noise did not). */
        if (lvl < floor_lvl) floor_lvl = lvl;
        else if (floor_lvl < 32000) floor_lvl += 1;
        int speech_th = (int)(noise * 2.5f);
        if (speech_th < 600) speech_th = 600;
        int silence_th = (int)(floor_lvl * 1.4f + 150);
        if (silence_th < 350) silence_th = 350;
        if (silence_th > speech_th - 200) silence_th = speech_th - 200;
        if (lvl > speech_th) { speech_seen = true; silence_chunks = 0; }
        /* Require ~1.2 s of audio before allowing the silence stop: shorter
         * clips give Whisper nothing to transcribe (empty 200 response). */
        else if (early_stop && speech_seen && got >= 60 * chunk && lvl < silence_th && ++silence_chunks >= 35)
            break; /* 700 ms de silenci per sota del soroll de fons: fi de la parla */
    }
    ESP_LOGI(TAG, "record: max_rms=%d soroll=%.0f speech_seen=%d aec_power=%.1f",
             max_rms, (double)noise, (int)speech_seen, (double)s_aec_power);
    audio_i2s_disable();
    s_recording_active = false;
    free(raw);
    if (s_cancel) { free(pcm); return ESP_ERR_INVALID_STATE; }
    if (got == 0) { free(pcm); return ESP_FAIL; }
    size_t total = 44 + got * 2;
    uint8_t *wav = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wav) { free(pcm); return ESP_ERR_NO_MEM; }
    memcpy(wav, "RIFF", 4); put_u32le(wav + 4, (uint32_t)(36 + got * 2));
    memcpy(wav + 8, "WAVEfmt ", 8); put_u32le(wav + 16, 16);
    put_u16le(wav + 20, 1); put_u16le(wav + 22, 1);
    put_u32le(wav + 24, AUDIO_INPUT_SAMPLE_RATE); put_u32le(wav + 28, AUDIO_INPUT_SAMPLE_RATE * 2);
    put_u16le(wav + 32, 2); put_u16le(wav + 34, 16);
    memcpy(wav + 36, "data", 4); put_u32le(wav + 40, (uint32_t)(got * 2));
    memcpy(wav + 44, pcm, got * 2);
    free(pcm);
    *wav_out = wav;
    *wav_len = total;
    ESP_LOGI(TAG, "Gravat: %u ms de PCM", (unsigned)(got * 1000 / AUDIO_INPUT_SAMPLE_RATE));
    return ESP_OK;
}
