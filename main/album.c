#include "album.h"

static int32_t wrap_next(const album_t *a, int32_t from, int32_t delta) {
    if (a->count <= 0) return -1;
    int32_t i = (from < 0) ? 0 : from;
    int32_t n = (i + delta) % a->count;
    if (n < 0) n += a->count;
    return n;
}

void album_init(album_t *a, int32_t count) {
    a->count = count > 0 ? count : 0;
    a->current = a->count > 0 ? 0 : -1;
    a->rotating = false;
}

void album_set_count(album_t *a, int32_t count) {
    a->count = count > 0 ? count : 0;
    if (a->count == 0) a->current = -1;
    else if (a->current < 0 || a->current >= a->count) a->current = 0;
}

int32_t album_handle(album_t *a, album_ev_t ev) {
    switch (ev) {
    case ALBUM_EV_NEXT: a->current = wrap_next(a, a->current, +1); break;
    case ALBUM_EV_PREV: a->current = wrap_next(a, a->current, -1); break;
    case ALBUM_EV_TOGGLE_ROTATE:
        if (a->count > 0) a->rotating = !a->rotating;
        break;
    case ALBUM_EV_TICK:
        if (a->rotating) a->current = wrap_next(a, a->current, +1);
        break;
    }
    return a->current;
}