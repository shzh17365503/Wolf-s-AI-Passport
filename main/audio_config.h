#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "esp_err.h"
#else
typedef int esp_err_t;
#ifndef ESP_OK
#define ESP_OK 0
#endif
#ifndef ESP_FAIL
#define ESP_FAIL -1
#endif
#ifndef ESP_ERR_INVALID_ARG
#define ESP_ERR_INVALID_ARG 0x102
#endif
#ifndef ESP_ERR_INVALID_STATE
#define ESP_ERR_INVALID_STATE 0x103
#endif
#endif

typedef enum {
    AUDIO_MODE_LOOP = 0,
    AUDIO_MODE_ONE = 1,
    AUDIO_MODE_RANDOM = 2,
} audio_mode_t;

typedef struct {
    uint8_t volume;
    audio_mode_t mode;
    bool screen_off_play;
    int32_t current_index;
} audio_config_t;

void audio_config_defaults(audio_config_t *cfg);
void audio_config_clamp(audio_config_t *cfg, uint32_t track_count);
esp_err_t audio_config_load_path(const char *path, audio_config_t *cfg);
esp_err_t audio_config_save_path(const char *path, const audio_config_t *cfg);
esp_err_t audio_config_load(audio_config_t *cfg);
esp_err_t audio_config_save(const audio_config_t *cfg);
const audio_config_t *audio_config_get(void);
