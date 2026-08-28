// main/breakout_model.c —— 反弹球(打砖块)纯逻辑:球弹跳、方块受击、道具掉落与效果。
// 无 LVGL / 无外设依赖,可脱离 ESP-IDF 单测。
#include "breakout_model.h"

#define LAUNCH_CD_TICKS  30     // 开局/少一命后球停在板上的时长(tick,约 0.6s)再自动发射
#define POWER_TICKS_MAX  300    // 10 倍攻击持续 tick(约 6s)
#define BLOCK_SCORE      10     // 每格方块基础分
#define LEVEL_BONUS      100    // 清空一关的分级奖励
#define PADDLE_STEP_LEN  6      // 变宽/变窄的步长

// xorshift32,种子来自 esp_timer,避免每次开局相同。
static uint32_t rng_next(uint32_t *rng) {
    uint32_t x = *rng ? *rng : 0x51F0A57Du;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *rng = x;
    return x;
}

static int16_t clamp_i16(int16_t v, int16_t lo, int16_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static bool rect_hit(int16_t ax, int16_t ay, int16_t aw, int16_t ah,
                     int16_t bx, int16_t by, int16_t bw, int16_t bh) {
    return ax < bx + bw && ax + aw > bx && ay < by + bh && ay + ah > by;
}

// 依据当前等级在画布左侧重建一道竖向方砖墙(贴满左侧)。
//   - 方块长边竖向,贴着画布长边;墙从左上一直向下铺,高度随等级增多。
//   - 越靠右(越接近反弹板)的列色越深且越厚(hp 1..3,颜色随之不同)。
//   - 随机留空洞,呈不规则排布。
static void rebuild_blocks(brk_model_t *m) {
    // 先清空所有槽位,避免上次留下未回收的 active 幽灵方块(栈垃圾/残留)。
    for (int i = 0; i < BREAKOUT_MAX_BLOCKS; i++) m->blocks[i].active = false;

    int rows = BREAKOUT_BLOCK_ROWS_BASE + (int)(m->level - 1);
    if (rows > BREAKOUT_BLOCK_ROWS_MAX) rows = BREAKOUT_BLOCK_ROWS_MAX;
    if (rows < 1) rows = 1;
    int n = 0;
    for (int r = 0; r < rows && n < BREAKOUT_MAX_BLOCKS; r++) {
        for (int c = 0; c < BREAKOUT_BLOCK_COLS && n < BREAKOUT_MAX_BLOCKS; c++) {
            // 不规则:随机留空,让墙带"缺口"。
            if ((rng_next(&m->rng) % 100) < BREAKOUT_BLOCK_HOLE_CHANCE) continue;
            // 列越靠右(深度越大)色越深、需命中次数越多。
            uint8_t hp = (uint8_t)(c / 2) + 1;   // c0,1→1; c2,3→2; c4,5→3
            if (hp > 4) hp = 4;
            brk_block_t *b = &m->blocks[n];
            b->x = BREAKOUT_BLOCK_X0 + c * (BREAKOUT_BLOCK_W + BREAKOUT_BLOCK_GAPX);
            b->y = BREAKOUT_BLOCK_Y0 + r * (BREAKOUT_BLOCK_H + BREAKOUT_BLOCK_GAPY);
            b->w = BREAKOUT_BLOCK_W;
            b->h = BREAKOUT_BLOCK_H;
            b->hp_max = hp;
            b->hp = hp;
            b->active = true;
            n++;
        }
    }
}

// 把球放到反弹板中央上方(板左缘紧贴处),等待自动发射。
static void place_ball_on_paddle(brk_model_t *m) {
    brk_ball_t *ball = &m->balls[0];
    ball->active = true;
    ball->x = BREAKOUT_PADDLE_X - BREAKOUT_BALL_R * 2 - 1;
    ball->y = m->paddle_y + (int16_t)m->paddle_len / 2 - BREAKOUT_BALL_R;
    ball->vx = 0;   // 停在板上,等发射
    ball->vy = 0;
    for (int i = 1; i < BREAKOUT_MAX_BALLS; i++) m->balls[i].active = false;
    m->active_balls = 1;
    m->launch_cd = LAUNCH_CD_TICKS;
}

static void spawn_ball(brk_model_t *m, int16_t x, int16_t y, int16_t vx, int16_t vy) {
    for (int i = 0; i < BREAKOUT_MAX_BALLS; i++) {
        if (m->balls[i].active) continue;
        m->balls[i].x = x; m->balls[i].y = y;
        m->balls[i].vx = vx; m->balls[i].vy = vy;
        m->balls[i].active = true;
        m->active_balls++;
        return;
    }
}

// 发射主球(朝左墙方向,飞向方块),并处理多球分裂。
static void launch_ball(brk_model_t *m, bool multi) {
    brk_ball_t *main = &m->balls[0];
    if (!main->active) return;
    // 基础发射速度:随等级略微加快。vx 朝负 = 向左墙(方块)飞行。
    int16_t sp = (m->level >= 3) ? 4 : 3;
    main->vx = -sp;
    main->vy = (int16_t)((rng_next(&m->rng) & 1) ? sp - 1 : -(sp - 1));
    if (multi) {
        // 分裂出两个额外球,斜上/斜下散开(同样朝左墙)。
        spawn_ball(m, main->x, main->y - 6,  -sp,  sp - 2);
        spawn_ball(m, main->x, main->y + 6,  -sp, -(sp - 2));
    }
}

// 消除一个方块:计分,可能掉落道具。
static void destroy_block(brk_model_t *m, brk_block_t *b, brk_event_t *ev_out) {
    b->active = false;
    // 方块颜色越深分越高(hp_max 作倍数)。
    m->score += (uint32_t)BLOCK_SCORE * b->hp_max;
    *ev_out = BRK_EVT_BLOCK_KILL;
    // 随机掉落道具。
    if ((rng_next(&m->rng) % 100) < BREAKOUT_POWER_DROP_CHANCE) {
        for (int i = 0; i < BREAKOUT_MAX_POWERS; i++) {
            brk_power_t *p = &m->powers[i];
            if (p->active) continue;
            p->type = (uint8_t)(1 + (rng_next(&m->rng) % 4));   // PT_MULTI..PT_THIN
            p->x = b->x + b->w / 2 - BREAKOUT_POWER_W / 2;
            p->y = b->y + b->h / 2 - BREAKOUT_POWER_H / 2;
            p->vy = (int16_t)((rng_next(&m->rng) & 1) ? 1 : -1);
            p->active = true;
            break;
        }
    }
}

// 应用道具效果,返回事件。
static brk_event_t apply_power(brk_model_t *m, uint8_t type) {
    switch ((breakout_pu_t)type) {
        case PT_MULTI:
            launch_ball(m, true);
            break;
        case PT_POWER:
            m->power_ticks = POWER_TICKS_MAX;
            break;
        case PT_WIDE:
            m->paddle_len = (uint8_t)clamp_i16(
                (int16_t)m->paddle_len + PADDLE_STEP_LEN, BREAKOUT_PADDLE_LEN_MIN, BREAKOUT_PADDLE_LEN_MAX);
            break;
        case PT_THIN:
            m->paddle_len = (uint8_t)clamp_i16(
                (int16_t)m->paddle_len - PADDLE_STEP_LEN, BREAKOUT_PADDLE_LEN_MIN, BREAKOUT_PADDLE_LEN_MAX);
            break;
        default:
            break;
    }
    return BRK_EVT_POWERUP;
}

// 一个球与场地/方块/反弹板交互。返回 main.c 需要用到的高优先级事件(局部叠加)。
static brk_event_t step_ball(brk_model_t *m, brk_ball_t *ball) {
    brk_event_t ev = BRK_EVT_NONE;

    // 待发射:球固定在板上,等倒计时结束再发射。
    if (ball->vx == 0 && ball->vy == 0) return ev;

    int16_t nx = ball->x + ball->vx;
    int16_t ny = ball->y + ball->vy;
    int16_t r  = BREAKOUT_BALL_R;
    int16_t rr = r * 2;

    // 上下墙(实心反弹)。
    if (ny <= 0)            { ny = 0;          ball->vy = -ball->vy; ev = BRK_EVT_WALL; }
    if (ny + rr >= BREAKOUT_PF_H) { ny = BREAKOUT_PF_H - rr; ball->vy = -ball->vy; ev = BRK_EVT_WALL; }
    // 左墙(实心反弹)。
    if (nx <= 0)            { nx = 0;          ball->vx = -ball->vx; ev = BRK_EVT_WALL; }
    // 右墙:越过即出界(丢此球)。
    if (nx + rr >= BREAKOUT_PF_W) { ball->active = false; return BRK_EVT_LOSE_LIFE; }

    // 反弹板:球向右飞行时,左缘触及板左缘即被击回(改向左),角度按命中点偏移。
    if (ball->vx > 0 && nx + rr >= BREAKOUT_PADDLE_X) {
        int16_t pc = m->paddle_y + (int16_t)m->paddle_len / 2;   // 板中心
        int16_t bc = ball->y + r;                                 // 球中心
        if (bc >= m->paddle_y && bc < m->paddle_y + m->paddle_len) {
            int16_t off = bc - pc;                         // 相对板中心的偏移(可为负)
            int16_t half = (int16_t)m->paddle_len / 2;
            int16_t vv = (off * 2) / (half ? half : 1);    // -2..2,越靠边越斜
            ball->vx = -ball->vx;                          // 反向水平(改向左飞)
            ball->vy = (vv == 0) ? 1 : vv;
            ball->x = BREAKOUT_PADDLE_X - rr - 1;          // 贴回板左缘,避免反复命中
            return BRK_EVT_PADDLE;
        }
    }

    // 提交移动(墙边界已在上面修正 nx/ny)。
    ball->x = nx;
    ball->y = ny;

    // 与方块碰撞(球视为圆心,块矩形外扩 r)。
    for (int i = 0; i < BREAKOUT_MAX_BLOCKS; i++) {
        brk_block_t *b = &m->blocks[i];
        if (!b->active) continue;
        int16_t bcx = ball->x + r;
        int16_t bcy = ball->y + r;
        int16_t blx = b->x - r, bly = b->y - r, brx = b->x + b->w + r, bry = b->y + b->h + r;
        if (bcx < blx || bcx >= brx || bcy < bly || bcy >= bry) continue;
        // 判定反弹轴向:比较进入块(外扩)区域的 x/y 重叠深度。
        int16_t ovx = (brx > bcx) ? (brx - bcx) : 0;
        int16_t ovxc = bcx - blx;
        int16_t ovy = (bry > bcy) ? (bry - bcy) : 0;
        int16_t ovyc = bcy - bly;
        int16_t minx = ovx < ovxc ? ovx : ovxc;
        int16_t miny = ovy < ovyc ? ovy : ovyc;
        if (minx < miny) ball->vx = -ball->vx;   // 撞侧边
        else             ball->vy = -ball->vy;   // 撞顶/底
        // 回到块外,避免下一 tick 重复命中。
        if (ball->vx > 0) ball->x = brx; else if (ball->vx < 0) ball->x = blx - rr;
        if (ball->vy > 0) ball->y = bry; else if (ball->vy < 0) ball->y = bly - rr;
        // 造成伤害(10 倍攻击一次相当于 10 次)。
        int dmg = (m->power_ticks > 0) ? 10 : 1;
        if (b->hp <= dmg) {
            destroy_block(m, b, &ev);
        } else {
            b->hp -= (uint8_t)dmg;
            ev = BRK_EVT_BLOCK_HIT;
        }
        break;   // 一个球一次只处理一个方块
    }
    return ev;
}

void breakout_model_init(brk_model_t *m, uint32_t seed) {
    m->rng = seed ? seed : 0x518B1E39u;
    m->level = 1;
    m->score = 0;
    m->lives = 3;
    m->power_ticks = 0;
    m->paddle_len = BREAKOUT_PADDLE_LEN_DEFAULT;
    m->paddle_y = (BREAKOUT_PF_H - m->paddle_len) / 2;
    m->move_dir = 0;
    m->tick = 0;
    m->state = BRK_READY;
    for (int i = 0; i < BREAKOUT_MAX_POWERS; i++) m->powers[i].active = false;
    for (int i = 0; i < BREAKOUT_MAX_BALLS; i++) m->balls[i].active = false;
    m->active_balls = 0;
    rebuild_blocks(m);
    place_ball_on_paddle(m);
}

void breakout_model_reset(brk_model_t *m) {
    breakout_model_init(m, m->rng ^ 0x9E3779B9u);
}

void breakout_model_set_move(brk_model_t *m, int8_t dir) {
    m->move_dir = dir;
}

bool breakout_model_toggle_pause(brk_model_t *m) {
    if (m->state == BRK_PLAYING) { m->state = BRK_PAUSED; return true; }
    if (m->state == BRK_PAUSED)  { m->state = BRK_PLAYING; return true; }
    return false;
}

static void move_paddle(brk_model_t *m) {
    if (m->move_dir == 0) return;
    int16_t ny = m->paddle_y + (int16_t)m->move_dir * BREAKOUT_PADDLE_SPEED;
    ny = clamp_i16(ny, 0, (int16_t)(BREAKOUT_PF_H - m->paddle_len));
    m->paddle_y = ny;
}

brk_event_t breakout_model_step(brk_model_t *m) {
    brk_event_t ev = BRK_EVT_NONE;
    m->tick++;

    if (m->state != BRK_PLAYING) return ev;

    // 10 倍攻击倒计时。
    if (m->power_ticks > 0) m->power_ticks--;

    // 移动反弹板。
    move_paddle(m);

    // 待发射倒计时。
    if (m->launch_cd > 0) {
        m->launch_cd--;
        if (m->launch_cd == 0) {
            launch_ball(m, false);
            ev = BRK_EVT_LAUNCH;
        }
        return ev;   // 球还没动,其余不处理
    }

    // 道具移动与收集。
    for (int i = 0; i < BREAKOUT_MAX_POWERS; i++) {
        brk_power_t *p = &m->powers[i];
        if (!p->active) continue;
        p->x += 1;                         // 向左… 不,向右朝反弹板移动
        p->y += p->vy;
        if (p->y <= 0)              { p->y = 0; p->vy = 1; }
        if (p->y + BREAKOUT_POWER_H >= BREAKOUT_PF_H) { p->y = BREAKOUT_PF_H - BREAKOUT_POWER_H; p->vy = -1; }
        // 收集:道具与反弹板相交。
        if (rect_hit(p->x, p->y, BREAKOUT_POWER_W, BREAKOUT_POWER_H,
                     BREAKOUT_PADDLE_X, m->paddle_y, BREAKOUT_PADDLE_W, m->paddle_len)) {
            p->active = false;
            ev = apply_power(m, p->type);
            continue;
        }
        // 越过右墙则失效。
        if (p->x >= BREAKOUT_PF_W) p->active = false;
    }

    // 每个球推进。
    int alive = 0;
    bool any_lose = false;
    brk_event_t hit_ev = BRK_EVT_NONE;
    for (int i = 0; i < BREAKOUT_MAX_BALLS; i++) {
        brk_ball_t *b = &m->balls[i];
        if (!b->active) continue;
        brk_event_t bev = step_ball(m, b);
        if (bev == BRK_EVT_LOSE_LIFE) any_lose = true;
        else if (hit_ev == BRK_EVT_NONE &&
                 (bev == BRK_EVT_BLOCK_HIT || bev == BRK_EVT_BLOCK_KILL ||
                  bev == BRK_EVT_PADDLE || bev == BRK_EVT_WALL)) hit_ev = bev;
        if (b->active) alive++;
    }
    m->active_balls = (int16_t)alive;

    // 球全部出界 → 少一命。
    if (any_lose && alive == 0) {
        if (m->lives > 1) {
            m->lives--;
            place_ball_on_paddle(m);
            ev = BRK_EVT_LOSE_LIFE;
        } else {
            m->lives = 0;
            m->state = BRK_GAME_OVER;
            return BRK_EVT_GAME_OVER;
        }
    } else if (hit_ev != BRK_EVT_NONE) {
        ev = hit_ev;   // 只有命中类音效
    }

    // 清空本关所有方块 → 升一级。
    bool cleared = true;
    for (int i = 0; i < BREAKOUT_MAX_BLOCKS; i++) {
        if (m->blocks[i].active) { cleared = false; break; }
    }
    if (cleared && m->state == BRK_PLAYING) {
        m->score += LEVEL_BONUS;
        m->level++;
        m->power_ticks = 0;
        rebuild_blocks(m);
        place_ball_on_paddle(m);
        ev = BRK_EVT_LEVEL_UP;
    }

    return ev;
}