#pragma once
#include <stdint.h>

#define UI_FONT_W 5
#define UI_FONT_H 7

void ui_fill(uint16_t *fb, int32_t w, int32_t h, uint16_t color);
int  ui_draw_char(uint16_t *fb, int32_t w, int32_t h, int32_t x, int32_t y,
                  char c, uint16_t fg, uint16_t bg);   /* 返回新的 x 坐标 */
int  ui_draw_string(uint16_t *fb, int32_t w, int32_t h, int32_t x, int32_t y,
                    const char *s, uint16_t fg, uint16_t bg); /* 返回新 x */