#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct { int32_t count; int32_t current; bool rotating; } album_t;

typedef enum { ALBUM_EV_NEXT, ALBUM_EV_PREV, ALBUM_EV_TOGGLE_ROTATE, ALBUM_EV_TICK } album_ev_t;

void    album_init(album_t *a, int32_t count);
void    album_set_count(album_t *a, int32_t count);
int32_t album_handle(album_t *a, album_ev_t ev);