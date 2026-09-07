// main/text.c
#include <stdint.h>
#include "text.h"
#include "text_font.h"

static void put_px(uint16_t *fb, int32_t w, int32_t h, int32_t x, int32_t y, uint16_t c)
{
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    fb[y * w + x] = c;
}

/* 返回消费的字节数，codepoint 写入 *cp */
static int utf8_decode(const char *s, uint32_t *cp)
{
    const unsigned char *p = (const unsigned char *)s;
    if (p[0] < 0x80) { *cp = p[0]; return 1; }
    if ((p[0] & 0xE0) == 0xC0) { *cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); return 2; }
    if ((p[0] & 0xF0) == 0xE0) { *cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); return 3; }
    *cp = ' '; return 1;
}

static int char_advance(uint32_t code)
{
    return (code < 0x80) ? TEXT_ASCII_ADVANCE : TEXT_CJK_ADVANCE;
}

static void text_glyph(uint16_t *fb, int32_t w, int32_t h, int32_t x, int32_t y,
                       uint32_t code, uint16_t fg)
{
    const uint16_t *rows = text_find(code);
    if (!rows) return;
    for (int32_t ry = 0; ry < TEXT_G_H; ry++) {
        uint16_t bits = rows[ry];
        for (int32_t cx = 0; cx < TEXT_G_W; cx++) {
            if (bits & (1u << (15 - cx))) put_px(fb, w, h, x + cx, y + ry, fg);
        }
    }
}

int text_draw(uint16_t *fb, int32_t w, int32_t h, int32_t x, int32_t y,
              const char *utf8, uint16_t fg, uint16_t bg)
{
    (void)bg;
    while (*utf8) {
        uint32_t code;
        int n = utf8_decode(utf8, &code);
        text_glyph(fb, w, h, x, y, code, fg);
        x += char_advance(code);
        utf8 += n;
    }
    return x;
}

int text_width(const char *utf8)
{
    int w = 0;
    while (*utf8) {
        uint32_t code;
        int n = utf8_decode(utf8, &code);
        w += char_advance(code);
        utf8 += n;
    }
    return w;
}
