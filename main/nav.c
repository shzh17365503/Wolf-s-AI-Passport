#include "nav.h"

void nav_init(nav_cursor_t *c, int32_t count) {
    c->count = count > 0 ? count : 0;
    c->idx = 0;
}
void nav_up(nav_cursor_t *c) {
    if (c->count <= 0) { c->idx = 0; return; }
    c->idx = (c->idx - 1 + c->count) % c->count;
}
void nav_down(nav_cursor_t *c) {
    if (c->count <= 0) { c->idx = 0; return; }
    c->idx = (c->idx + 1) % c->count;
}
int32_t nav_idx(const nav_cursor_t *c) { return c->idx; }

int32_t nav_cycle(int32_t v, int32_t lo, int32_t hi, int32_t delta) {
    if (hi < lo) return lo;
    if (v < lo) v = lo; else if (v > hi) v = hi;
    int32_t span = hi - lo + 1;
    int32_t x = (v - lo + delta) % span;
    if (x < 0) x += span;
    return lo + x;
}