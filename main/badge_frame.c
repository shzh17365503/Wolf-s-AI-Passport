// main/badge_frame.c —— 电子工牌的分带渲染原语实现。
//
// frame.h 声明的 band_* 接口原本实现在相册的 app.c 中;本工牌工程不编译整套相册,
// 故把 demo_badge 依赖的自包含部分(条带缓冲 + band_pixel/fill/clear/flush)独立成
// 此文件。band_flush 复用 ST7789 的 esp_lcd 直写(暂停 LVGL 后绕过渲染),与相册一致。
#include <stdlib.h>
#include "frame.h"
#include "app_config.h"
#include "bsp_display.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"

uint16_t *g_band;     /* 分带缓冲(AFC_BAND_W x AFC_BAND_H):仅在工牌运行时堆分配 */
int g_band_top;       /* 当前条带绝对起始行 */

esp_err_t frame_alloc(void)
{
    if (g_band) return ESP_OK;            /* 已分配,重复进入时复用 */
    g_band = (uint16_t *)calloc(AFC_BAND_PIXELS, sizeof(uint16_t));
    return g_band ? ESP_OK : ESP_ERR_NO_MEM;
}

void frame_free(void)
{
    free(g_band);
    g_band = NULL;
}

void band_begin(int band_index)
{
    g_band_top = band_index * AFC_BAND_H;
}

void band_pixel(int x, int y, uint16_t c)
{
    if (x < 0 || x >= AFC_LCD_W) return;
    if (y < g_band_top || y >= g_band_top + AFC_BAND_H) return;
    g_band[(y - g_band_top) * AFC_LCD_W + x] = c;
}

void band_fill(int x0, int y0, int x1, int y1, uint16_t c)
{
    int yl = y0 < g_band_top ? g_band_top : y0;
    int yh = y1 > g_band_top + AFC_BAND_H ? g_band_top + AFC_BAND_H : y1;
    if (yl < 0) yl = 0;
    if (yh > AFC_LCD_H) yh = AFC_LCD_H;
    if (x0 < 0) x0 = 0;
    if (x1 > AFC_LCD_W) x1 = AFC_LCD_W;
    for (int y = yl; y < yh; y++)
        for (int x = x0; x < x1; x++)
            g_band[(y - g_band_top) * AFC_LCD_W + x] = c;
}

void band_clear(uint16_t c)
{
    for (int i = 0; i < AFC_BAND_PIXELS; i++) g_band[i] = c;
}

void band_flush(void)
{
    esp_lcd_panel_draw_bitmap(bsp_display_panel(), 0, g_band_top,
                              AFC_LCD_W, g_band_top + AFC_BAND_H, g_band);
    /* draw_bitmap 为异步 DMA 传输,返回后 DMA 仍在读取 g_band。发送 ST7789
     * NOP(0x00)指令:esp_lcd_panel_io_tx_param 会阻塞等待所有排队的分带颜色
     * 传输完成后再发命令,确保复用 g_band 不会覆盖正在传输的数据。 */
    esp_lcd_panel_io_tx_param(bsp_display_io(), 0x00, NULL, 0);
}