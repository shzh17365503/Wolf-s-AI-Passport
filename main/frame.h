// main/frame.h —— 分带渲染缓冲（降低 RAM 峰值）
//
// 整屏(240x320)在逻辑上切成 AFC_BAND_COUNT 条带，渲染时只持有其中一条带的
// 堆缓冲(g_band, 240*80*2 = 40KB)。所有绘制原语都相对"当前条带"g_band_top 裁剪，
// 这样每个界面只需循环 AFC_BAND_COUNT 次、逐带绘制并 flush 即渲染完整屏。
#pragma once
#include <stdint.h>
#include "esp_err.h"
#include "app_config.h"

// 每条带缓冲：heap 分配，仅相册运行时占有（240*80*2 = 40KB）
extern uint16_t *g_band;
extern int g_band_top;   /* 当前所渲染条带的绝对起始行 y */

// 分配/释放条带缓冲（在 FAT/WiFi 初始化完成后调用）
esp_err_t frame_alloc(void);
void frame_free(void);

// 切换到指定条带（band_index ∈ [0, AFC_BAND_COUNT)），并据此更新 g_band_top
void band_begin(int band_index);

// ---- 相对"当前条带"的绘制原语（坐标均为整屏绝对坐标，自动按条带裁剪/偏移）----
void band_pixel(int x, int y, uint16_t c);
void band_fill(int x0, int y0, int x1, int y1, uint16_t c);  /* [x0,x1) x [y0,y1) 实心 */
void band_clear(uint16_t c);                                  /* 填充整条带 */
void band_text(int x, int y, const char *s, uint16_t fg);     /* 绝对坐标文本 */
void band_center(int y, const char *s, uint16_t fg);          /* 绝对坐标居中文本 */
void band_flush(void);                                        /* 把当前条带刷到屏幕 */