#include "music_controls.h"

music_controls_command_t music_controls_handle(music_controls_event_t event)
{
    switch (event) {
    case MUSIC_CONTROLS_EV_UP:
        return MUSIC_CONTROLS_CMD_PREV;
    case MUSIC_CONTROLS_EV_DOWN:
        return MUSIC_CONTROLS_CMD_NEXT;
    case MUSIC_CONTROLS_EV_OK:
        return MUSIC_CONTROLS_CMD_TOGGLE;
    case MUSIC_CONTROLS_EV_BACK:
        return MUSIC_CONTROLS_CMD_EXIT;
    default:
        return MUSIC_CONTROLS_CMD_NONE;
    }
}

bool music_controls_should_sleep(bool screen_awake, uint32_t sleep_seconds,
                                 int64_t now_us, int64_t last_key_us)
{
    return screen_awake && sleep_seconds > 0 && now_us >= last_key_us &&
           now_us - last_key_us >= (int64_t)sleep_seconds * 1000000LL;
}
