#pragma once
/* Custom LVGL 9 fonts with Latin-1 accents (auto-generated).
 * Regenerate with: python tools/gen_elbola_font.py */
#include <lvgl.h>
#include <stdint.h>

typedef struct {
    uint16_t codepoint;
    uint16_t adv_w;
    uint16_t box_w;
    uint16_t box_h;
    int16_t ofs_x;
    int16_t ofs_y;
    uint32_t bitmap_offset;
} elbola_glyph_t;

typedef struct {
    const elbola_glyph_t *glyphs;
    uint32_t count;
    const uint8_t *bitmap;
} elbola_font_set_t;

extern const lv_font_t elbola_font_14;
extern const lv_font_t elbola_font_16;
extern const lv_font_t elbola_font_20;
