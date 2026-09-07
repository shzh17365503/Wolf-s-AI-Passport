#include "app_config.h"

uint32_t afc_rotate_seconds(afc_rotate_t v) {
    switch (v) {
    case AFC_ROTATE_5S:  return 5;
    case AFC_ROTATE_10S: return 10;
    case AFC_ROTATE_15S: return 15;
    case AFC_ROTATE_30S: return 30;
    case AFC_ROTATE_1M:  return 60;
    case AFC_ROTATE_5M:  return 300;
    case AFC_ROTATE_15M: return 900;
    default:             return 30;
    }
}

uint32_t afc_sleep_seconds(afc_sleep_t v) {
    switch (v) {
    case AFC_SLEEP_15S: return 15;
    case AFC_SLEEP_30S: return 30;
    case AFC_SLEEP_1M:  return 60;
    case AFC_SLEEP_5M:  return 300;
    case AFC_SLEEP_15M: return 900;
    case AFC_SLEEP_30M: return 1800;
    default:            return 0;
    }
}

uint8_t afc_clamp_brightness(int v) {
    if (v < 0)   return 0;
    if (v > 100) return 100;
    return (uint8_t)v;
}

void afc_config_defaults(afc_config_t *c) {
    c->brightness = 100;
    c->rotate     = AFC_ROTATE_30S;
    c->sleep      = AFC_SLEEP_OFF;
    c->cur_index  = -1;
    c->count      = 0;
}
