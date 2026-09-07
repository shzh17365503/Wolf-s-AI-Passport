#include <stdint.h>
#include <string.h>
#include "ui.h"
#include "ui_font.h"

void ui_fill(uint16_t *fb, int32_t w, int32_t h, uint16_t color)
{
    for (int32_t i = 0; i < w * h; i++) fb[i] = color;
}

static void put_px(uint16_t *fb, int32_t w, int32_t h, int32_t x, int32_t y, uint16_t c)
{
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    fb[y * w + x] = c;
}

int ui_draw_char(uint16_t *fb, int32_t w, int32_t h, int32_t x, int32_t y,
                 char c, uint16_t fg, uint16_t bg)
{
    for (int32_t ry = 0; ry < UI_FONT_H; ry++) {
        uint8_t bits = ui_glyph_row(c, (uint8_t)ry);
        for (int32_t cx = 0; cx < UI_FONT_W; cx++) {
            uint16_t v = (bits & (1u << (4 - cx))) ? fg : bg;
            if (v == bg) continue;          /* 背景不写，避免覆盖已画内容 */
            put_px(fb, w, h, x + cx, y + ry, v);
        }
    }
    return x + UI_FONT_W + 1;
}

int ui_draw_string(uint16_t *fb, int32_t w, int32_t h, int32_t x, int32_t y,
                   const char *s, uint16_t fg, uint16_t bg)
{
    while (*s) {
        x = ui_draw_char(fb, w, h, x, y, *s++, fg, bg);
    }
    return x;
}