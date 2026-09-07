#include <stdio.h>
#include <string.h>
#include "app_config.h"
#include "screen_ui.h"
#include "frame.h"
#include "text.h"

#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define LCD_COLOR(r, g, b) ((uint16_t)((RGB565((r), (g), (b)) << 8) | (RGB565((r), (g), (b)) >> 8)))

enum {
    C_BG = LCD_COLOR(244, 248, 247),
    C_SURFACE = LCD_COLOR(255, 255, 255),
    C_INK = LCD_COLOR(24, 35, 42),
    C_MUTED = LCD_COLOR(101, 118, 123),
    C_LINE = LCD_COLOR(216, 228, 226),
    C_CORAL = LCD_COLOR(239, 91, 94),
    C_CORAL_PALE = LCD_COLOR(253, 231, 228),
    C_TEAL = LCD_COLOR(39, 166, 154),
    C_TEAL_PALE = LCD_COLOR(218, 244, 237),
    C_YELLOW = LCD_COLOR(248, 195, 67),
    C_BLUE = LCD_COLOR(71, 111, 224),
    C_BLUE_PALE = LCD_COLOR(224, 235, 252),
    C_SHADOW = LCD_COLOR(50, 62, 68),
};

/* 所有绘制都落到"当前条带"g_band,坐标用整屏绝对值,由 band_* 自动裁剪 */
static void fill_rect(int x0, int y0, int x1, int y1, uint16_t color)
{
    band_fill(x0, y0, x1, y1, color);
}

static void fill_round_rect(int x0, int y0, int x1, int y1,
                            int radius, uint16_t color)
{
    if (radius < 1) {
        band_fill(x0, y0, x1, y1, color);
        return;
    }
    const int left = x0 + radius;
    const int right = x1 - radius - 1;
    const int top = y0 + radius;
    const int bottom = y1 - radius - 1;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            int cx = x < left ? left : (x > right ? right : x);
            int cy = y < top ? top : (y > bottom ? bottom : y);
            int dx = x - cx;
            int dy = y - cy;
            if (dx * dx + dy * dy <= radius * radius) band_pixel(x, y, color);
        }
    }
}

static void fill_circle(int cx, int cy, int radius, uint16_t color)
{
    for (int y = -radius; y <= radius; y++)
        for (int x = -radius; x <= radius; x++)
            if (x * x + y * y <= radius * radius) band_pixel(cx + x, cy + y, color);
}

static void draw_text(int x, int y, const char *text, uint16_t color)
{
    band_text(x, y, text, color);
}

static void draw_center(int y, const char *text, uint16_t color)
{
    band_center(y, text, color);
}

static void draw_brand_mark(int x, int y)
{
    fill_round_rect(x, y + 4, x + 9, y + 20, 3, C_CORAL);
    fill_round_rect(x + 9, y, x + 18, y + 20, 3, C_TEAL);
    fill_round_rect(x + 18, y + 7, x + 27, y + 20, 3, C_YELLOW);
}

static void draw_photo_art(int y)
{
    fill_round_rect(48, y + 15, 155, y + 91, 9, C_CORAL);
    fill_round_rect(84, y + 5, 192, y + 84, 9, C_TEAL);
    fill_round_rect(61, y, 178, y + 91, 9, C_SHADOW);
    fill_round_rect(59, y - 3, 176, y + 88, 9, C_SURFACE);
    fill_round_rect(70, y + 8, 165, y + 68, 6, C_BLUE_PALE);
    fill_circle(143, y + 25, 7, C_YELLOW);
    for (int row = 0; row < 25; row++) {
        int half = row;
        fill_rect(79 + half, y + 57 - row, 116, y + 58 - row, C_TEAL);
        fill_rect(116, y + 58 - row, 158 - half / 2, y + 59 - row, C_BLUE);
    }
    fill_round_rect(91, y + 75, 144, y + 80, 2, C_CORAL_PALE);
}

static void draw_ssid(const char *ssid)
{
    if (!ssid) ssid = "FoloToy-Gallery";
    if (text_width(ssid) <= 204) {
        draw_center(227, ssid, C_INK);
        return;
    }
    const char *split = strrchr(ssid, '-');
    if (!split || split == ssid) {
        draw_center(227, "FoloToy-Gallery", C_INK);
        return;
    }
    char first[32];
    size_t first_len = (size_t)(split - ssid);
    if (first_len >= sizeof(first)) first_len = sizeof(first) - 1;
    memcpy(first, ssid, first_len);
    first[first_len] = '\0';
    draw_center(221, first, C_INK);
    draw_center(240, split + 1, C_CORAL);
}

void screen_ui_render_guide(const char *ssid, bool settings_selected)
{
    band_fill(0, 0, AFC_LCD_W, AFC_LCD_H, C_BG);
    draw_brand_mark(12, 8);
    draw_text(45, 12, AFC_APP_NAME, C_INK);

    draw_photo_art(43);
    draw_center(143, "等待第一张照片", C_INK);
    draw_center(167, "用手机上传照片", C_MUTED);

    fill_round_rect(12, 195, 228, 281, 9, C_SURFACE);
    fill_round_rect(23, 205, 43, 225, 6, C_TEAL_PALE);
    fill_rect(28, 211, 38, 220, C_TEAL);
    draw_text(52, 207, "连接热点", C_MUTED);
    draw_ssid(ssid);
    fill_rect(24, 263, 216, 264, C_LINE);
    draw_center(242, "在浏览器打开 192.168.4.1", C_INK);

    /* 光标互选菜单:上/下移动光标,短按 OK 进入设置 */
    draw_center(272, "上/下选择  短按OK进入设置", C_MUTED);
    if (settings_selected) {
        fill_round_rect(12, 289, 228, 316, 8, C_CORAL);
        draw_center(295, "设置", C_SURFACE);
    } else {
        fill_round_rect(12, 289, 228, 316, 8, C_CORAL_PALE);
        draw_center(295, "设置", C_INK);
    }
}

static uint16_t item_color(settings_item_t item)
{
    static const uint16_t colors[SETTINGS_COUNT] = {
        C_TEAL, C_YELLOW, C_BLUE, C_CORAL, C_TEAL,
        C_CORAL, C_YELLOW, C_BLUE, C_CORAL, C_BLUE, C_MUTED
    };
    return colors[item];
}

static void draw_item_icon(settings_item_t item, int x, int y,
                           uint16_t fg, uint16_t bg)
{
    fill_round_rect(x, y, x + 22, y + 22, 6, bg);
    if (item == SETTINGS_BATTERY) {
        fill_rect(x + 5, y + 7, x + 16, y + 16, fg);
        fill_rect(x + 16, y + 10, x + 19, y + 14, fg);
        fill_rect(x + 7, y + 9, x + 14, y + 14, bg);
        fill_rect(x + 7, y + 9, x + 12, y + 14, fg);
    } else if (item == SETTINGS_BRIGHTNESS) {
        fill_circle(x + 11, y + 11, 4, fg);
        fill_rect(x + 10, y + 3, x + 12, y + 6, fg);
        fill_rect(x + 10, y + 16, x + 12, y + 19, fg);
        fill_rect(x + 3, y + 10, x + 6, y + 12, fg);
        fill_rect(x + 16, y + 10, x + 19, y + 12, fg);
    } else if (item == SETTINGS_SLEEP) {
        fill_circle(x + 10, y + 10, 7, fg);
        fill_circle(x + 14, y + 7, 7, bg);
    } else if (item == SETTINGS_ROTATE) {
        fill_round_rect(x + 4, y + 5, x + 18, y + 17, 3, fg);
        for (int row = 0; row < 7; row++)
            fill_rect(x + 9, y + 8 + row, x + 9 + row / 2 + 1, y + 9 + row, bg);
    } else if (item == SETTINGS_STORAGE) {
        fill_round_rect(x + 5, y + 5, x + 17, y + 18, 3, fg);
        fill_rect(x + 7, y + 8, x + 15, y + 10, bg);
        fill_circle(x + 11, y + 14, 2, bg);
    } else if (item == SETTINGS_AUDIO_PLAYER) {
        fill_rect(x + 6, y + 5, x + 9, y + 18, fg);
        fill_rect(x + 9, y + 5, x + 16, y + 8, fg);
        fill_circle(x + 6, y + 18, 3, fg);
        fill_circle(x + 15, y + 9, 3, fg);
    } else if (item == SETTINGS_AUDIO_VOLUME) {
        fill_rect(x + 6, y + 8, x + 8, y + 15, fg);
        fill_rect(x + 8, y + 6, x + 13, y + 17, fg);
        fill_rect(x + 15, y + 8, x + 17, y + 15, fg);
    } else if (item == SETTINGS_AUDIO_MODE) {
        fill_round_rect(x + 5, y + 7, x + 17, y + 15, 2, fg);
        fill_rect(x + 8, y + 5, x + 10, y + 8, fg);
        fill_rect(x + 13, y + 5, x + 15, y + 8, fg);
    } else if (item == SETTINGS_AUDIO_SCREEN_OFF) {
        fill_circle(x + 10, y + 10, 7, fg);
        fill_circle(x + 14, y + 7, 7, bg);
        fill_rect(x + 15, y + 15, x + 19, y + 18, fg);
    } else if (item == SETTINGS_ABOUT) {
        fill_circle(x + 11, y + 11, 7, fg);
        fill_rect(x + 10, y + 9, x + 12, y + 16, bg);
        fill_circle(x + 11, y + 6, 1, bg);
    } else {
        fill_rect(x + 5, y + 10, x + 17, y + 12, fg);
        fill_rect(x + 5, y + 10, x + 10, y + 7, fg);
        fill_rect(x + 5, y + 10, x + 10, y + 15, fg);
    }
}

static void render_about(void)
{
    band_fill(0, 0, AFC_LCD_W, AFC_LCD_H, C_BG);
    draw_brand_mark(12, 8);
    draw_text(48, 12, "关于", C_INK);

    fill_round_rect(51, 57, 189, 171, 12, C_CORAL_PALE);
    fill_round_rect(66, 73, 174, 154, 10, C_SURFACE);
    fill_round_rect(78, 86, 162, 141, 6, C_BLUE_PALE);
    fill_circle(143, 101, 7, C_YELLOW);
    for (int row = 0; row < 21; row++) {
        fill_rect(84 + row, 132 - row, 117, 133 - row, C_TEAL);
        fill_rect(117, 133 - row, 154 - row / 2, 134 - row, C_BLUE);
    }

    draw_center(188, AFC_APP_NAME, C_INK);
    fill_round_rect(84, 214, 156, 240, 8, C_TEAL_PALE);
    draw_center(220, AFC_APP_VERSION, C_TEAL);
    draw_center(253, "开发者", C_MUTED);
    draw_center(276, AFC_APP_DEVELOPER, C_INK);
    fill_round_rect(12, 293, 228, 316, 8, C_CORAL_PALE);
    draw_center(297, "OK 返回", C_INK);
}

void screen_ui_render_settings(const screen_ui_settings_t *view)
{
    if (view->about_open) {
        render_about();
        return;
    }

    band_fill(0, 0, AFC_LCD_W, AFC_LCD_H, C_BG);
    draw_brand_mark(10, 8);
    draw_text(44, 12, "设备设置", C_INK);
    draw_text(160, 12, AFC_APP_VERSION, C_MUTED);

    const char *labels[SETTINGS_COUNT] = {
        "电量", "亮度", "息屏", "轮播", "存储",
        "音乐播放", "音量", "音乐模式", "息屏播", "关于", "返回"
    };
    char values[SETTINGS_COUNT][16] = {{0}};
    if (view->battery_percent < 0) snprintf(values[SETTINGS_BATTERY], sizeof(values[0]), "--");
    else snprintf(values[SETTINGS_BATTERY], sizeof(values[0]), "%d%%", view->battery_percent);
    snprintf(values[SETTINGS_BRIGHTNESS], sizeof(values[0]), "%u", (unsigned)view->brightness);
    snprintf(values[SETTINGS_SLEEP], sizeof(values[0]), "%s", view->sleep_name);
    snprintf(values[SETTINGS_ROTATE], sizeof(values[0]), "%s", view->rotate_name);
    uint32_t storage_percent = view->storage_percent > 100 ? 100 : view->storage_percent;
    snprintf(values[SETTINGS_STORAGE], sizeof(values[0]), "%lu%%", (unsigned long)storage_percent);
    snprintf(values[SETTINGS_AUDIO_PLAYER], sizeof(values[0]), ">");
    snprintf(values[SETTINGS_AUDIO_VOLUME], sizeof(values[0]), "%u", (unsigned)view->music_volume);
    snprintf(values[SETTINGS_AUDIO_MODE], sizeof(values[0]), "%s", view->music_mode_name);
    snprintf(values[SETTINGS_AUDIO_SCREEN_OFF], sizeof(values[0]), "%s", view->music_screen_off ? "ON" : "OFF");
    snprintf(values[SETTINGS_ABOUT], sizeof(values[0]), ">");

    const int visible_rows = 10;
    int first = view->selected >= visible_rows ? SETTINGS_COUNT - visible_rows : 0;
    for (int row = 0; row < visible_rows; row++) {
        int i = first + row;
        const int y = 40 + row * 23;
        const bool selected = view->selected == (settings_item_t)i;
        uint16_t fg = selected ? C_SURFACE : C_INK;
        uint16_t icon_fg = selected ? C_CORAL : item_color((settings_item_t)i);
        uint16_t icon_bg = selected ? C_SURFACE : C_SURFACE;
        if (selected) fill_round_rect(8, y, 232, y + 22, 7, C_CORAL);
        else fill_rect(48, y + 22, 224, y + 23, C_LINE);
        draw_item_icon((settings_item_t)i, 16, y, icon_fg, icon_bg);
        draw_text(50, y + 4, labels[i], fg);
        if (values[i][0]) {
            int vx = 218 - text_width(values[i]);
            draw_text(vx, y + 4, values[i], fg);
        }
    }

    band_fill(0, 271, AFC_LCD_W, AFC_LCD_H, C_BG);
    fill_round_rect(8, 275, 232, 316, 8, C_CORAL_PALE);
    if (view->editing) {
        draw_center(280, "UP/DOWN 调整", C_INK);
        draw_center(299, "OK保存  长按OK返回", C_MUTED);
    } else {
        draw_center(280, "UP/DOWN 选择", C_INK);
        draw_center(299, "OK进入  长按OK返回", C_MUTED);
    }
}

void screen_ui_render_music(const screen_ui_music_t *view)
{
    band_fill(0, 0, AFC_LCD_W, AFC_LCD_H, C_BG);
    draw_brand_mark(10, 8);
    draw_text(44, 12, "音乐播放", C_INK);

    fill_round_rect(30, 58, 210, 202, 14, C_BLUE_PALE);
    fill_circle(120, 119, 43, view->playing ? C_TEAL : C_CORAL);
    if (view->playing) {
        fill_rect(105, 96, 114, 143, C_SURFACE);
        fill_rect(126, 96, 135, 143, C_SURFACE);
    } else {
        for (int dx = 0; dx <= 38; dx++) {
            int half_height = 21 - dx * 21 / 38;
            fill_rect(105 + dx, 120 - half_height,
                      106 + dx, 121 + half_height, C_SURFACE);
        }
    }

    draw_center(164, view->error ? "操作失败" :
                (view->playing ? "播放中" : "已暂停"),
                view->error ? C_CORAL : C_INK);
    char track[32];
    if (view->track_count == 0) {
        snprintf(track, sizeof(track), "没有音乐");
    } else {
        int32_t current = view->current_index;
        if (current < 0 || (uint32_t)current >= view->track_count) current = 0;
        snprintf(track, sizeof(track), "音乐 %ld / %lu",
                 (long)current + 1, (unsigned long)view->track_count);
    }
    draw_center(211, track, C_INK);

    char detail[40];
    snprintf(detail, sizeof(detail), "音量 %u   模式 %s",
             (unsigned)view->volume, view->mode_name ? view->mode_name : "LOOP");
    draw_center(237, detail, C_MUTED);

    fill_round_rect(8, 268, 232, 316, 8, C_CORAL_PALE);
    draw_center(274, "UP上一首  DOWN下一首", C_INK);
    draw_center(296, "OK播放/暂停  长按OK返回", C_MUTED);
}

void screen_ui_render_notice(bool enabled, const char *interval_name)
{
    fill_round_rect(13, 239, 229, 307, 10, C_SHADOW);
    fill_round_rect(10, 236, 226, 304, 10, C_SURFACE);

    uint16_t accent = enabled ? C_TEAL : C_CORAL;
    uint16_t pale = enabled ? C_TEAL_PALE : C_CORAL_PALE;
    fill_circle(42, 270, 20, pale);
    if (enabled) {
        for (int row = 0; row < 17; row++)
            fill_rect(36, 261 + row, 36 + row / 2 + 2, 262 + row, accent);
    } else {
        fill_round_rect(34, 260, 39, 280, 2, accent);
        fill_round_rect(45, 260, 50, 280, 2, accent);
    }

    draw_text(72, 249, enabled ? "轮播已开启" : "轮播已暂停", C_INK);
    if (enabled && interval_name) {
        char detail[24];
        snprintf(detail, sizeof(detail), "每 %s 切换", interval_name);
        draw_text(72, 274, detail, C_MUTED);
    } else {
        draw_text(72, 274, "按 OK 再次开启", C_MUTED);
    }
}