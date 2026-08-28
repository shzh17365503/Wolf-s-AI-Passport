#pragma once

#include "lvgl.h"

#define UI_SKY        0x1689E8
#define UI_SKY_DARK   0x0872C9
#define UI_INK        0x17202A
#define UI_PAPER      0xF4F4EA
#define UI_GRASS      0x82BE2D
#define UI_GRASS_DARK 0x55951D
#define UI_YELLOW     0xFFD928
#define UI_ORANGE     0xFFB23E
#define UI_RED        0xE43B2F
#define UI_MUTED      0xD9E7EC

// 深色主题配色
#define UI_DARK_BG    0x0D1B2A   // 深蓝背景
#define UI_DARK_PANEL 0x1A3A5C   // 卡片背景(未选中)
#define UI_DARK_BORDER 0x2A6090  // 卡片边框

lv_obj_t *ui_pixel_screen_create(const char *title);
lv_obj_t *ui_pixel_panel_create(lv_obj_t *parent, int x, int y, int w, int h,
                                uint32_t color);
lv_obj_t *ui_pixel_label(lv_obj_t *parent, const char *text,
                         const lv_font_t *font, uint32_t color);
lv_obj_t *ui_pixel_mascot_create(lv_obj_t *parent, int x, int y);
void ui_pixel_mascot_jump(lv_obj_t *mascot);
lv_obj_t *ui_pixel_avatar_create(lv_obj_t *parent, int x, int y);
void ui_pixel_set_selected(lv_obj_t *panel, bool selected, bool enabled);
