#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    SETTINGS_BATTERY = 0, SETTINGS_BRIGHTNESS, SETTINGS_SLEEP, SETTINGS_ROTATE, SETTINGS_STORAGE,
    SETTINGS_AUDIO_PLAYER, SETTINGS_AUDIO_VOLUME, SETTINGS_AUDIO_MODE, SETTINGS_AUDIO_SCREEN_OFF, SETTINGS_ABOUT,
    SETTINGS_BACK,
    SETTINGS_COUNT
} settings_item_t;

typedef enum { SETTINGS_EV_UP, SETTINGS_EV_DOWN, SETTINGS_EV_OK, SETTINGS_EV_BACK } settings_ev_t;

typedef struct { settings_item_t item; bool editing; bool about_open; } settings_state_t;

void settings_init(settings_state_t *s);
/* 返回 true 表示请求退出设置菜单 */
bool settings_handle(settings_state_t *s, settings_ev_t ev);
settings_item_t settings_item(const settings_state_t *s);
bool settings_editing(const settings_state_t *s);
bool settings_about_open(const settings_state_t *s);
bool settings_item_editable(settings_item_t item);
