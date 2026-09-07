#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    MUSIC_CONTROLS_EV_UP = 0,
    MUSIC_CONTROLS_EV_DOWN,
    MUSIC_CONTROLS_EV_OK,
    MUSIC_CONTROLS_EV_BACK,
} music_controls_event_t;

typedef enum {
    MUSIC_CONTROLS_CMD_NONE = 0,
    MUSIC_CONTROLS_CMD_PREV,
    MUSIC_CONTROLS_CMD_NEXT,
    MUSIC_CONTROLS_CMD_TOGGLE,
    MUSIC_CONTROLS_CMD_EXIT,
} music_controls_command_t;

music_controls_command_t music_controls_handle(music_controls_event_t event);
bool music_controls_should_sleep(bool screen_awake, uint32_t sleep_seconds,
                                 int64_t now_us, int64_t last_key_us);
