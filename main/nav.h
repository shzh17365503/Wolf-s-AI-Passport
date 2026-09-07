#pragma once
#include <stdint.h>

typedef struct { int32_t idx; int32_t count; } nav_cursor_t;

void    nav_init(nav_cursor_t *c, int32_t count);
void    nav_up(nav_cursor_t *c);
void    nav_down(nav_cursor_t *c);
int32_t nav_idx(const nav_cursor_t *c);
int32_t nav_cycle(int32_t v, int32_t lo, int32_t hi, int32_t delta);