#include "audio_config.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "fam1_format.h"

#define AUDIO_CONFIG_PATH "/fs/audio.cfg"
#define AUDIO_CONFIG_SIZE 20u
#define AUDIO_CONFIG_CRC_OFFSET 16u

static audio_config_t s_config;

static void put_u16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void put_u32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

void audio_config_defaults(audio_config_t *cfg)
{
    if (!cfg) return;
    cfg->volume = 50;
    cfg->mode = AUDIO_MODE_LOOP;
    cfg->screen_off_play = false;
    cfg->current_index = -1;
}

void audio_config_clamp(audio_config_t *cfg, uint32_t track_count)
{
    if (!cfg) return;
    if (cfg->volume > 100) cfg->volume = 100;
    if (cfg->mode < AUDIO_MODE_LOOP || cfg->mode > AUDIO_MODE_RANDOM)
        cfg->mode = AUDIO_MODE_LOOP;
    if (track_count == 0) {
        cfg->current_index = -1;
    } else if (cfg->current_index < 0) {
        cfg->current_index = 0;
    } else if ((uint32_t)cfg->current_index >= track_count) {
        cfg->current_index = (int32_t)track_count - 1;
    }
}

static uint32_t config_crc(const uint8_t *raw)
{
    return fam1_crc32_update(0xffffffffu, raw, AUDIO_CONFIG_CRC_OFFSET) ^ 0xffffffffu;
}

static void encode_config(const audio_config_t *cfg, uint8_t *raw)
{
    memset(raw, 0, AUDIO_CONFIG_SIZE);
    raw[0] = 'A';
    raw[1] = 'C';
    raw[2] = 'F';
    raw[3] = 'G';
    put_u16(raw + 4, 1);
    put_u16(raw + 6, AUDIO_CONFIG_SIZE);
    raw[8] = cfg->volume;
    raw[9] = (uint8_t)cfg->mode;
    raw[10] = cfg->screen_off_play ? 1u : 0u;
    put_u32(raw + 12, (uint32_t)cfg->current_index);
    put_u32(raw + AUDIO_CONFIG_CRC_OFFSET, config_crc(raw));
}

static bool decode_config(const uint8_t *raw, audio_config_t *cfg)
{
    if (memcmp(raw, "ACFG", 4) != 0) return false;
    if (get_u16(raw + 4) != 1 || get_u16(raw + 6) != AUDIO_CONFIG_SIZE) return false;
    if (raw[8] > 100 || raw[9] > AUDIO_MODE_RANDOM || raw[10] > 1 || raw[11] != 0)
        return false;
    if (get_u32(raw + AUDIO_CONFIG_CRC_OFFSET) != config_crc(raw)) return false;
    cfg->volume = raw[8];
    cfg->mode = (audio_mode_t)raw[9];
    cfg->screen_off_play = raw[10] != 0;
    cfg->current_index = (int32_t)get_u32(raw + 12);
    return true;
}

esp_err_t audio_config_load_path(const char *path, audio_config_t *cfg)
{
    if (!path || !cfg) return ESP_ERR_INVALID_ARG;
    audio_config_defaults(cfg);
    FILE *file = fopen(path, "rb");
    if (!file) return ESP_FAIL;
    uint8_t raw[AUDIO_CONFIG_SIZE];
    size_t read = fread(raw, 1, sizeof(raw), file);
    int close_result = fclose(file);
    if (read != sizeof(raw) || close_result != 0) {
        audio_config_defaults(cfg);
        return ESP_FAIL;
    }
    if (!decode_config(raw, cfg)) {
        audio_config_defaults(cfg);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t audio_config_save_path(const char *path, const audio_config_t *cfg)
{
    if (!path || !cfg) return ESP_ERR_INVALID_ARG;
    audio_config_t clean = *cfg;
    audio_config_clamp(&clean, clean.current_index < 0 ? 0u : (uint32_t)clean.current_index + 1u);
    uint8_t raw[AUDIO_CONFIG_SIZE];
    encode_config(&clean, raw);
    FILE *file = fopen(path, "wb");
    if (!file) return ESP_FAIL;
    size_t written = fwrite(raw, 1, sizeof(raw), file);
    int close_result = fclose(file);
    return written == sizeof(raw) && close_result == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t audio_config_load(audio_config_t *cfg)
{
    audio_config_t loaded;
    esp_err_t err = audio_config_load_path(AUDIO_CONFIG_PATH, &loaded);
    s_config = loaded;
    if (cfg) *cfg = s_config;
    return err;
}

esp_err_t audio_config_save(const audio_config_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    esp_err_t err = audio_config_save_path(AUDIO_CONFIG_PATH, cfg);
    if (err == ESP_OK) s_config = *cfg;
    return err;
}

const audio_config_t *audio_config_get(void)
{
    return &s_config;
}
