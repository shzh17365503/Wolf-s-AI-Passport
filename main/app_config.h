#pragma once
#include <stdint.h>

#define AFC_LCD_W        240
#define AFC_LCD_H        320
#define AFC_FRAME_PIXELS (AFC_LCD_W * AFC_LCD_H)
#define AFC_FRAME_BYTES  (AFC_FRAME_PIXELS * 2)

/* 分带渲染:整屏分成若干条带,每次只持有其中一条带的缓冲,降低 RAM 峰值 */
#define AFC_BAND_H        80
#define AFC_BAND_COUNT    (AFC_LCD_H / AFC_BAND_H)   /* 4 条带 */
#define AFC_BAND_PIXELS   (AFC_LCD_W * AFC_BAND_H)   /* 240*80=19200, 40KB RAM */

#define AFC_WIFI_MAX_CONNECTIONS 1
#define AFC_WIFI_CHANNEL 1
#define AFC_WIFI_COMPAT_LEGACY 1

#define AFC_APP_NAME      "FoloToy-Gallery"
#define AFC_APP_VERSION   "V1.4.0"
#define AFC_APP_DEVELOPER "PhoenixZHC"

#define AFC_BRIGHTNESS_MIN   10
#define AFC_BRIGHTNESS_MAX   100
#define AFC_BRIGHTNESS_STEP  5

typedef enum {
    AFC_ROTATE_5S = 0, AFC_ROTATE_10S, AFC_ROTATE_15S, AFC_ROTATE_30S,
    AFC_ROTATE_1M, AFC_ROTATE_5M, AFC_ROTATE_15M,
    AFC_ROTATE_COUNT
} afc_rotate_t;

typedef enum {
    AFC_SLEEP_OFF = 0,
    AFC_SLEEP_15S, AFC_SLEEP_30S, AFC_SLEEP_1M, AFC_SLEEP_5M, AFC_SLEEP_15M, AFC_SLEEP_30M,
    AFC_SLEEP_COUNT
} afc_sleep_t;

typedef struct {
    uint8_t       brightness;
    afc_rotate_t  rotate;
    afc_sleep_t   sleep;
    int32_t       cur_index;
    uint32_t      count;
} afc_config_t;

uint32_t afc_rotate_seconds(afc_rotate_t v);
uint32_t afc_sleep_seconds(afc_sleep_t v);
uint8_t  afc_clamp_brightness(int v);
void     afc_config_defaults(afc_config_t *c);
