#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "settings.h"

typedef struct {
    settings_item_t selected;
    bool editing;
    bool about_open;
    int battery_percent;
    uint8_t brightness;
    const char *sleep_name;
    const char *rotate_name;
    uint32_t storage_percent;
    uint8_t music_volume;
    const char *music_mode_name;
    bool music_screen_off;
} screen_ui_settings_t;

typedef struct {
    bool playing;
    int32_t current_index;
    uint32_t track_count;
    uint8_t volume;
    const char *mode_name;
    bool error;
} screen_ui_music_t;

void screen_ui_render_guide(const char *ssid, bool settings_selected);
void screen_ui_render_settings(const screen_ui_settings_t *view);
void screen_ui_render_music(const screen_ui_music_t *view);
void screen_ui_render_notice(bool enabled, const char *interval_name);
