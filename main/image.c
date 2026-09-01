// main/image.c —— 分带读取照片并逐带刷屏（不持有整帧 150KB 缓冲）
#include "esp_log.h"
#include "esp_lcd_panel_ops.h"
#include "bsp_pins.h"
#include "app_config.h"
#include "photo_store.h"
#include "frame.h"

static const char *TAG = "image";

_Static_assert(AFC_LCD_W == BSP_LCD_W && AFC_LCD_H == BSP_LCD_H,
               "AFC_LCD size must match BSP_LCD size");

esp_err_t image_show(esp_lcd_panel_handle_t panel, uint32_t idx)
{
    (void)panel;
    for (int b = 0; b < AFC_BAND_COUNT; b++) {
        band_begin(b);
        esp_err_t err = photo_store_load_band(idx, g_band, (uint16_t)g_band_top);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "load band %d fail: %s", b, esp_err_to_name(err));
            return err;
        }
        /* ST7789 经 SPI 接收 16bit RGB565 时高字节在前，而 esp_lcd 颜色数据按内存序
         * (低字节在前)直发。文件里存的是自然序 RGB565，这里逐像素交换高低字节以显示
         * 正确颜色，并顺带修正既有照片。只处理当前条带即可。 */
        for (int i = 0; i < AFC_BAND_PIXELS; i++)
            g_band[i] = (uint16_t)((g_band[i] << 8) | (g_band[i] >> 8));
        band_flush();
    }
    return ESP_OK;
}