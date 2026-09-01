#include "settings.h"

void settings_init(settings_state_t *s) { s->item = SETTINGS_BATTERY; s->editing = false; s->about_open = false; }
settings_item_t settings_item(const settings_state_t *s) { return s->item; }
bool settings_editing(const settings_state_t *s) { return s->editing; }
bool settings_about_open(const settings_state_t *s) { return s->about_open; }
bool settings_item_editable(settings_item_t item)
{
    return item == SETTINGS_BRIGHTNESS || item == SETTINGS_SLEEP ||
           item == SETTINGS_ROTATE || item == SETTINGS_AUDIO_VOLUME ||
           item == SETTINGS_AUDIO_MODE || item == SETTINGS_AUDIO_SCREEN_OFF;
}

bool settings_handle(settings_state_t *s, settings_ev_t ev) {
    if (s->about_open) {
        if (ev == SETTINGS_EV_OK || ev == SETTINGS_EV_BACK) s->about_open = false;
        return false;
    }
    if (ev == SETTINGS_EV_BACK) {
        if (s->editing) { s->editing = false; return false; }
        return true;
    }
    if (s->editing) {
        if (ev == SETTINGS_EV_OK) { s->editing = false; }
        /* UP/DOWN 的取值变化由调用方根据 settings_item 处理 */
        return false;
    }
    if (ev == SETTINGS_EV_UP) {
        int32_t i = (int32_t)s->item - 1;
        if (i < 0) i = SETTINGS_COUNT - 1;
        s->item = (settings_item_t)i;
        return false;
    }
    if (ev == SETTINGS_EV_DOWN) {
        int32_t i = (int32_t)s->item + 1;
        if (i >= SETTINGS_COUNT) i = 0;
        s->item = (settings_item_t)i;
        return false;
    }
    if (ev == SETTINGS_EV_OK) {
        if (s->item == SETTINGS_BACK) return true;
        if (s->item == SETTINGS_ABOUT) s->about_open = true;
        else if (settings_item_editable(s->item))
            s->editing = true;
        return false;
    }
    return false;
}
