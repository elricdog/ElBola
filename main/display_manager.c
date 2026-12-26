#include "display_manager.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_random.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_gc9a01.h"
#include "esp_lvgl_port.h"
#include "esp_lvgl_port_disp.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "elbola_font.h"
#include "others/snapshot/lv_snapshot.h"
#include "board_config.h"
#include "wifi_manager.h"
#include "touch_manager.h"
#include "button_manager.h"
#include "led_manager.h"
#include "voice_turn.h"
#include "audio_manager.h"
#include "config_store.h"
#include "esp_mac.h"
#include "esp_psram.h"
#include "esp_timer.h"
#include "ota_manager.h"

static const char *TAG = "display";

/* --- On-device settings (face style + background) ---------------------- */
typedef enum { FS_PIXEL = 0, FS_HAL, FS_EMOJI } face_style_t;
typedef enum { BG_SOLID = 0, BG_RAIN, BG_SNOW, BG_FW } bg_mode_t;
static face_style_t s_face_style = FS_PIXEL;
static bg_mode_t s_bg_mode = BG_SOLID;

/* Settings screens + rows (tap navigation). */
enum { ACT_NONE = 0, ACT_APAR, ACT_BG, ACT_IW, ACT_ID, ACT_EXIT, ACT_BACK,
       ACT_FS_PIXEL, ACT_FS_HAL, ACT_FS_EMOJI,
       ACT_BG_SOLID, ACT_BG_RAIN, ACT_BG_SNOW, ACT_BG_FW };
typedef struct { int x, y, w, h, act; } ui_row_t;
static lv_obj_t *s_set_scr = NULL, *s_apar_scr = NULL, *s_bg_scr = NULL;
static lv_obj_t *s_iw_scr = NULL, *s_id_scr = NULL;
static const ui_row_t *s_rows[5]; /* per screen: menu, apar, bg, iw, id */
static int s_row_n[5];
static lv_obj_t *s_set_btn[5][6], *s_set_lbl[5][6]; /* row widgets for highlight */
static int s_set_n[5] = { 0 };

/* Face-style objects (HAL eye + emoji face). */
static lv_obj_t *s_mouth_box = NULL;
static lv_obj_t *s_hal_eye = NULL, *s_hal_ring = NULL;
static lv_obj_t *s_emoji_face = NULL, *s_emoji_eye_l = NULL, *s_emoji_eye_r = NULL;
static lv_obj_t *s_emoji_mouth_v[3], *s_emoji_mouth_o = NULL;
static lv_obj_t *s_emoji_glasses = NULL, *s_emoji_wink = NULL;
static int s_emoji_variant = 0, s_emoji_tick = 0;

/* Background particle system (rain / snow / fireworks). */
#define BG_N 32
typedef struct { int x, y, vx, vy; uint32_t col; int life; bool on; } bg_p_t;
static lv_obj_t *s_bg_objs[BG_N];
static bg_p_t s_bg[BG_N];

/* Forward declarations (used by anim_timer_cb / on_tap above). */
static void emoji_apply(int variant);
static void bg_update(void);
static void settings_open(void);

/* Widget hit-rects (round display, r=120 centred at 120,120). */
#define WIFI_WIDGET_X 12
#define WIFI_WIDGET_Y 100
#define WIFI_WIDGET_W 54
#define WIFI_WIDGET_H 52
#define BACK_BTN_X 90
#define BACK_BTN_Y 44
#define BACK_BTN_W 60
#define BACK_BTN_H 26

static bool s_inited = false;
static face_state_t s_state = FACE_IDLE;
static lv_obj_t *s_main_scr = NULL;
static lv_obj_t *s_wifi_scr = NULL;
static lv_obj_t *s_time_label = NULL;
static lv_obj_t *s_date_label = NULL;
static lv_obj_t *s_text_box = NULL;
static lv_obj_t *s_text_label = NULL;
static int s_text_scroll = 0; /* pixels scrolled up inside the teleprompter */
static bool s_text_auto = true;      /* ping-pong auto-scroll when overflowing */
static int s_text_dir = 1;           /* +1 down, -1 up */
static int s_text_pause = 0;         /* pause ticks at each end */
static bool s_text_dismissed = false; /* tap dismissed the prompter */
#define TEXT_BOX_W 132
#define TEXT_BOX_H 44
#define TEXT_BOX_X 54
#define TEXT_BOX_Y 176
#define TEXT_SCROLL_STEP 22
static lv_obj_t *s_eye_l = NULL;
static lv_obj_t *s_eye_r = NULL;
static lv_obj_t *s_eye_blocks[2][5][5]; /* [eye][row][col] pixel blocks */
static lv_obj_t *s_mouth_blocks[7];
static lv_obj_t *s_wifi_bars[4];
static lv_obj_t *s_batt_fill = NULL;
static lv_obj_t *s_batt_text = NULL;
static lv_obj_t *s_wave_box = NULL;
static lv_obj_t *s_wave_bars[5];
static lv_obj_t *s_phase_lbl = NULL;
static lv_obj_t *s_toast_box = NULL;
static lv_obj_t *s_toast_label = NULL;
static lv_timer_t *s_toast_timer = NULL;
static volatile bool s_recording = false;
static lv_obj_t *s_wd_mode = NULL;
static lv_obj_t *s_wd_state = NULL;
static lv_obj_t *s_wd_ssid = NULL;
static lv_obj_t *s_wd_ip = NULL;
static lv_obj_t *s_wd_rssi = NULL;
static char s_text_buf[512] = "";
static adc_oneshot_unit_handle_t s_adc = NULL;
static adc_cali_handle_t s_adc_cali = NULL;
static float s_batt_ema = -1.0f; /* filtered battery voltage (V) */

/* Li-ion discharge curve (voltage -> percent), interpolated. */
static int battery_percent_from_voltage(float v) {
    static const struct { float v; int pct; } tbl[] = {
        { 4.20f, 100 }, { 4.15f, 95 }, { 4.10f, 90 }, { 4.05f, 85 },
        { 4.00f, 75 },  { 3.95f, 65 }, { 3.90f, 55 }, { 3.85f, 45 },
        { 3.80f, 35 },  { 3.75f, 25 }, { 3.70f, 20 }, { 3.60f, 10 },
        { 3.50f, 5 },   { 3.40f, 2 },  { 3.30f, 0 },
    };
    if (v >= tbl[0].v) return 100;
    if (v <= tbl[sizeof(tbl) / sizeof(tbl[0]) - 1].v) return 0;
    for (size_t i = 0; i + 1 < sizeof(tbl) / sizeof(tbl[0]); i++) {
        if (v <= tbl[i].v && v >= tbl[i + 1].v) {
            float f = (tbl[i].v - v) / (tbl[i].v - tbl[i + 1].v);
            return (int)(tbl[i].pct + f * (tbl[i + 1].pct - tbl[i].pct) + 0.5f);
        }
    }
    return 0;
}
static bool s_turn_running = false;

/* Pixel-robot face: eyes are 5x5 block rings with a dark pupil,
 * mouth is 7 bottom-aligned blocks. */
static void set_mouth_pattern(const int heights[7], lv_color_t col) {
    for (int i = 0; i < 7; i++) {
        if (!s_mouth_blocks[i]) continue;
        if (heights[i] <= 0) {
            lv_obj_add_flag(s_mouth_blocks[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(s_mouth_blocks[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_size(s_mouth_blocks[i], 12, heights[i]);
            lv_obj_set_y(s_mouth_blocks[i], 28 - heights[i]);
            lv_obj_set_style_bg_color(s_mouth_blocks[i], col, LV_PART_MAIN);
        }
    }
}

static void apply_face(void) {
    if (!s_eye_l) return;
    lv_color_t col = lv_color_hex(0x66D9FF);
    int eye_y = 80;
    static const int flat[7] = { 8, 8, 8, 8, 8, 8, 8 };
    static const int smile[7] = { 5, 7, 9, 12, 9, 7, 5 };
    static const int dots[7] = { 0, 8, 0, 8, 0, 8, 0 };
    static const int happy[7] = { 5, 8, 13, 15, 13, 8, 5 };
    static const int frown[7] = { 13, 10, 8, 5, 8, 10, 13 };
    static const int oh[7] = { 3, 5, 13, 18, 13, 5, 3 };
    switch (s_state) {
        case FACE_IDLE:      col = lv_color_hex(0x66D9FF); set_mouth_pattern(flat, col); break;
        case FACE_LISTENING: col = lv_color_hex(0x51FF8A); set_mouth_pattern(smile, col); break;
        case FACE_THINKING:  col = lv_color_hex(0xFFD166); set_mouth_pattern(dots, col); eye_y = 76; break;
        case FACE_SPEAKING:  col = lv_color_hex(0xFF9F43); break; /* animated in timer */
        case FACE_HAPPY:     col = lv_color_hex(0x51FF8A); set_mouth_pattern(happy, col); break;
        case FACE_SAD:       col = lv_color_hex(0x6AB0FF); set_mouth_pattern(frown, col); break;
        case FACE_SURPRISED: col = lv_color_hex(0xFFFFFF); set_mouth_pattern(oh, col); break;
    }
    /* Eye ring blocks take the state colour; pupil stays dark. */
    for (int e = 0; e < 2; e++)
        for (int r = 0; r < 5; r++)
            for (int c = 0; c < 5; c++) {
                if (!s_eye_blocks[e][r][c]) continue;
                bool pupil = (r > 0 && r < 4 && c > 0 && c < 4);
                lv_obj_set_style_bg_color(s_eye_blocks[e][r][c],
                    pupil ? lv_color_hex(0x0B1026) : col, LV_PART_MAIN);
            }
    lv_obj_set_y(s_eye_l, eye_y);
    lv_obj_set_y(s_eye_r, eye_y);
}

/* Single animation timer: blinking, speaking mouth, listening eye drift. */
static int text_max_scroll(void);

/* Ping-pong auto-scroll: while the text overflows, glide down to the end,
 * pause, glide back up, pause, repeat. A swipe takes manual control and a
 * tap dismisses the prompter; a new text re-enables auto mode. */
static void text_auto_step(void) {
    if (!s_text_auto || s_text_dismissed || s_recording || !s_text_box || !s_text_label) return;
    if (lv_obj_has_flag(s_text_box, LV_OBJ_FLAG_HIDDEN)) return;
    int maxs = text_max_scroll();
    if (maxs <= 0) return;
    if (s_text_pause > 0) { s_text_pause--; return; }
    s_text_scroll += s_text_dir * 2;
    if (s_text_scroll >= maxs) { s_text_scroll = maxs; s_text_dir = -1; s_text_pause = 12; }
    else if (s_text_scroll <= 0) { s_text_scroll = 0; s_text_dir = 1; s_text_pause = 12; }
    lv_obj_set_y(s_text_label, 4 - s_text_scroll);
}

/* --- Idle micro-expressions -------------------------------------------
 * The old idle only blinked both eyes together every ~3 s. Now a small
 * random scheduler picks among blinks, winks, squints, gaze shifts and a
 * brief smile, with random pauses in between. */
enum { IDB_BLINK = 0, IDB_WINK, IDB_SQUINT, IDB_GAZE, IDB_DOUBLE, IDB_SMILE };

static void set_eye_rows(int e, int r0, int r1) {
    for (int r = 0; r < 5; r++)
        for (int c = 0; c < 5; c++) {
            if (!s_eye_blocks[e][r][c]) continue;
            if (r < r0 || r > r1) lv_obj_add_flag(s_eye_blocks[e][r][c], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_clear_flag(s_eye_blocks[e][r][c], LV_OBJ_FLAG_HIDDEN);
        }
}

static void anim_timer_cb(lv_timer_t *timer) {
    (void)timer;
    static int speak_phase = 0;
    static int listen_phase = 0;
    if (!s_eye_l) return;

    static const int idle_flat[7] = { 8, 8, 8, 8, 8, 8, 8 };
    static const int idle_smile[7] = { 5, 7, 9, 12, 9, 7, 5 };
    static int idle_phase = 0;   /* ticks left of the current behaviour */
    static int idle_beh = -1;    /* current behaviour id */
    static int idle_eye = 0;     /* wink target eye */
    static int idle_gx = 0, idle_gy = 0;

    if (s_state == FACE_IDLE) {
        if (idle_phase > 0) {
            idle_phase--;
            switch (idle_beh) {
                case IDB_BLINK:
                case IDB_DOUBLE:
                    set_eye_rows(0, 2, 2); set_eye_rows(1, 2, 2);
                    if (idle_beh == IDB_DOUBLE && (idle_phase & 1)) {
                        set_eye_rows(0, 0, 4); set_eye_rows(1, 0, 4); /* open between blinks */
                    }
                    break;
                case IDB_WINK:
                    set_eye_rows(idle_eye, 2, 2);
                    break;
                case IDB_SQUINT:
                    set_eye_rows(0, 1, 3); set_eye_rows(1, 1, 3);
                    break;
                case IDB_GAZE:
                    lv_obj_set_x(s_eye_l, 72 + idle_gx);
                    lv_obj_set_x(s_eye_r, 138 + idle_gx);
                    lv_obj_set_y(s_eye_l, 80 + idle_gy);
                    lv_obj_set_y(s_eye_r, 80 + idle_gy);
                    break;
                case IDB_SMILE:
                    set_mouth_pattern(idle_smile, lv_color_hex(0x66D9FF));
                    break;
            }
        } else {
            /* Neutral frame, then pick the next behaviour or rest. */
            set_eye_rows(0, 0, 4); set_eye_rows(1, 0, 4);
            lv_obj_set_x(s_eye_l, 72); lv_obj_set_x(s_eye_r, 138);
            lv_obj_set_y(s_eye_l, 80); lv_obj_set_y(s_eye_r, 80);
            set_mouth_pattern(idle_flat, lv_color_hex(0x66D9FF));
            unsigned r = esp_random();
            if ((r & 3) == 0) {
                idle_phase = 2 + (r >> 2) % 8; /* rest: 0.3-1.3 s */
            } else {
                switch ((r >> 4) % 6) {
                    case 0: idle_beh = IDB_BLINK;  idle_phase = 1; break;
                    case 1: idle_beh = IDB_DOUBLE; idle_phase = 3; break;
                    case 2: idle_beh = IDB_WINK;   idle_phase = 2; idle_eye = (r >> 8) & 1; break;
                    case 3: idle_beh = IDB_SQUINT; idle_phase = 3 + ((r >> 8) & 3); break;
                    case 4: idle_beh = IDB_GAZE;   idle_phase = 4 + ((r >> 8) & 5);
                             static const int gx[] = { -6, -3, 3, 6 };
                             static const int gy[] = { -4, 0, 4 };
                             idle_gx = gx[(r >> 10) & 3]; idle_gy = gy[(r >> 12) % 3]; break;
                    default: idle_beh = IDB_SMILE; idle_phase = 3 + ((r >> 8) & 4); break;
                }
            }
        }
    }

    if (s_state == FACE_SPEAKING) {
        speak_phase = !speak_phase;
        static const int eq_a[7] = { 8, 18, 26, 18, 8, 18, 26 };
        static const int eq_b[7] = { 18, 8, 18, 26, 18, 8, 18 };
        set_mouth_pattern(speak_phase ? eq_a : eq_b, lv_color_hex(0xFF9F43));
    }
    if (s_state == FACE_LISTENING) {
        listen_phase = !listen_phase;
        lv_obj_set_x(s_eye_l, 72 + (listen_phase ? 4 : -4));
        lv_obj_set_x(s_eye_r, 138 + (listen_phase ? 4 : -4));
    } else {
        lv_obj_set_x(s_eye_l, 72);
        lv_obj_set_x(s_eye_r, 138);
    }
    /* Recording wave: bar heights follow the live mic level. */
    if (s_recording && s_wave_box) {
        int lvl = audio_manager_mic_level();
        for (int i = 0; i < 5; i++) {
            int h = 4 + (lvl * (i % 2 ? 28 : 20)) / 100;
            if (h > 28) h = 28;
            lv_obj_set_size(s_wave_bars[i], 8, h);
            lv_obj_set_y(s_wave_bars[i], 28 - h);
        }
    }
    /* Background particles + alternate face styles (main screen only). */
    if (lv_screen_active() == s_main_scr) {
        bg_update();
        if (s_face_style == FS_EMOJI && ++s_emoji_tick >= 35) {
            s_emoji_tick = 0;
            emoji_apply((s_emoji_variant + 1) % 4); /* ~5 s per face */
        }
        if (s_face_style == FS_HAL && s_hal_eye) {
            static unsigned hal_t = 0;
            hal_t++;
            /* LVGL opacity is 0..255: blink between ~45% and 100%. */
            lv_obj_set_style_bg_opa(s_hal_eye,
                (lv_opa_t)((0.45f + 0.55f * (sinf(2.0f * (float)M_PI * hal_t / 40.0f) + 1.0f) * 0.5f) * 255.0f),
                LV_PART_MAIN);
        }
    }
    text_auto_step();
}

/* --- Widgets (called with the LVGL lock held) --- */
static void update_wifi_widget(int rssi, bool connected) {
    int bars = 0;
    if (connected) {
        if (rssi >= -50) bars = 4;
        else if (rssi >= -60) bars = 3;
        else if (rssi >= -70) bars = 2;
        else if (rssi >= -80) bars = 1;
    }
    for (int i = 0; i < 4; i++) {
        if (!s_wifi_bars[i]) continue;
        lv_obj_set_style_bg_color(s_wifi_bars[i],
            i < bars ? lv_color_hex(0x51FF8A) : lv_color_hex(0x2A3550), LV_PART_MAIN);
    }
}

static void update_battery_widget(int percent, bool charging) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    if (s_batt_fill) {
        lv_obj_set_width(s_batt_fill, 36 * percent / 100);
        lv_obj_set_style_bg_color(s_batt_fill,
            percent >= 50 ? lv_color_hex(0x51FF8A) :
            percent >= 25 ? lv_color_hex(0xFF9F43) : lv_color_hex(0xFF5252), LV_PART_MAIN);
    }
    if (s_batt_text) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%%%s", percent, charging ? "+" : "");
        lv_label_set_text(s_batt_text, buf);
    }
}

static void refresh_wifi_screen(void) {
    if (!s_wifi_scr) return;
    char ip[16], ssid[32];
    wifi_manager_get_ip(ip, sizeof(ip));
    wifi_manager_get_sta_ssid(ssid, sizeof(ssid));
    elbola_wifi_mode_t mode = wifi_manager_get_mode();
    bool connected = wifi_manager_is_connected();
    if (s_wd_mode) {
        char buf[24];
        snprintf(buf, sizeof(buf), "Mode: %s", mode == ELBOLA_WIFI_STA ? "STA" :
                 mode == ELBOLA_WIFI_AP ? "Hotspot" : "Cap");
        lv_label_set_text(s_wd_mode, buf);
    }
    if (s_wd_state) lv_label_set_text(s_wd_state, connected ? "Estat: Connectat" : "Estat: Sense connexió");
    if (s_wd_ssid) {
        char buf[48];
        if (mode == ELBOLA_WIFI_AP) wifi_manager_get_ap_ssid(ssid, sizeof(ssid));
        snprintf(buf, sizeof(buf), "SSID: %s", ssid[0] ? ssid : "—");
        lv_label_set_text(s_wd_ssid, buf);
    }
    if (s_wd_ip) {
        char buf[32];
        snprintf(buf, sizeof(buf), "IP: %s", ip[0] ? ip : "-");
        lv_label_set_text(s_wd_ip, buf);
    }
    if (s_wd_rssi) {
        char buf[24];
        snprintf(buf, sizeof(buf), "RSSI: %s", connected ? "x" : "—");
        if (connected) snprintf(buf, sizeof(buf), "RSSI: %d dBm", wifi_manager_get_rssi());
        lv_label_set_text(s_wd_rssi, buf);
    }
}

static TaskHandle_t s_voice_task = NULL;

/* The voice-turn task is created once at boot (internal DRAM is too
 * fragmented later to allocate a fresh stack per tap) and parked on a
 * notification until a tap or the BOOT button asks for a turn. */
static void voice_turn_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "voice_touch: tasca persistent llesta");
    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        /* Continuous conversation: if the user interrupted the reply with
         * their voice (barge-in), immediately listen again. */
        for (int attempt = 0; attempt < 6; attempt++) {
            voice_turn_result_t res;
            esp_err_t err = voice_turn_run("veu", 10000, true, &res);
            if (res.reply) free(res.reply);
            if (err != ESP_OK) ESP_LOGW(TAG, "Torn de veu per tàctil fallit: %s", esp_err_to_name(err));
            if (!audio_manager_bargein_triggered()) break;
            audio_manager_clear_bargein();
            ESP_LOGI(TAG, "Conversa contínua: barge-in -> nou torn");
        }
        s_turn_running = false;
    }
}

static void start_voice_turn(const char *who) {
    if (s_turn_running) return;
    if (!s_voice_task) {
        ESP_LOGE(TAG, "%s: tasca de veu no creada", who);
        return;
    }
    s_turn_running = true;
    ESP_LOGI(TAG, "%s: torn de veu iniciat", who);
    xTaskNotifyGive(s_voice_task);
}

/* Short BOOT-button press state machine:
 * idle -> listening (start voice turn); listening -> idle (cancel);
 * speaking -> stop playback -> idle. */
void display_manager_button_press(void *ctx) {
    if (!s_inited) return;
    if (s_recording) {
        ESP_LOGI(TAG, "Botó: cancel·la l'escolta -> idle");
        audio_manager_request_cancel();
        display_manager_set_recording(false);
        display_manager_set_face(FACE_IDLE);
        return;
    }
    if (audio_manager_is_speaking()) {
        ESP_LOGI(TAG, "Botó: atura la parla -> idle");
        audio_manager_stop_playback();
        display_manager_set_face(FACE_IDLE);
        return;
    }
    if (!s_turn_running) {
        ESP_LOGI(TAG, "Botó: inicia escolta");
        start_voice_turn("Botó");
    }
}

/* Long BOOT press (>=1.2 s): open the on-device settings, unless the bot is
 * busy with a voice turn. */
void display_manager_button_long_press(void *ctx) {
    (void)ctx;
    if (!s_inited) return;
    if (s_recording || audio_manager_is_speaking() || s_turn_running) return;
    ESP_LOGI(TAG, "Botó llarg: obre configuració");
    if (!lvgl_port_lock(100)) return;
    settings_open();
    lvgl_port_unlock();
}

/* ================= On-device settings UI ================================
 * Opened by tapping the battery widget or long-pressing BOOT. Menus are
 * row-based (tap a row); everything fits inside the round 240x240 panel. */

static void ui_row(lv_obj_t *scr, int scr_idx, int y, const char *text, int act) {
    lv_obj_t *btn = lv_obj_create(scr);
    lv_obj_set_size(btn, 150, 28);
    lv_obj_set_pos(btn, 45, y);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x141B3A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(btn, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(btn, lv_color_hex(0x2A3550), LV_PART_MAIN);
    lv_obj_set_style_radius(btn, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_all(btn, 0, LV_PART_MAIN);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_center(lbl);
    lv_obj_set_style_text_font(lbl, &elbola_font_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xDDDDDD), LV_PART_MAIN);
    lv_label_set_text(lbl, text);
    if (scr_idx >= 0 && scr_idx < 5 && s_set_n[scr_idx] < 6) {
        s_set_btn[scr_idx][s_set_n[scr_idx]] = btn;
        s_set_lbl[scr_idx][s_set_n[scr_idx]] = lbl;
        s_set_n[scr_idx]++;
    }
}

/* Highlight the row matching the active face style / background mode. */
static void settings_mark_selected(void) {
    static const int fs_act[3] = { ACT_FS_PIXEL, ACT_FS_HAL, ACT_FS_EMOJI };
    static const int bg_act[4] = { ACT_BG_SOLID, ACT_BG_RAIN, ACT_BG_SNOW, ACT_BG_FW };
    for (int i = 0; i < s_set_n[1]; i++) {
        bool sel = false;
        for (int k = 0; k < 3; k++) if (s_rows[1][i].act == fs_act[(int)s_face_style]) sel = true;
        lv_obj_set_style_border_color(s_set_btn[1][i], sel ? lv_color_hex(0x51FF8A) : lv_color_hex(0x2A3550), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_set_btn[1][i], sel ? lv_color_hex(0x17352A) : lv_color_hex(0x141B3A), LV_PART_MAIN);
        lv_obj_set_style_text_color(s_set_lbl[1][i], sel ? lv_color_hex(0x51FF8A) : lv_color_hex(0xDDDDDD), LV_PART_MAIN);
    }
    for (int i = 0; i < s_set_n[2]; i++) {
        bool sel = false;
        for (int k = 0; k < 4; k++) if (s_rows[2][i].act == bg_act[(int)s_bg_mode]) sel = true;
        lv_obj_set_style_border_color(s_set_btn[2][i], sel ? lv_color_hex(0x51FF8A) : lv_color_hex(0x2A3550), LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_set_btn[2][i], sel ? lv_color_hex(0x17352A) : lv_color_hex(0x141B3A), LV_PART_MAIN);
        lv_obj_set_style_text_color(s_set_lbl[2][i], sel ? lv_color_hex(0x51FF8A) : lv_color_hex(0xDDDDDD), LV_PART_MAIN);
    }
}

/* Rows of a screen: index 0 menu, 1 aparència, 2 background, 3 info wifi,
 * 4 info dispositiu. Built once in display_manager_init. */
static void settings_build_rows(void) {
    static const ui_row_t menu[] = {
        { 45, 52, 150, 28, ACT_APAR }, { 45, 84, 150, 28, ACT_BG },
        { 45, 116, 150, 28, ACT_IW }, { 45, 148, 150, 28, ACT_ID },
        { 45, 180, 150, 28, ACT_EXIT },
    };
    static const ui_row_t apar[] = {
        { 45, 52, 150, 28, ACT_FS_PIXEL }, { 45, 84, 150, 28, ACT_FS_HAL },
        { 45, 116, 150, 28, ACT_FS_EMOJI }, { 45, 180, 150, 28, ACT_BACK },
    };
    static const ui_row_t bg[] = {
        { 45, 52, 150, 28, ACT_BG_SOLID }, { 45, 84, 150, 28, ACT_BG_RAIN },
        { 45, 116, 150, 28, ACT_BG_SNOW }, { 45, 148, 150, 28, ACT_BG_FW },
        { 45, 180, 150, 28, ACT_BACK },
    };
    static const ui_row_t back_only[] = { { 45, 206, 150, 24, ACT_BACK } };
    s_rows[0] = menu; s_row_n[0] = 5;
    s_rows[1] = apar; s_row_n[1] = 4;
    s_rows[2] = bg;   s_row_n[2] = 5;
    s_rows[3] = back_only; s_row_n[3] = 1;
    s_rows[4] = back_only; s_row_n[4] = 1;
}

static void settings_screen_title(lv_obj_t *scr, const char *text) {
    lv_obj_t *t = lv_label_create(scr);
    lv_obj_set_style_text_font(t, &elbola_font_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(t, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 14);
    lv_label_set_text(t, text);
}

static void settings_build_screens(void) {
    s_set_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_set_scr, lv_color_hex(0x0B1026), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_set_scr, LV_OPA_COVER, LV_PART_MAIN);
    settings_screen_title(s_set_scr, "Configuració");
    ui_row(s_set_scr, 0, 52, "Aparença", ACT_NONE);
    ui_row(s_set_scr, 0, 84, "Background", ACT_NONE);
    ui_row(s_set_scr, 0, 116, "Info WiFi", ACT_NONE);
    ui_row(s_set_scr, 0, 148, "Info Dispositiu", ACT_NONE);
    ui_row(s_set_scr, 0, 180, "Exit", ACT_NONE);

    s_apar_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_apar_scr, lv_color_hex(0x0B1026), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_apar_scr, LV_OPA_COVER, LV_PART_MAIN);
    settings_screen_title(s_apar_scr, "Aparença");
    ui_row(s_apar_scr, 1, 52, "Ulls i boca", ACT_NONE);
    ui_row(s_apar_scr, 1, 84, "HAL (2001)", ACT_NONE);
    ui_row(s_apar_scr, 1, 116, "Emoticones", ACT_NONE);
    ui_row(s_apar_scr, 1, 180, "Tornar", ACT_NONE);

    s_bg_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_bg_scr, lv_color_hex(0x0B1026), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_bg_scr, LV_OPA_COVER, LV_PART_MAIN);
    settings_screen_title(s_bg_scr, "Background");
    ui_row(s_bg_scr, 2, 52, "Color llis", ACT_NONE);
    ui_row(s_bg_scr, 2, 84, "Pluja", ACT_NONE);
    ui_row(s_bg_scr, 2, 116, "Neu", ACT_NONE);
    ui_row(s_bg_scr, 2, 148, "Focs art.", ACT_NONE);
    ui_row(s_bg_scr, 2, 180, "Tornar", ACT_NONE);

    s_iw_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_iw_scr, lv_color_hex(0x0B1026), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_iw_scr, LV_OPA_COVER, LV_PART_MAIN);
    settings_screen_title(s_iw_scr, "Info WiFi");
    ui_row(s_iw_scr, 3, 180, "Tornar", ACT_NONE);

    s_id_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_id_scr, lv_color_hex(0x0B1026), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_id_scr, LV_OPA_COVER, LV_PART_MAIN);
    settings_screen_title(s_id_scr, "Dispositiu");
    ui_row(s_id_scr, 4, 180, "Tornar", ACT_NONE);

    settings_build_rows();
    settings_mark_selected();
}

/* Info-screen labels (created once; refreshed on open/tick). */
static lv_obj_t *s_iw_lbl[5], *s_id_lbl[6];

static void settings_info_labels(void) {
    static const int iw_y[5] = { 50, 74, 98, 122, 146 };
    for (int i = 0; i < 5; i++) {
        s_iw_lbl[i] = lv_label_create(s_iw_scr);
        lv_obj_set_style_text_font(s_iw_lbl[i], &elbola_font_16, LV_PART_MAIN);
        lv_obj_set_style_text_color(s_iw_lbl[i], lv_color_hex(0xDDDDDD), LV_PART_MAIN);
        lv_obj_align(s_iw_lbl[i], LV_ALIGN_TOP_MID, 0, iw_y[i]);
        lv_label_set_text(s_iw_lbl[i], "-");
    }
    static const int id_y[6] = { 50, 74, 98, 122, 146, 170 };
    for (int i = 0; i < 6; i++) {
        s_id_lbl[i] = lv_label_create(s_id_scr);
        lv_obj_set_style_text_font(s_id_lbl[i], &elbola_font_16, LV_PART_MAIN);
        lv_obj_set_style_text_color(s_id_lbl[i], lv_color_hex(0xDDDDDD), LV_PART_MAIN);
        lv_obj_align(s_id_lbl[i], LV_ALIGN_TOP_MID, 0, id_y[i]);
        lv_label_set_text(s_id_lbl[i], "-");
    }
}

static void refresh_info_screens(void) {
    if (s_iw_scr && lv_screen_active() == s_iw_scr) {
        char ip[16], ssid[32];
        wifi_manager_get_ip(ip, sizeof(ip));
        wifi_manager_get_sta_ssid(ssid, sizeof(ssid));
        elbola_wifi_mode_t mode = wifi_manager_get_mode();
        bool connected = wifi_manager_is_connected();
        if (s_iw_lbl[0]) {
            char b[24];
            snprintf(b, sizeof(b), "Mode: %s", mode == ELBOLA_WIFI_STA ? "STA" :
                     mode == ELBOLA_WIFI_AP ? "Hotspot" : "Cap");
            lv_label_set_text(s_iw_lbl[0], b);
        }
        if (s_iw_lbl[1]) lv_label_set_text(s_iw_lbl[1], connected ? "Estat: Connectat" : "Estat: Sense connexió");
        if (s_iw_lbl[2]) {
            char b[48];
            if (mode == ELBOLA_WIFI_AP) wifi_manager_get_ap_ssid(ssid, sizeof(ssid));
            snprintf(b, sizeof(b), "SSID: %s", ssid[0] ? ssid : "—");
            lv_label_set_text(s_iw_lbl[2], b);
        }
        if (s_iw_lbl[3]) { char b[32]; snprintf(b, sizeof(b), "IP: %s", ip[0] ? ip : "-"); lv_label_set_text(s_iw_lbl[3], b); }
        if (s_iw_lbl[4]) {
            char b[24];
            snprintf(b, sizeof(b), "RSSI: %s", connected ? "x" : "—");
            if (connected) snprintf(b, sizeof(b), "RSSI: %d dBm", wifi_manager_get_rssi());
            lv_label_set_text(s_iw_lbl[4], b);
        }
    }
    if (s_id_scr && lv_screen_active() == s_id_scr) {
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        char ip[16];
        wifi_manager_get_ip(ip, sizeof(ip));
        size_t ram_t = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
        size_t ram_f = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        if (s_id_lbl[0]) { char b[24]; snprintf(b, sizeof(b), "MAC: %02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]); lv_label_set_text(s_id_lbl[0], b); }
        if (s_id_lbl[1]) { char b[32]; snprintf(b, sizeof(b), "Uptime: %lld s", (long long)(esp_timer_get_time() / 1000000LL)); lv_label_set_text(s_id_lbl[1], b); }
        if (s_id_lbl[2]) { char b[32]; snprintf(b, sizeof(b), "FW: elbola %s", ota_current_version()); lv_label_set_text(s_id_lbl[2], b); }
        if (s_id_lbl[3]) { char b[40]; snprintf(b, sizeof(b), "IP: %s", ip[0] ? ip : "-"); lv_label_set_text(s_id_lbl[3], b); }
        if (s_id_lbl[4]) { char b[48]; snprintf(b, sizeof(b), "RAM: %u/%u KB", (unsigned)((ram_t - ram_f) / 1024), (unsigned)(ram_t / 1024)); lv_label_set_text(s_id_lbl[4], b); }
        if (s_id_lbl[5]) { char b[48]; snprintf(b, sizeof(b), "PSRAM: %u KB", (unsigned)esp_psram_get_size() / 1024); lv_label_set_text(s_id_lbl[5], b); }
    }
}

/* --- Face style application ------------------------------------------- */
static void emoji_apply(int variant) {
    s_emoji_variant = variant;
    if (!s_emoji_face) return;
    bool glasses = (variant == 1), wink = (variant == 2), surprised = (variant == 3);
    /* Glasses hide both eyes; wink closes the right eye. */
    if (glasses) { lv_obj_clear_flag(s_emoji_glasses, LV_OBJ_FLAG_HIDDEN); }
    else { lv_obj_add_flag(s_emoji_glasses, LV_OBJ_FLAG_HIDDEN); }
    if (wink) { lv_obj_add_flag(s_emoji_eye_r, LV_OBJ_FLAG_HIDDEN); lv_obj_clear_flag(s_emoji_wink, LV_OBJ_FLAG_HIDDEN); }
    else { lv_obj_clear_flag(s_emoji_eye_r, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(s_emoji_wink, LV_OBJ_FLAG_HIDDEN); }
    /* Surprised: bigger eyes + O mouth; otherwise dot eyes + V smile. */
    lv_obj_set_size(s_emoji_eye_l, surprised ? 18 : 14, surprised ? 18 : 14);
    lv_obj_set_size(s_emoji_eye_r, surprised ? 18 : 14, surprised ? 18 : 14);
    if (surprised) {
        for (int i = 0; i < 3; i++) lv_obj_add_flag(s_emoji_mouth_v[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_emoji_mouth_o, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_emoji_mouth_o, LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < 3; i++) lv_obj_clear_flag(s_emoji_mouth_v[i], LV_OBJ_FLAG_HIDDEN);
    }
}

static void face_style_apply(void) {
    if (!s_eye_l) return;
    bool pixel = (s_face_style == FS_PIXEL);
    if (pixel) {
        lv_obj_clear_flag(s_eye_l, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_eye_r, LV_OBJ_FLAG_HIDDEN);
        if (s_mouth_box) lv_obj_clear_flag(s_mouth_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_hal_eye, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_hal_ring, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_emoji_face, LV_OBJ_FLAG_HIDDEN);
    } else if (s_face_style == FS_HAL) {
        lv_obj_add_flag(s_eye_l, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_eye_r, LV_OBJ_FLAG_HIDDEN);
        if (s_mouth_box) lv_obj_add_flag(s_mouth_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_hal_eye, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_hal_ring, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_emoji_face, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_eye_l, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_eye_r, LV_OBJ_FLAG_HIDDEN);
        if (s_mouth_box) lv_obj_add_flag(s_mouth_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_hal_eye, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_hal_ring, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_emoji_face, LV_OBJ_FLAG_HIDDEN);
        emoji_apply(s_emoji_variant);
    }
}

/* --- Background particle system ---------------------------------------- */
static void bg_apply_mode(void) {
    for (int i = 0; i < BG_N; i++) {
        if (!s_bg_objs[i]) continue;
        s_bg[i].on = false;
        lv_obj_add_flag(s_bg_objs[i], LV_OBJ_FLAG_HIDDEN);
        if (s_bg_mode == BG_SOLID) continue;
        lv_obj_clear_flag(s_bg_objs[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_radius(s_bg_objs[i], s_bg_mode == BG_SNOW ? 2 : 1, LV_PART_MAIN);
        uint32_t col = s_bg_mode == BG_RAIN ? 0x4DA6FF : 0xFFFFFF;
        lv_obj_set_style_bg_color(s_bg_objs[i], lv_color_hex(col), LV_PART_MAIN);
        if (s_bg_mode == BG_RAIN) { s_bg[i].x = (int)(esp_random() % 235); s_bg[i].y = -(int)(esp_random() % 240); s_bg[i].vx = 0; s_bg[i].vy = 6 + (int)(esp_random() % 6); }
        else if (s_bg_mode == BG_SNOW) { s_bg[i].x = (int)(esp_random() % 235); s_bg[i].y = -(int)(esp_random() % 240); s_bg[i].vx = -2 + (int)(esp_random() % 5); s_bg[i].vy = 2 + (int)(esp_random() % 3); }
        else { s_bg[i].on = false; } /* fireworks: spawn on demand */
    }
}

static void bg_update(void) {
    if (s_bg_mode == BG_SOLID) return;
    static int fw_tick = 0;
    if (s_bg_mode == BG_FW) {
        fw_tick++;
        if (fw_tick >= 10) { /* new firework every ~1.4 s */
            fw_tick = 0;
            int cx = 30 + (int)(esp_random() % 180), cy = 30 + (int)(esp_random() % 150);
            static const uint32_t cols[] = { 0xFF5252, 0xFFD166, 0x51FF8A, 0x66D9FF, 0xFF9F43, 0xC792EA };
            uint32_t col = cols[esp_random() % 6];
            int spawned = 0;
            for (int i = 0; i < BG_N && spawned < 8; i++) {
                if (s_bg[i].on) continue;
                s_bg[i].on = true; s_bg[i].life = 10 + (int)(esp_random() % 6);
                s_bg[i].x = cx; s_bg[i].y = cy;
                int ang = (int)(esp_random() % 360);
                float rad = 3.0f + (float)(esp_random() % 4);
                s_bg[i].vx = (int)(rad * cosf(ang * 3.14159f / 180.0f));
                s_bg[i].vy = (int)(rad * sinf(ang * 3.14159f / 180.0f));
                s_bg[i].col = col; spawned++;
                lv_obj_set_style_bg_color(s_bg_objs[i], lv_color_hex(col), LV_PART_MAIN);
            }
        }
        for (int i = 0; i < BG_N; i++) {
            if (!s_bg[i].on) continue;
            s_bg[i].x += s_bg[i].vx; s_bg[i].y += s_bg[i].vy; s_bg[i].vy += 1; /* gravity */
            if (--s_bg[i].life <= 0 || s_bg[i].y > 240) {
                s_bg[i].on = false;
                lv_obj_add_flag(s_bg_objs[i], LV_OBJ_FLAG_HIDDEN);
                continue;
            }
            lv_obj_set_pos(s_bg_objs[i], s_bg[i].x, s_bg[i].y);
        }
        return;
    }
    /* Rain / snow: continuous fall with wrap-around. */
    for (int i = 0; i < BG_N; i++) {
        if (!s_bg_objs[i]) continue;
        s_bg[i].x += s_bg[i].vx; s_bg[i].y += s_bg[i].vy;
        if (s_bg[i].y > 240) { s_bg[i].y = -(int)(esp_random() % 30); s_bg[i].x = (int)(esp_random() % 235); }
        if (s_bg[i].x < 0) s_bg[i].x = 235;
        if (s_bg[i].x > 235) s_bg[i].x = 0;
        lv_obj_set_pos(s_bg_objs[i], s_bg[i].x, s_bg[i].y);
    }
}

/* --- Settings navigation ------------------------------------------------ */
static void settings_open(void) {
    if (!s_set_scr) return;
    refresh_info_screens();
    lv_screen_load(s_set_scr);
}

static void settings_tap(int x, int y) {
    lv_obj_t *scr = lv_screen_active();
    int idx = -1;
    if (scr == s_set_scr) idx = 0;
    else if (scr == s_apar_scr) idx = 1;
    else if (scr == s_bg_scr) idx = 2;
    else if (scr == s_iw_scr) idx = 3;
    else if (scr == s_id_scr) idx = 4;
    if (idx < 0) return;
    const ui_row_t *rows = s_rows[idx];
    for (int i = 0; i < s_row_n[idx]; i++) {
        if (x >= rows[i].x && x < rows[i].x + rows[i].w &&
            y >= rows[i].y && y < rows[i].y + rows[i].h) {
            switch (rows[i].act) {
                case ACT_APAR: settings_mark_selected(); lv_screen_load(s_apar_scr); return;
                case ACT_BG: settings_mark_selected(); lv_screen_load(s_bg_scr); return;
                case ACT_IW: lv_screen_load(s_iw_scr); refresh_info_screens(); return;
                case ACT_ID: lv_screen_load(s_id_scr); refresh_info_screens(); return;
                case ACT_EXIT: lv_screen_load(s_main_scr); return;
                case ACT_BACK: lv_screen_load(s_set_scr); return;
                case ACT_FS_PIXEL: s_face_style = FS_PIXEL; face_style_apply(); config_store_set_str("ui_face", "pixel"); settings_mark_selected(); return;
                case ACT_FS_HAL: s_face_style = FS_HAL; face_style_apply(); config_store_set_str("ui_face", "hal"); settings_mark_selected(); return;
                case ACT_FS_EMOJI: s_face_style = FS_EMOJI; face_style_apply(); config_store_set_str("ui_face", "emoji"); settings_mark_selected(); return;
                case ACT_BG_SOLID: s_bg_mode = BG_SOLID; bg_apply_mode(); config_store_set_str("ui_bg", "solid"); settings_mark_selected(); return;
                case ACT_BG_RAIN: s_bg_mode = BG_RAIN; bg_apply_mode(); config_store_set_str("ui_bg", "rain"); settings_mark_selected(); return;
                case ACT_BG_SNOW: s_bg_mode = BG_SNOW; bg_apply_mode(); config_store_set_str("ui_bg", "snow"); settings_mark_selected(); return;
                case ACT_BG_FW: s_bg_mode = BG_FW; bg_apply_mode(); config_store_set_str("ui_bg", "fw"); settings_mark_selected(); return;
                default: break;
            }
        }
    }
}

static void ui_load_saved(void) {
    char v[16] = "";
    if (config_store_get_str("ui_face", v, sizeof(v)) == ESP_OK && v[0]) {
        if (!strcmp(v, "hal")) s_face_style = FS_HAL;
        else if (!strcmp(v, "emoji")) s_face_style = FS_EMOJI;
        else s_face_style = FS_PIXEL;
    }
    if (config_store_get_str("ui_bg", v, sizeof(v)) == ESP_OK && v[0]) {
        if (!strcmp(v, "rain")) s_bg_mode = BG_RAIN;
        else if (!strcmp(v, "snow")) s_bg_mode = BG_SNOW;
        else if (!strcmp(v, "fw")) s_bg_mode = BG_FW;
        else s_bg_mode = BG_SOLID;
    }
}

static bool obj_hit(lv_obj_t *o, int x, int y) {
    if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return false;
    int ox = lv_obj_get_x(o), oy = lv_obj_get_y(o);
    return x >= ox && x < ox + (int)lv_obj_get_width(o) &&
           y >= oy && y < oy + (int)lv_obj_get_height(o);
}

static void on_tap(int x, int y, void *ctx) {
    (void)ctx;
    if (!s_inited) return;
    /* Settings screens own every tap while they are active. */
    if (lvgl_port_lock(100)) {
        lv_obj_t *scr = lv_screen_active();
        bool in_settings = (scr == s_set_scr || scr == s_apar_scr || scr == s_bg_scr ||
                            scr == s_iw_scr || scr == s_id_scr);
        if (in_settings) { settings_tap(x, y); lvgl_port_unlock(); return; }
        /* Battery widget tap opens the on-device settings. */
        if (scr == s_main_scr && x >= 174 && x < 228 && y >= 100 && y < 152) {
            ESP_LOGI(TAG, "Toc: widget bateria -> configuració");
            settings_open();
            lvgl_port_unlock();
            return;
        }
        lvgl_port_unlock();
    }
    /* A tap ON a visible overlay (toast / prompter) only dismisses it: the
     * press is consumed so it does not also start a voice turn. */
    bool on_overlay = false;
    if (lvgl_port_lock(100)) {
        on_overlay = obj_hit(s_toast_box, x, y) || obj_hit(s_text_box, x, y);
        lvgl_port_unlock();
    }
    display_manager_hide_toast(); /* any tap dismisses STT/TTS toast */
    /* ...and dismisses the prompter (stop auto-scroll, hide the box). */
    if (lvgl_port_lock(100)) {
        s_text_dismissed = true;
        s_text_auto = false;
        if (s_text_box) lv_obj_add_flag(s_text_box, LV_OBJ_FLAG_HIDDEN);
        lvgl_port_unlock();
    }
    if (on_overlay) {
        ESP_LOGI(TAG, "Toc sobre overlay: només el descarta");
        return;
    }
    if (s_recording) { /* second tap: stop capture, run STT now */
        ESP_LOGI(TAG, "Toc: atura la gravació");
        audio_manager_request_stop();
        return;
    }
    /* A busy LVGL mutex must not eat the tap: fall through to the voice
     * turn instead of returning. */
    if (lvgl_port_lock(100)) {
        if (s_wifi_scr && lv_screen_active() == s_wifi_scr) {
            if (x >= BACK_BTN_X && x < BACK_BTN_X + BACK_BTN_W &&
                y >= BACK_BTN_Y && y < BACK_BTN_Y + BACK_BTN_H)
                lv_screen_load(s_main_scr);
            lvgl_port_unlock();
            return;
        }
        if (x >= WIFI_WIDGET_X && x < WIFI_WIDGET_X + WIFI_WIDGET_W &&
            y >= WIFI_WIDGET_Y && y < WIFI_WIDGET_Y + WIFI_WIDGET_H) {
            ESP_LOGI(TAG, "Toc: obre pantalla WiFi");
            refresh_wifi_screen();
            lv_screen_load(s_wifi_scr);
            lvgl_port_unlock();
            return;
        }
        lvgl_port_unlock();
    }
    ESP_LOGI(TAG, "Toc: inicia torn de veu");
    start_voice_turn("Toc");
}

static void on_swipe(int dx, int dy, void *ctx);
void display_manager_simulate_tap(int x, int y) { on_tap(x, y, NULL); }
void display_manager_simulate_swipe(int dx, int dy) { on_swipe(dx, dy, NULL); }
bool display_manager_turn_running(void) { return s_turn_running; }

/* Teleprompter scrolling (swipe up/down). Helpers run with LVGL locked. */
static int text_max_scroll(void) {
    if (!s_text_label || !s_text_box) return 0;
    int visible = TEXT_BOX_H - 8;
    int content = lv_obj_get_height(s_text_label);
    return content > visible ? content - visible : 0;
}

static void text_apply_scroll(void) {
    int maxs = text_max_scroll();
    if (s_text_scroll > maxs) s_text_scroll = maxs;
    if (s_text_scroll < 0) s_text_scroll = 0;
    lv_obj_set_y(s_text_label, 4 - s_text_scroll);
}

static void on_swipe(int dx, int dy, void *ctx) {
    (void)dx;
    (void)ctx;
    if (!s_inited || !lvgl_port_lock(0)) return;
    if (lv_screen_active() == s_main_scr && s_text_box &&
        !lv_obj_has_flag(s_text_box, LV_OBJ_FLAG_HIDDEN)) {
        /* Swipe takes manual control away from the ping-pong auto-scroll. */
        s_text_auto = false;
        /* Finger up (dy<0) reveals later text; finger down, earlier text. */
        s_text_scroll += (dy < 0 ? TEXT_SCROLL_STEP : -TEXT_SCROLL_STEP);
        text_apply_scroll();
    }
    lvgl_port_unlock();
}

esp_err_t display_manager_init(void) {
    if (s_inited) return ESP_OK;
    /* Backlight: plain digital output, level LOW (active-low LED). */
    gpio_config_t bl_cfg = { .pin_bit_mask = 1ULL << DISPLAY_BACKLIGHT_PIN,
                             .mode = GPIO_MODE_OUTPUT, .pull_up_en = GPIO_PULLUP_DISABLE,
                             .pull_down_en = GPIO_PULLDOWN_DISABLE, .intr_type = GPIO_INTR_DISABLE };
    ESP_ERROR_CHECK(gpio_config(&bl_cfg));
    gpio_set_level(DISPLAY_BACKLIGHT_PIN, 0);
    ESP_LOGI(TAG, "Backlight digital LOW (GPIO%d)", DISPLAY_BACKLIGHT_PIN);

    spi_bus_config_t buscfg = GC9A01_PANEL_BUS_SPI_CONFIG(DISPLAY_SPI_SCLK_PIN, DISPLAY_SPI_MOSI_PIN,
                                                           DISPLAY_WIDTH * DISPLAY_HEIGHT * 2);
    esp_err_t err = spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) { ESP_LOGE(TAG, "spi_bus_initialize: %s", esp_err_to_name(err)); return err; }

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = GC9A01_PANEL_IO_SPI_CONFIG(DISPLAY_SPI_CS_PIN, DISPLAY_SPI_DC_PIN, NULL, NULL);
    io_config.pclk_hz = 40 * 1000 * 1000;
    err = esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &io_handle);
    if (err != ESP_OK) { ESP_LOGE(TAG, "panel_io: %s", esp_err_to_name(err)); return err; }

    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = DISPLAY_SPI_RESET_PIN,
        .rgb_ele_order = LCD_RGB_ENDIAN_BGR,
        .bits_per_pixel = 16,
        .vendor_config = NULL,
    };
    err = esp_lcd_new_panel_gc9a01(io_handle, &panel_config, &panel_handle);
    if (err != ESP_OK) { ESP_LOGE(TAG, "panel_gc9a01: %s", esp_err_to_name(err)); return err; }
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_handle, true));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_handle, true, false));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_handle, false));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));
    /* Module-specific gamma / contrast (upstream Spotpear BOX values). */
    static const uint8_t gamma62[] = { 0x18, 0x0D, 0x71, 0xED, 0x70, 0x70, 0x18, 0x0F, 0x71, 0xEF, 0x70, 0x70 };
    static const uint8_t gamma63[] = { 0x18, 0x11, 0x71, 0xF1, 0x70, 0x70, 0x18, 0x13, 0x71, 0xF3, 0x70, 0x70 };
    static const uint8_t madctl36[] = { 0x48 };
    static const uint8_t contrast[] = { 0x1F };
    esp_lcd_panel_io_tx_param(io_handle, 0x62, gamma62, sizeof(gamma62));
    esp_lcd_panel_io_tx_param(io_handle, 0x63, gamma63, sizeof(gamma63));
    esp_lcd_panel_io_tx_param(io_handle, 0x36, madctl36, sizeof(madctl36));
    esp_lcd_panel_io_tx_param(io_handle, 0xC3, contrast, sizeof(contrast));
    esp_lcd_panel_io_tx_param(io_handle, 0xC4, contrast, sizeof(contrast));

    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_stack = 8192;
    err = lvgl_port_init(&port_cfg);
    if (err != ESP_OK) { ESP_LOGE(TAG, "lvgl_port_init: %s", esp_err_to_name(err)); return err; }

    lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io_handle,
        .panel_handle = panel_handle,
        .control_handle = NULL,
        .buffer_size = DISPLAY_WIDTH * 10,
        .double_buffer = true,
        .trans_size = 0,
        .hres = DISPLAY_WIDTH,
        .vres = DISPLAY_HEIGHT,
        .monochrome = false,
        .rotation = { .swap_xy = false, .mirror_x = true, .mirror_y = false },
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = { .buff_dma = 1, .buff_spiram = 0, .sw_rotate = 0, .swap_bytes = 1, .full_refresh = 0, .direct_mode = 0 },
    };
    if (!lvgl_port_add_disp(&disp_cfg)) { ESP_LOGE(TAG, "lvgl_port_add_disp fallit"); return ESP_FAIL; }

    /* Battery ADC (GPIO1 = ADC1_CH0). Best-effort: assumes a 1:2 divider. */
    adc_oneshot_unit_init_cfg_t adc_init = { .unit_id = ADC_UNIT_1, .ulp_mode = ADC_ULP_MODE_DISABLE };
    if (adc_oneshot_new_unit(&adc_init, &s_adc) == ESP_OK) {
        adc_oneshot_chan_cfg_t chan_cfg = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12 };
        adc_oneshot_config_channel(s_adc, ADC_CHANNEL_0, &chan_cfg);
        /* eFuse curve-fitting calibration when available: the raw ADC
         * is non-linear and off by several percent without it. */
        adc_cali_curve_fitting_config_t cali_cfg = {
            .unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12 };
        if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_adc_cali) != ESP_OK)
            s_adc_cali = NULL;
        gpio_config_t chg = { .pin_bit_mask = 1ULL << BATTERY_CHARGING_PIN, .mode = GPIO_MODE_INPUT,
                              .pull_up_en = GPIO_PULLUP_ENABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
                              .intr_type = GPIO_INTR_DISABLE };
        gpio_config(&chg);
    } else {
        s_adc = NULL;
    }

    if (!lvgl_port_lock(0)) return ESP_FAIL;
    lv_obj_t *scr = lv_screen_active();
    s_main_scr = scr;
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B1026), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    /* Background particles first: they stay behind every widget/face. */
    for (int i = 0; i < BG_N; i++) {
        s_bg_objs[i] = lv_obj_create(scr);
        lv_obj_set_size(s_bg_objs[i], 5, 5);
        lv_obj_set_pos(s_bg_objs[i], -10, -10);
        lv_obj_set_style_bg_opa(s_bg_objs[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(s_bg_objs[i], 0, LV_PART_MAIN);
        lv_obj_clear_flag(s_bg_objs[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(s_bg_objs[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* Round display (r=120, centre 120,120): everything inside the
     * circle — clock/date centred at top, face centred, widgets at
     * mid-height left/right, teleprompter at bottom. */
    s_time_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_time_label, &elbola_font_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_time_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_align(s_time_label, LV_ALIGN_TOP_MID, 0, 14);
    lv_label_set_text(s_time_label, "--:--");

    s_date_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_date_label, &elbola_font_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_date_label, lv_color_hex(0x9AD1FF), LV_PART_MAIN);
    lv_obj_align(s_date_label, LV_ALIGN_TOP_MID, 0, 40);
    lv_label_set_text(s_date_label, "—");

    /* WiFi widget (left): signal bars + dBm. Tap opens WiFi screen. */
    lv_obj_t *wifi_box = lv_obj_create(scr);
    lv_obj_set_size(wifi_box, WIFI_WIDGET_W, WIFI_WIDGET_H);
    lv_obj_set_pos(wifi_box, WIFI_WIDGET_X, WIFI_WIDGET_Y);
    lv_obj_set_style_bg_color(wifi_box, lv_color_hex(0x141B3A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(wifi_box, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(wifi_box, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(wifi_box, lv_color_hex(0x2A3550), LV_PART_MAIN);
    lv_obj_set_style_radius(wifi_box, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_all(wifi_box, 0, LV_PART_MAIN);
    lv_obj_clear_flag(wifi_box, LV_OBJ_FLAG_SCROLLABLE);
    static const int bar_h[4] = { 10, 16, 22, 28 };
    for (int i = 0; i < 4; i++) {
        s_wifi_bars[i] = lv_obj_create(wifi_box);
        lv_obj_set_size(s_wifi_bars[i], 7, bar_h[i]);
        lv_obj_set_pos(s_wifi_bars[i], 8 + i * 11, 40 - bar_h[i]);
        lv_obj_set_style_bg_color(s_wifi_bars[i], lv_color_hex(0x2A3550), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_wifi_bars[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(s_wifi_bars[i], 0, LV_PART_MAIN);
        lv_obj_set_style_radius(s_wifi_bars[i], 2, LV_PART_MAIN);
        lv_obj_clear_flag(s_wifi_bars[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    /* State acronym over the WiFi widget (IDLE/HEAR/STT/LLM/RX/TTS). */
    s_phase_lbl = lv_label_create(scr);
    lv_obj_set_size(s_phase_lbl, 58, 16);
    lv_obj_set_pos(s_phase_lbl, WIFI_WIDGET_X - 2, WIFI_WIDGET_Y - 18);
    lv_obj_set_style_text_font(s_phase_lbl, &elbola_font_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_phase_lbl, lv_color_hex(0x8899AA), LV_PART_MAIN);
    lv_obj_set_style_text_align(s_phase_lbl, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_label_set_text(s_phase_lbl, "IDLE");

    /* Battery widget (right): fill bar + percentage, coloured by level. */
    lv_obj_t *batt_box = lv_obj_create(scr);
    lv_obj_set_size(batt_box, WIFI_WIDGET_W, WIFI_WIDGET_H);
    lv_obj_set_pos(batt_box, 174, WIFI_WIDGET_Y);
    lv_obj_set_style_bg_color(batt_box, lv_color_hex(0x141B3A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(batt_box, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(batt_box, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(batt_box, lv_color_hex(0x2A3550), LV_PART_MAIN);
    lv_obj_set_style_radius(batt_box, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_all(batt_box, 0, LV_PART_MAIN);
    lv_obj_clear_flag(batt_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *batt_outline = lv_obj_create(batt_box);
    lv_obj_set_size(batt_outline, 40, 16);
    lv_obj_set_pos(batt_outline, 7, 6);
    lv_obj_set_style_bg_color(batt_outline, lv_color_hex(0x0B1026), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(batt_outline, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(batt_outline, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(batt_outline, lv_color_hex(0x9AD1FF), LV_PART_MAIN);
    lv_obj_set_style_radius(batt_outline, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_all(batt_outline, 0, LV_PART_MAIN);
    lv_obj_clear_flag(batt_outline, LV_OBJ_FLAG_SCROLLABLE);
    s_batt_fill = lv_obj_create(batt_outline);
    lv_obj_set_size(s_batt_fill, 0, 12);
    lv_obj_set_pos(s_batt_fill, 2, 2);
    lv_obj_set_style_bg_color(s_batt_fill, lv_color_hex(0x51FF8A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_batt_fill, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_batt_fill, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_batt_fill, 2, LV_PART_MAIN);
    lv_obj_clear_flag(s_batt_fill, LV_OBJ_FLAG_SCROLLABLE);
    s_batt_text = lv_label_create(batt_box);
    lv_obj_set_style_text_font(s_batt_text, &elbola_font_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_batt_text, lv_color_hex(0xDDDDDD), LV_PART_MAIN);
    lv_obj_align(s_batt_text, LV_ALIGN_BOTTOM_MID, 0, -3);
    lv_label_set_text(s_batt_text, "--%");

    /* Pixel-robot face: 5x5 block eyes + 7-block mouth, centred. */
    lv_obj_t *eye_parents[2] = { NULL, NULL };
    int eye_x[2] = { 72, 138 };
    for (int e = 0; e < 2; e++) {
        eye_parents[e] = lv_obj_create(scr);
        lv_obj_set_size(eye_parents[e], 34, 34);
        lv_obj_set_pos(eye_parents[e], eye_x[e], 80);
        lv_obj_set_style_bg_opa(eye_parents[e], LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(eye_parents[e], 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(eye_parents[e], 0, LV_PART_MAIN);
        lv_obj_clear_flag(eye_parents[e], LV_OBJ_FLAG_SCROLLABLE);
        for (int r = 0; r < 5; r++)
            for (int c = 0; c < 5; c++) {
                s_eye_blocks[e][r][c] = lv_obj_create(eye_parents[e]);
                lv_obj_set_size(s_eye_blocks[e][r][c], 6, 6);
                lv_obj_set_pos(s_eye_blocks[e][r][c], c * 7, r * 7);
                bool pupil = (r > 0 && r < 4 && c > 0 && c < 4);
                lv_obj_set_style_bg_color(s_eye_blocks[e][r][c],
                    pupil ? lv_color_hex(0x0B1026) : lv_color_hex(0x66D9FF), LV_PART_MAIN);
                lv_obj_set_style_bg_opa(s_eye_blocks[e][r][c], LV_OPA_COVER, LV_PART_MAIN);
                lv_obj_set_style_border_width(s_eye_blocks[e][r][c], 0, LV_PART_MAIN);
                lv_obj_set_style_radius(s_eye_blocks[e][r][c], 1, LV_PART_MAIN);
                lv_obj_clear_flag(s_eye_blocks[e][r][c], LV_OBJ_FLAG_SCROLLABLE);
            }
    }
    s_eye_l = eye_parents[0];
    s_eye_r = eye_parents[1];

    lv_obj_t *mouth_box = lv_obj_create(scr);
    s_mouth_box = mouth_box;
    lv_obj_set_size(mouth_box, 102, 28);
    lv_obj_set_pos(mouth_box, 69, 138);
    lv_obj_set_style_bg_opa(mouth_box, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(mouth_box, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(mouth_box, 0, LV_PART_MAIN);
    lv_obj_clear_flag(mouth_box, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < 7; i++) {
        s_mouth_blocks[i] = lv_obj_create(mouth_box);
        lv_obj_set_size(s_mouth_blocks[i], 12, 8);
        lv_obj_set_pos(s_mouth_blocks[i], i * 15, 20);
        lv_obj_set_style_bg_color(s_mouth_blocks[i], lv_color_hex(0x66D9FF), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_mouth_blocks[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(s_mouth_blocks[i], 0, LV_PART_MAIN);
        lv_obj_set_style_radius(s_mouth_blocks[i], 2, LV_PART_MAIN);
        lv_obj_clear_flag(s_mouth_blocks[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    /* HAL (2001) eye: single red circle with a dim ring, slow blink. */
    s_hal_ring = lv_obj_create(scr);
    lv_obj_set_size(s_hal_ring, 84, 84);
    lv_obj_set_pos(s_hal_ring, 78, 66);
    lv_obj_set_style_bg_opa(s_hal_ring, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_hal_ring, 3, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_hal_ring, lv_color_hex(0x7A1F1F), LV_PART_MAIN);
    lv_obj_set_style_radius(s_hal_ring, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_hal_ring, LV_OBJ_FLAG_SCROLLABLE);
    s_hal_eye = lv_obj_create(scr);
    lv_obj_set_size(s_hal_eye, 64, 64);
    lv_obj_set_pos(s_hal_eye, 88, 76);
    lv_obj_set_style_bg_color(s_hal_eye, lv_color_hex(0xFF3B30), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_hal_eye, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_hal_eye, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_hal_eye, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_hal_eye, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_hal_ring, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_hal_eye, LV_OBJ_FLAG_HIDDEN);

    /* Emoji face: yellow disc + eyes + mouths + glasses/wink parts. */
    s_emoji_face = lv_obj_create(scr);
    lv_obj_set_size(s_emoji_face, 130, 130);
    lv_obj_set_pos(s_emoji_face, 55, 62);
    lv_obj_set_style_bg_color(s_emoji_face, lv_color_hex(0xFFD93D), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_emoji_face, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_emoji_face, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_emoji_face, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_emoji_face, LV_OBJ_FLAG_SCROLLABLE);
    s_emoji_eye_l = lv_obj_create(s_emoji_face);
    lv_obj_set_size(s_emoji_eye_l, 14, 14);
    lv_obj_set_pos(s_emoji_eye_l, 28, 34);
    lv_obj_set_style_bg_color(s_emoji_eye_l, lv_color_hex(0x1A1A1A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_emoji_eye_l, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_emoji_eye_l, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_emoji_eye_l, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_emoji_eye_l, LV_OBJ_FLAG_SCROLLABLE);
    s_emoji_eye_r = lv_obj_create(s_emoji_face);
    lv_obj_set_size(s_emoji_eye_r, 14, 14);
    lv_obj_set_pos(s_emoji_eye_r, 88, 34);
    lv_obj_set_style_bg_color(s_emoji_eye_r, lv_color_hex(0x1A1A1A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_emoji_eye_r, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_emoji_eye_r, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_emoji_eye_r, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_emoji_eye_r, LV_OBJ_FLAG_SCROLLABLE);
    /* V-smile: three blocks (left-low, centre-low, right-low). */
    static const int mv_x[3] = { 38, 58, 78 }, mv_y[3] = { 84, 90, 84 };
    for (int i = 0; i < 3; i++) {
        s_emoji_mouth_v[i] = lv_obj_create(s_emoji_face);
        lv_obj_set_size(s_emoji_mouth_v[i], 14, 7);
        lv_obj_set_pos(s_emoji_mouth_v[i], mv_x[i], mv_y[i]);
        lv_obj_set_style_bg_color(s_emoji_mouth_v[i], lv_color_hex(0x1A1A1A), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_emoji_mouth_v[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(s_emoji_mouth_v[i], 0, LV_PART_MAIN);
        lv_obj_set_style_radius(s_emoji_mouth_v[i], 2, LV_PART_MAIN);
        lv_obj_clear_flag(s_emoji_mouth_v[i], LV_OBJ_FLAG_SCROLLABLE);
    }
    s_emoji_mouth_o = lv_obj_create(s_emoji_face); /* surprised O */
    lv_obj_set_size(s_emoji_mouth_o, 22, 22);
    lv_obj_set_pos(s_emoji_mouth_o, 54, 78);
    lv_obj_set_style_bg_color(s_emoji_mouth_o, lv_color_hex(0x1A1A1A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_emoji_mouth_o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_emoji_mouth_o, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_emoji_mouth_o, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_emoji_mouth_o, LV_OBJ_FLAG_SCROLLABLE);
    s_emoji_glasses = lv_obj_create(s_emoji_face); /* cool bar */
    lv_obj_set_size(s_emoji_glasses, 100, 18);
    lv_obj_set_pos(s_emoji_glasses, 15, 32);
    lv_obj_set_style_bg_color(s_emoji_glasses, lv_color_hex(0x1A1A1A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_emoji_glasses, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_emoji_glasses, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_emoji_glasses, 4, LV_PART_MAIN);
    lv_obj_clear_flag(s_emoji_glasses, LV_OBJ_FLAG_SCROLLABLE);
    s_emoji_wink = lv_obj_create(s_emoji_face); /* closed-eye line */
    lv_obj_set_size(s_emoji_wink, 16, 5);
    lv_obj_set_pos(s_emoji_wink, 87, 40);
    lv_obj_set_style_bg_color(s_emoji_wink, lv_color_hex(0x1A1A1A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_emoji_wink, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_emoji_wink, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_emoji_wink, 2, LV_PART_MAIN);
    lv_obj_clear_flag(s_emoji_wink, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_emoji_face, LV_OBJ_FLAG_HIDDEN);

    /* Teleprompter: dark box with border so the text never blends with
     * the face; swipe up/down scrolls when the text does not fit. */
    s_text_box = lv_obj_create(scr);
    lv_obj_set_size(s_text_box, TEXT_BOX_W, TEXT_BOX_H);
    lv_obj_set_pos(s_text_box, TEXT_BOX_X, TEXT_BOX_Y);
    lv_obj_set_style_bg_color(s_text_box, lv_color_hex(0x141B3A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_text_box, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_text_box, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_text_box, lv_color_hex(0x2A3550), LV_PART_MAIN);
    lv_obj_set_style_radius(s_text_box, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_text_box, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_text_box, LV_OBJ_FLAG_SCROLLABLE);
    s_text_label = lv_label_create(s_text_box);
    lv_obj_set_width(s_text_label, TEXT_BOX_W - 8);
    lv_obj_set_style_text_font(s_text_label, &elbola_font_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_text_label, lv_color_hex(0xDDDDDD), LV_PART_MAIN);
    lv_obj_set_style_text_align(s_text_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_label_set_long_mode(s_text_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(s_text_label, 4, 4);
    lv_label_set_text(s_text_label, "ElBola llest");

    /* Recording wave: 5 bars centred above the teleprompter, hidden
     * unless a voice turn is recording. */
    s_wave_box = lv_obj_create(scr);
    lv_obj_set_size(s_wave_box, 90, 30);
    lv_obj_set_pos(s_wave_box, 75, 182);
    lv_obj_set_style_bg_opa(s_wave_box, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_wave_box, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_wave_box, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_wave_box, LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < 5; i++) {
        s_wave_bars[i] = lv_obj_create(s_wave_box);
        lv_obj_set_size(s_wave_bars[i], 8, 6);
        lv_obj_set_pos(s_wave_bars[i], 6 + i * 18, 24);
        lv_obj_set_style_bg_color(s_wave_bars[i], lv_color_hex(0x51FF8A), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_wave_bars[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(s_wave_bars[i], 0, LV_PART_MAIN);
        lv_obj_set_style_radius(s_wave_bars[i], 3, LV_PART_MAIN);
        lv_obj_clear_flag(s_wave_bars[i], LV_OBJ_FLAG_SCROLLABLE);
    }
    lv_obj_add_flag(s_wave_box, LV_OBJ_FLAG_HIDDEN);

    /* Toast: STT result, shown briefly above the face. */
    s_toast_box = lv_obj_create(scr);
    lv_obj_set_size(s_toast_box, 190, 34);
    lv_obj_set_pos(s_toast_box, 25, 56);
    lv_obj_set_style_bg_color(s_toast_box, lv_color_hex(0x141B3A), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_toast_box, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_toast_box, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_toast_box, lv_color_hex(0x51FF8A), LV_PART_MAIN);
    lv_obj_set_style_radius(s_toast_box, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_toast_box, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_toast_box, LV_OBJ_FLAG_SCROLLABLE);
    s_toast_label = lv_label_create(s_toast_box);
    lv_obj_set_width(s_toast_label, 170);
    lv_obj_set_style_text_font(s_toast_label, &elbola_font_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_toast_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_text_align(s_toast_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(s_toast_label, LV_ALIGN_CENTER, 0, 0);
    lv_label_set_text(s_toast_label, "");
    lv_obj_add_flag(s_toast_box, LV_OBJ_FLAG_HIDDEN);

    /* WiFi detail screen. */
    s_wifi_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_wifi_scr, lv_color_hex(0x0B1026), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_wifi_scr, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_t *wd_title = lv_label_create(s_wifi_scr);
    lv_obj_set_style_text_font(wd_title, &elbola_font_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(wd_title, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_align(wd_title, LV_ALIGN_TOP_MID, 0, 14);
    lv_label_set_text(wd_title, "WiFi");
    lv_obj_t *back_btn = lv_btn_create(s_wifi_scr);
    lv_obj_set_size(back_btn, BACK_BTN_W, BACK_BTN_H);
    lv_obj_set_pos(back_btn, BACK_BTN_X, BACK_BTN_Y);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(0x141B3A), LV_PART_MAIN);
    lv_obj_t *back_lbl = lv_label_create(back_btn);
    lv_obj_center(back_lbl);
    lv_label_set_text(back_lbl, "Tornar");
    static const int wd_y[5] = { 86, 112, 138, 164, 190 };
    lv_obj_t **wd_lbls[5] = { &s_wd_mode, &s_wd_state, &s_wd_ssid, &s_wd_ip, &s_wd_rssi };
    for (int i = 0; i < 5; i++) {
        *wd_lbls[i] = lv_label_create(s_wifi_scr);
        lv_obj_set_style_text_font(*wd_lbls[i], &elbola_font_16, LV_PART_MAIN);
        lv_obj_set_style_text_color(*wd_lbls[i], lv_color_hex(0xDDDDDD), LV_PART_MAIN);
        lv_obj_align(*wd_lbls[i], LV_ALIGN_TOP_MID, 0, wd_y[i]);
        lv_label_set_text(*wd_lbls[i], "—");
    }

    /* On-device settings screens (built once; opened from battery tap or
     * long BOOT press). */
    ui_load_saved();
    settings_build_screens();
    settings_info_labels();
    face_style_apply();
    bg_apply_mode();

    apply_face();
    lv_timer_create(anim_timer_cb, 140, NULL);
    lvgl_port_unlock();

    touch_manager_set_tap_cb(on_tap, NULL);
    touch_manager_set_swipe_cb(on_swipe, NULL);
    button_manager_set_press_cb(display_manager_button_press, NULL);
    button_manager_set_long_press_cb(display_manager_button_long_press, NULL);
    /* Persistent voice task: allocate its stack now, while internal DRAM
     * is still plentiful (creating it per tap fails later). */
    if (xTaskCreate(voice_turn_task, "voice_touch", 16384, NULL, 4, &s_voice_task) != pdPASS)
        ESP_LOGE(TAG, "No s'ha pogut crear la tasca persistent de veu");
    s_inited = true;
    ESP_LOGI(TAG, "Pantalla GC9A01 240x240 + LVGL llesta");
    return ESP_OK;
}

void display_manager_pause(void) {
    if (s_inited) lvgl_port_lock(5000);
}
void display_manager_resume(void) {
    if (s_inited) lvgl_port_unlock();
}

void display_manager_set_face(face_state_t state) {
    led_manager_set_state(state); /* LED follows the face even without panel */
    if (!s_inited) return;
    s_state = state;
    if (!lvgl_port_lock(0)) return;
    apply_face();
    lvgl_port_unlock();
}

/* Strip emoji / control bytes the model sometimes emits: keep printable
 * ASCII and Latin-1 accents (UTF-8 2-byte sequences). */
static void display_sanitize(char *s) {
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

void display_manager_set_text(const char *text) {
    if (!s_inited || !text) return;
    strncpy(s_text_buf, text, sizeof(s_text_buf) - 1);
    s_text_buf[sizeof(s_text_buf) - 1] = '\0';
    display_sanitize(s_text_buf);
    ESP_LOGI(TAG, "set_text: %s", s_text_buf);
    if (!lvgl_port_lock(0)) return;
    if (s_text_label) {
        s_text_scroll = 0;
        s_text_auto = true;   /* new text: resume ping-pong auto-scroll */
        s_text_dir = 1;
        s_text_pause = 0;
        s_text_dismissed = false;
        lv_obj_clear_flag(s_text_box, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_text_label, s_text_buf);
        lv_obj_update_layout(s_text_box);
        text_apply_scroll();
    }
    lvgl_port_unlock();
}

void display_manager_set_recording(bool recording) {
    s_recording = recording;
    if (!s_inited || !s_wave_box) return;
    if (!lvgl_port_lock(0)) return;
    if (recording) {
        lv_obj_clear_flag(s_wave_box, LV_OBJ_FLAG_HIDDEN);
        if (s_text_box) lv_obj_add_flag(s_text_box, LV_OBJ_FLAG_HIDDEN); /* no overlap */
    } else {
        lv_obj_add_flag(s_wave_box, LV_OBJ_FLAG_HIDDEN);
        if (s_text_box && !s_text_dismissed) lv_obj_clear_flag(s_text_box, LV_OBJ_FLAG_HIDDEN);
    }
    lvgl_port_unlock();
}

static void toast_hide_cb(lv_timer_t *timer) {
    (void)timer;
    if (s_toast_box) lv_obj_add_flag(s_toast_box, LV_OBJ_FLAG_HIDDEN);
    s_toast_timer = NULL;
}

void display_manager_set_phase(const char *phase) {
    if (!s_inited || !phase || !s_phase_lbl) return;
    static lv_color_t col_idle, col_hear, col_stt, col_llm, col_rx, col_tts;
    static bool colors_init = false;
    if (!colors_init) {
        col_idle = lv_color_hex(0x8899AA);
        col_hear = lv_color_hex(0x51FF8A);
        col_stt = lv_color_hex(0xFFD166);
        col_llm = lv_color_hex(0x66D9FF);
        col_rx = lv_color_hex(0x4DD0E1);
        col_tts = lv_color_hex(0xFF9F43);
        colors_init = true;
    }
    lv_color_t col = col_idle;
    if (!strcmp(phase, "HEAR")) col = col_hear;
    else if (!strcmp(phase, "STT")) col = col_stt;
    else if (!strcmp(phase, "LLM")) col = col_llm;
    else if (!strcmp(phase, "RX")) col = col_rx;
    else if (!strcmp(phase, "TTS")) col = col_tts;
    if (!lvgl_port_lock(100)) return;
    lv_label_set_text(s_phase_lbl, phase);
    lv_obj_set_style_text_color(s_phase_lbl, col, LV_PART_MAIN);
    lvgl_port_unlock();
}

void display_manager_hide_toast(void) {
    if (!s_inited || !lvgl_port_lock(0)) return;
    if (s_toast_timer) { lv_timer_delete(s_toast_timer); s_toast_timer = NULL; }
    if (s_toast_box) lv_obj_add_flag(s_toast_box, LV_OBJ_FLAG_HIDDEN);
    lvgl_port_unlock();
}

void display_manager_show_toast(const char *text) {
    if (!s_inited || !text || !*text || !s_toast_box) return;
    if (!lvgl_port_lock(0)) return;
    if (s_toast_timer) { lv_timer_delete(s_toast_timer); s_toast_timer = NULL; }
    lv_label_set_text(s_toast_label, text);
    lv_obj_clear_flag(s_toast_box, LV_OBJ_FLAG_HIDDEN);
    s_toast_timer = lv_timer_create(toast_hide_cb, 4000, NULL);
    lvgl_port_unlock();
}

/* Render the active screen to a 24-bit BMP (debug: layout checks). */
esp_err_t display_manager_capture_bmp(uint8_t **out, size_t *len) {
    if (!s_inited || !out || !len) return ESP_ERR_INVALID_STATE;
    if (!lvgl_port_lock(0)) return ESP_ERR_TIMEOUT;
    lv_obj_t *scr = lv_screen_active();
    /* LVGL's 64 KB pool cannot hold a full frame: allocate in PSRAM. */
    uint8_t *pxbuf = heap_caps_malloc(DISPLAY_WIDTH * DISPLAY_HEIGHT * 2,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pxbuf) { lvgl_port_unlock(); return ESP_ERR_NO_MEM; }
    lv_draw_buf_t db;
    lv_draw_buf_init(&db, DISPLAY_WIDTH, DISPLAY_HEIGHT, LV_COLOR_FORMAT_RGB565,
                     DISPLAY_WIDTH * 2, pxbuf, DISPLAY_WIDTH * DISPLAY_HEIGHT * 2);
    lv_result_t r = lv_snapshot_take_to_draw_buf(scr, LV_COLOR_FORMAT_RGB565, &db);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "capture: take_to_draw_buf=%d", (int)r);
    if (r != LV_RESULT_OK) { free(pxbuf); return ESP_FAIL; }
    uint32_t w = DISPLAY_WIDTH, h = DISPLAY_HEIGHT;
    uint32_t row_bytes = w * 3; /* divisible by 4 for w=240 */
    uint32_t img_size = row_bytes * h;
    uint8_t *bmp = heap_caps_malloc(54 + img_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!bmp) { free(pxbuf); return ESP_ERR_NO_MEM; }
    memset(bmp, 0, 54);
    uint16_t *px = (uint16_t *)db.data;
    /* BMP header (top-down, BGR, no compression). */
    bmp[0] = 'B'; bmp[1] = 'M';
    uint32_t file_size = 54 + img_size;
    memcpy(bmp + 2, &file_size, 4);
    uint32_t off = 54;
    memcpy(bmp + 10, &off, 4);
    uint32_t hdr_size = 40;
    memcpy(bmp + 14, &hdr_size, 4);
    memcpy(bmp + 18, &w, 4);
    int32_t neg_h = -(int32_t)h; /* top-down */
    memcpy(bmp + 22, &neg_h, 4);
    uint16_t planes = 1, bpp = 24;
    memcpy(bmp + 26, &planes, 2);
    memcpy(bmp + 28, &bpp, 2);
    uint32_t compression = 0;
    memcpy(bmp + 30, &compression, 4);
    memcpy(bmp + 34, &img_size, 4);
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *row = bmp + 54 + y * row_bytes;
        for (uint32_t x = 0; x < w; x++) {
            uint16_t v = px[y * w + x];
            row[x * 3 + 0] = (uint8_t)(((v & 0x1F) << 3) | ((v & 0x1F) >> 2)); /* B */
            row[x * 3 + 1] = (uint8_t)(((v >> 5 & 0x3F) << 2) | ((v >> 5 & 0x3F) >> 4)); /* G */
            row[x * 3 + 2] = (uint8_t)(((v >> 11 & 0x1F) << 3) | ((v >> 11 & 0x1F) >> 2)); /* R */
        }
    }
    free(pxbuf);
    *out = bmp;
    *len = 54 + img_size;
    return ESP_OK;
}

void display_manager_tick(void) {
    if (!s_inited) return;
    time_t t = time(NULL);
    struct tm tmv;
    bool have_time = localtime_r(&t, &tmv) && tmv.tm_year >= 124; /* 2024+ */
    int pct = -1;
    bool charging = false;
    if (s_adc) {
        /* Average 16 samples, then low-pass across ticks: a single raw
         * sample flips the displayed percent between adjacent values
         * (e.g. 79 <-> 80) whenever the voltage sits on a boundary. */
        int sum = 0, ok = 0;
        for (int i = 0; i < 16; i++) {
            int raw = 0;
            if (adc_oneshot_read(s_adc, ADC_CHANNEL_0, &raw) == ESP_OK) { sum += raw; ok++; }
        }
        if (ok > 0) {
            float vpin;
            if (s_adc_cali) {
                int mv = 0;
                if (adc_cali_raw_to_voltage(s_adc_cali, sum / ok, &mv) == ESP_OK) vpin = mv / 1000.0f;
                else vpin = (float)(sum / ok) / 4095.0f * 3.3f;
            } else {
                vpin = (float)(sum / ok) / 4095.0f * 3.3f;
            }
            float vbat = vpin * 2.0f; /* assumed 1:2 divider */
            s_batt_ema = (s_batt_ema < 0) ? vbat : s_batt_ema * 0.75f + vbat * 0.25f;
            pct = battery_percent_from_voltage(s_batt_ema);
            charging = gpio_get_level(BATTERY_CHARGING_PIN) == 1;
        }
    }
    if (!lvgl_port_lock(0)) return;
    if (have_time) {
        static const char *months[] = { "gen", "feb", "mar", "abr", "mai", "jun",
                                        "jul", "ago", "set", "oct", "nov", "des" };
        char buf[16];
        snprintf(buf, sizeof(buf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
        if (s_time_label) lv_label_set_text(s_time_label, buf);
        if (s_date_label) {
            char dbuf[20];
            snprintf(dbuf, sizeof(dbuf), "%d %s %d", tmv.tm_mday,
                     months[tmv.tm_mon], tmv.tm_year + 1900);
            lv_label_set_text(s_date_label, dbuf);
        }
    }
    update_wifi_widget(wifi_manager_get_rssi(), wifi_manager_is_connected());
    if (pct >= 0) update_battery_widget(pct, charging);
    if (s_wifi_scr && lv_screen_active() == s_wifi_scr) refresh_wifi_screen();
    if ((s_iw_scr && lv_screen_active() == s_iw_scr) ||
        (s_id_scr && lv_screen_active() == s_id_scr)) refresh_info_screens();
    lvgl_port_unlock();
}
