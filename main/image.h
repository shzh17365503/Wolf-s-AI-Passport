// main/image.h —— 分带读照片并整屏绘制
#pragma once
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_types.h"

esp_err_t image_show(esp_lcd_panel_handle_t panel, uint32_t idx);