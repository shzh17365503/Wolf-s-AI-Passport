// main/text.h —— 16x16 中英文字绘制（UTF-8 解码 + 点阵渲染）
#pragma once
#include <stdint.h>

int text_draw(uint16_t *fb, int32_t w, int32_t h, int32_t x, int32_t y,
              const char *utf8, uint16_t fg, uint16_t bg);
int text_width(const char *utf8);   /* 字符串像素宽度 */