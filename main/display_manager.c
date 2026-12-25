#include "display_manager.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_gc9a01.h"
#include "esp_lvgl_port.h"
#include "esp_lvgl_port_disp.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "lvgl.h"
#include "board_config.h"
#include "wifi_manager.h"

static const char *TAG = "display";

static bool s_inited = false;
static face_state_t s_state = FACE_IDLE;
static lv_obj_t *s_time_label = NULL;
static lv_obj_t *s_wifi_label = NULL;
static lv_obj_t *s_batt_label = NULL;
static lv_obj_t *s_text_label = NULL;
static lv_obj_t *s_eye_l = NULL;
static lv_obj_t *s_eye_r = NULL;
static lv_obj_t *s_mouth = NULL;
static char s_text_buf[512] = "";
static adc_oneshot_unit_handle_t s_adc = NULL;

static void apply_face(void) {
    if (!s_eye_l || !s_mouth) return;
    lv_color_t eye_col = lv_color_hex(0x66D9FF);
    int mouth_start = 20, mouth_end = 160;
    int eye_y = 92;
    switch (s_state) {
        case FACE_IDLE:      eye_col = lv_color_hex(0x66D9FF); mouth_start = 20;  mouth_end = 160; break;
        case FACE_LISTENING: eye_col = lv_color_hex(0x51FF8A); mouth_start = 70;  mouth_end = 110; break;
        case FACE_THINKING:  eye_col = lv_color_hex(0xFFD166); mouth_start = 80;  mouth_end = 100; eye_y = 88; break;
        case FACE_SPEAKING:  eye_col = lv_color_hex(0xFF9F43); mouth_start = 20;  mouth_end = 160; break;
        case FACE_HAPPY:     eye_col = lv_color_hex(0x51FF8A); mouth_start = 10;  mouth_end = 170; break;
        case FACE_SAD:       eye_col = lv_color_hex(0x6AB0FF); mouth_start = 200; mouth_end = 340; break;
        case FACE_SURPRISED: eye_col = lv_color_hex(0xFFFFFF); mouth_start = 60;  mouth_end = 120; break;
    }
    lv_obj_set_style_bg_color(s_eye_l, eye_col, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_eye_r, eye_col, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_mouth, eye_col, LV_PART_INDICATOR);
    lv_arc_set_start_angle(s_mouth, mouth_start);
    lv_arc_set_end_angle(s_mouth, mouth_end);
    lv_obj_set_y(s_eye_l, eye_y);
    lv_obj_set_y(s_eye_r, eye_y);
}

/* Single animation timer: blinking, speaking mouth, listening eye drift. */
static void anim_timer_cb(lv_timer_t *timer) {
    (void)timer;
    static int blink_count = 0;
    static int speak_phase = 0;
    static int listen_phase = 0;
    if (!s_eye_l) return;
    /* Blink every ~3 s (21 ticks of 140 ms), closed for 1 tick. */
    blink_count++;
    if (blink_count >= 21) {
        blink_count = 0;
        lv_obj_set_height(s_eye_l, 6);
        lv_obj_set_height(s_eye_r, 6);
    } else if (blink_count == 1) {
        lv_obj_set_height(s_eye_l, 34);
        lv_obj_set_height(s_eye_r, 34);
    }
    if (s_state == FACE_SPEAKING) {
        speak_phase = !speak_phase;
        lv_arc_set_end_angle(s_mouth, speak_phase ? 175 : 135);
    }
    if (s_state == FACE_LISTENING) {
        listen_phase = !listen_phase;
        lv_obj_set_x(s_eye_l, 72 + (listen_phase ? 4 : -4));
        lv_obj_set_x(s_eye_r, 138 + (listen_phase ? 4 : -4));
    } else {
        lv_obj_set_x(s_eye_l, 72);
        lv_obj_set_x(s_eye_r, 138);
    }
}

esp_err_t display_manager_init(void) {
    if (s_inited) return ESP_OK;
    /* Backlight: plain digital output, level HIGH (diagnostic: LEDC
     * PWM version left the screen dark). */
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
        gpio_config_t chg = { .pin_bit_mask = 1ULL << BATTERY_CHARGING_PIN, .mode = GPIO_MODE_INPUT,
                              .pull_up_en = GPIO_PULLUP_ENABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
                              .intr_type = GPIO_INTR_DISABLE };
        gpio_config(&chg);
    } else {
        s_adc = NULL;
    }

    if (!lvgl_port_lock(0)) return ESP_FAIL;
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B1026), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);

    s_time_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_time_label, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_time_label, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_align(s_time_label, LV_ALIGN_TOP_LEFT, 12, 8);
    lv_label_set_text(s_time_label, "--:--");

    s_wifi_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_wifi_label, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_wifi_label, lv_color_hex(0x9AD1FF), LV_PART_MAIN);
    lv_obj_align(s_wifi_label, LV_ALIGN_TOP_RIGHT, -12, 12);
    lv_label_set_text(s_wifi_label, "WiFi ...");

    /* Face: two eyes + mouth arc. */
    s_eye_l = lv_obj_create(scr);
    lv_obj_set_size(s_eye_l, 30, 34);
    lv_obj_set_pos(s_eye_l, 72, 92);
    lv_obj_set_style_bg_color(s_eye_l, lv_color_hex(0x66D9FF), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_eye_l, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_eye_l, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_eye_l, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_eye_l, LV_OBJ_FLAG_SCROLLABLE);

    s_eye_r = lv_obj_create(scr);
    lv_obj_set_size(s_eye_r, 30, 34);
    lv_obj_set_pos(s_eye_r, 138, 92);
    lv_obj_set_style_bg_color(s_eye_r, lv_color_hex(0x66D9FF), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_eye_r, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_eye_r, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_eye_r, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_clear_flag(s_eye_r, LV_OBJ_FLAG_SCROLLABLE);

    s_mouth = lv_arc_create(scr);
    lv_obj_set_size(s_mouth, 96, 48);
    lv_obj_set_pos(s_mouth, 72, 148);
    lv_arc_set_range(s_mouth, 0, 360);
    lv_obj_set_style_arc_width(s_mouth, 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_mouth, lv_color_hex(0x66D9FF), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(s_mouth, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_mouth, LV_OBJ_FLAG_SCROLLABLE);

    s_text_label = lv_label_create(scr);
    lv_obj_set_width(s_text_label, 210);
    lv_obj_set_style_text_font(s_text_label, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_text_label, lv_color_hex(0xDDDDDD), LV_PART_MAIN);
    lv_obj_set_style_text_align(s_text_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_label_set_long_mode(s_text_label, LV_LABEL_LONG_WRAP);
    lv_obj_align(s_text_label, LV_ALIGN_BOTTOM_MID, 0, -14);
    lv_label_set_text(s_text_label, "ElBola llest");

    s_batt_label = lv_label_create(scr);
    lv_obj_set_style_text_font(s_batt_label, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_batt_label, lv_color_hex(0xFFD166), LV_PART_MAIN);
    lv_obj_align(s_batt_label, LV_ALIGN_BOTTOM_LEFT, 12, -14);
    lv_label_set_text(s_batt_label, "🔋 --%");

    apply_face();
    lv_timer_create(anim_timer_cb, 140, NULL);
    lvgl_port_unlock();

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
    if (!s_inited) return;
    s_state = state;
    if (!lvgl_port_lock(0)) return;
    apply_face();
    lvgl_port_unlock();
}

void display_manager_set_text(const char *text) {
    if (!s_inited || !text) return;
    strncpy(s_text_buf, text, sizeof(s_text_buf) - 1);
    s_text_buf[sizeof(s_text_buf) - 1] = '\0';
    if (!lvgl_port_lock(0)) return;
    if (s_text_label) lv_label_set_text(s_text_label, s_text_buf);
    lvgl_port_unlock();
}

void display_manager_set_battery(int percent, bool charging) {
    if (!s_inited) return;
    if (!lvgl_port_lock(0)) return;
    if (s_batt_label) {
        char buf[24];
        snprintf(buf, sizeof(buf), "%s %d%%", charging ? "⚡" : "🔋", percent);
        lv_label_set_text(s_batt_label, buf);
    }
    lvgl_port_unlock();
}

void display_manager_set_wifi(int rssi, bool connected) {
    if (!s_inited) return;
    if (!lvgl_port_lock(0)) return;
    if (s_wifi_label) {
        char buf[32];
        if (connected) snprintf(buf, sizeof(buf), "WiFi %d dBm", rssi);
        else snprintf(buf, sizeof(buf), "Sense WiFi");
        lv_label_set_text(s_wifi_label, buf);
    }
    lvgl_port_unlock();
}

void display_manager_tick(void) {
    if (!s_inited) return;
    time_t t = time(NULL);
    struct tm tmv;
    if (localtime_r(&t, &tmv) && tmv.tm_year >= 124) { /* 2024+ */
        char buf[16];
        snprintf(buf, sizeof(buf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
        if (lvgl_port_lock(0)) {
            if (s_time_label) lv_label_set_text(s_time_label, buf);
            lvgl_port_unlock();
        }
    }
    if (s_adc) {
        int raw = 0;
        if (adc_oneshot_read(s_adc, ADC_CHANNEL_0, &raw) == ESP_OK) {
            float vbat = (float)raw / 4095.0f * 3.3f * 2.0f; /* assumed 1:2 divider */
            int pct = (int)((vbat - 3.3f) / (4.2f - 3.3f) * 100.0f);
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            bool charging = gpio_get_level(BATTERY_CHARGING_PIN) == 1;
            static int tick_count = 0;
            if (++tick_count % 5 == 0)
                ESP_LOGI(TAG, "bateria raw=%d v=%.2f pct=%d charging=%d", raw, (double)vbat, pct, (int)charging);
            display_manager_set_battery(pct, charging);
        }
    }
    display_manager_set_wifi(wifi_manager_get_rssi(), wifi_manager_is_connected());
}
