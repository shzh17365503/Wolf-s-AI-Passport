// main/shooter_model.c —— 打飞机纯逻辑:移动、自动开火、刷敌、碰撞、计分、升级。
// 无 LVGL / 无外设依赖,可脱离 ESP-IDF 单测。
#include "shooter_model.h"

// 游戏速度倍率(%):由 demo_shooter.c 定义并从 NVS 加载,50~300,默认 100。
// 这个速度代表【敌人一方的速度】:敌人飞行速度与敌/BOSS 子弹速度随之缩放;
// 玩家移动速度固定不变,以免高速时失控。孤立全局变量可保持本文件无 LVGL 依赖。
extern uint16_t game_speed;

#define PLAYER_X_OFFSET   6      // 飞机距右墙(玩家底线)的留白
#define PLAYER_MOVE_STEP  2      // 每次移动像素(上下移动,沿右墙;固定不变,不随 game_speed)
#define PLAYER_MOVE_EVERY 1      // 每 tick 都移动(更跟手)
#define BULLET_SPEED      5      // 玩家子弹左移速度(px/tick,射向左墙)
#define EBUF_SPEED        6      // 敌弹基础右移速度(px/tick),须 > 敌人飞行速度上限4
                                 // 这样敌弹明显快于敌机,能脱离敌机独立飞行并命中玩家;随 game_speed 缩放
#define FIRE_INTERVAL     10     // 自动开火间隔(tick)
#define SPAWN_BASE        50     // 刷敌基础间隔
#define SPAWN_MIN         12     // 刷敌最小间隔(等级越高间隔越短,密度越高)
#define KILLS_BASE        8      // 第1关需击毁敌人数才见 BOSS
#define KILLS_EXTRA       3      // 每升 1 级额外增加的击杀要求
#define KILLS_CAP         40     // 击杀要求上限
#define INVULN_TICKS      40     // 被击中后无敌时长
#define ENEMY_LEFT_MARGIN 2      // 敌人出生点距左墙的留白
#define POWERUP_FALL      2      // 奖励右移速度(飞向右侧玩家)
#define POWERUP_W         7
#define POWERUP_H         7
#define BOSS_FIRE_BASE    70     // BOSS 开火基础间隔,随等级缩短
#define BOSS_AMP          (SHOOTER_PF_H - SHOOTER_BOSS_H - 12)  // BOSS 纵向摆幅

// 本关需击毁的敌人数(随等级递增):第1关 8,每关 +3,上限 KILLS_CAP。
static inline uint16_t kills_to_boss(uint8_t level) {
    uint16_t n = KILLS_BASE + (uint16_t)(level - 1) * KILLS_EXTRA;
    return (n > KILLS_CAP) ? KILLS_CAP : n;
}

// xorshift32,种子来自 esp_timer,避免每次开局相同。
static uint32_t rng_next(uint32_t *rng) {
    uint32_t x = *rng ? *rng : 0xA5A5A5A5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *rng = x;
    return x;
}

static int16_t clamp_i16(int16_t v, int16_t lo, int16_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

// AABB 矩形相交。坐标均为左上角,尺寸由调用方提供。
static bool rect_hit(int16_t ax, int16_t ay, int16_t aw, int16_t ah,
                     int16_t bx, int16_t by, int16_t bw, int16_t bh) {
    return ax < bx + bw && ax + aw > bx && ay < by + bh && ay + ah > by;
}

static void spawn_stars(shooter_model_t *m) {
    for (int i = 0; i < SHOOTER_MAX_STARS; i++) {
        m->star_x[i] = (int16_t)(rng_next(&m->rng) % SHOOTER_PF_W);
        m->star_y[i] = (int16_t)(rng_next(&m->rng) % SHOOTER_PF_H);
        m->star_spd[i] = (uint8_t)(1 + (rng_next(&m->rng) % 2));  // 1 或 2
    }
}

static void spawn_enemy(shooter_model_t *m) {
    for (int i = 0; i < SHOOTER_MAX_ENEMIES; i++) {
        if (m->enemies[i].active) continue;
        // 类型随等级提升:高等级更多 2/3 型(血厚分高)
        uint32_t r = rng_next(&m->rng) % 100;
        int thr1 = 40 - (int)m->level * 4;     // type1 概率上限,随等级下降更陡
        if (thr1 < 10) thr1 = 10;
        int thr2 = 75 + (int)m->level / 2;     // type2 上限,type3 概率随等级上升
        if (thr2 > 88) thr2 = 88;
        uint8_t t = (r < (uint32_t)thr1) ? 1 : (r < (uint32_t)thr2) ? 2 : 3;
        // 敌人从左墙外出生,纵向随机,向右墙(玩家)飞行
        m->enemies[i].x = -(int16_t)SHOOTER_ENEMY_W - ENEMY_LEFT_MARGIN;
        m->enemies[i].y = (int16_t)(rng_next(&m->rng) % (SHOOTER_PF_H - SHOOTER_ENEMY_H));
        m->enemies[i].type = t;
        m->enemies[i].hp = t;
        m->enemies[i].drift = (uint8_t)(rng_next(&m->rng) & 0x0F);
        m->enemies[i].active = true;
        return;
    }
}

static void spawn_one_bullet(shooter_model_t *m, int16_t x, int16_t y,
                              int16_t vx, int8_t bounce) {
    for (int i = 0; i < SHOOTER_MAX_BULLETS; i++) {
        if (m->bullets[i].active) continue;
        m->bullets[i].x = x;
        m->bullets[i].y = y;
        m->bullets[i].vx = vx;
        m->bullets[i].bounce = bounce;
        m->bullets[i].active = true;
        return;
    }
}

static void fire_bullet(shooter_model_t *m) {
    // 玩家在右墙,子弹从其左侧向右墙外(左方)发射;cy 取机身中线的垂直位置
    int16_t cx = m->player_x - SHOOTER_BULLET_W;
    int16_t cy = m->player_y + SHOOTER_PLAYER_H / 2 - SHOOTER_BULLET_H / 2;
    switch (m->bullet_mode) {
        case BM_SHOTGUN:  // 3 发:上斜/正/下斜,不反弹(出界消失)
            spawn_one_bullet(m, cx,     cy, -2, -1);
            spawn_one_bullet(m, cx,     cy,  0, -1);
            spawn_one_bullet(m, cx,     cy,  2, -1);
            break;
        case BM_BOUNCE:   // 2 发斜,遇上下墙各反弹 1 次
            spawn_one_bullet(m, cx, cy - 2, -3, 1);
            spawn_one_bullet(m, cx, cy + 2,  3, 1);
            break;
        case BM_TRIPLE:   // 3 发:上斜/正/下斜,不反弹
            spawn_one_bullet(m, cx, cy, -1, -1);
            spawn_one_bullet(m, cx, cy,  0, -1);
            spawn_one_bullet(m, cx, cy,  1, -1);
            break;
        case BM_RAPID:    // 速射:单发水平(开火间隔缩短,在 step 中处理)
            spawn_one_bullet(m, cx, cy, 0, -1);
            break;
        case BM_LASER:    // 激光:不发射子弹(在 step 中处理连续光束)
            break;
        default:          // BM_NORMAL:1 发水平
            spawn_one_bullet(m, cx, cy, 0, -1);
            break;
    }
}

static void enemy_fire(shooter_model_t *m, const shooter_enemy_t *e) {
    for (int i = 0; i < SHOOTER_MAX_EBULLETS; i++) {
        if (m->ebullets[i].active) continue;
        // 敌机机头朝右,从其右侧向右墙(玩家)发射
        m->ebullets[i].x = e->x + SHOOTER_ENEMY_W;
        m->ebullets[i].y = e->y + SHOOTER_ENEMY_H / 2 - SHOOTER_BULLET_H / 2;
        m->ebullets[i].vx = 0;
        m->ebullets[i].bounce = -1;
        m->ebullets[i].active = true;
        return;
    }
}

// 奖励掉落:按敌人类型分级概率(type1=10% / type2=25% / type3=50%)。
static void maybe_drop_powerup(shooter_model_t *m, int16_t x, int16_t y, uint8_t type) {
    uint32_t chance = (type == 1) ? 10 : (type == 2) ? 25 : 50;
    if (rng_next(&m->rng) % 100 >= chance) return;
    for (int i = 0; i < SHOOTER_MAX_POWERUPS; i++) {
        if (m->powerups[i].active) continue;
        m->powerups[i].x = x;
        m->powerups[i].y = y;
        // 随机 5 种之一(PU_SHOTGUN..PU_LASER = 1..5)
        m->powerups[i].type = (uint8_t)(PU_SHOTGUN + (rng_next(&m->rng) % 5));
        m->powerups[i].active = true;
        return;
    }
}

static void spawn_boss(shooter_model_t *m) {
    // BOSS 竖立于左墙(与右墙玩家相对),纵向起点居中
    m->boss.x = 10;
    m->boss.y = SHOOTER_PF_H / 2 - SHOOTER_BOSS_H / 2;
    m->boss.hp = SHOOTER_BOSS_HP;
    m->boss.fire_cd = BOSS_FIRE_BASE / 2;
    m->boss.phase = 0;
    m->boss.active = true;
}

// 生成一发敌弹(池满则静默丢弃)。vy 为垂直速度分量(每 tick 上下偏移)。
static void spawn_ebullet(shooter_model_t *m, int16_t x, int16_t y, int16_t vy) {
    for (int i = 0; i < SHOOTER_MAX_EBULLETS; i++) {
        if (m->ebullets[i].active) continue;
        m->ebullets[i].x = x;
        m->ebullets[i].y = y;
        m->ebullets[i].vx = vy;
        m->ebullets[i].bounce = -1;
        m->ebullets[i].active = true;
        return;
    }
}

// BOSS 弹幕:BOSS 竖立于左墙、机头朝右,弹从其右缘向右墙(玩家)发射。
// 子弹横向速度统一走 EBUF_SPEED × game_speed(跟随速度设置),vy 只决定上下偏移。
// 随等级提升弹型更丰富,后期一个弹幕同时混合两/三种弹。
static void boss_fire(shooter_model_t *m) {
    const int16_t cx = m->boss.x + SHOOTER_BOSS_W;
    const int16_t cy = m->boss.y + SHOOTER_BOSS_H / 2 - SHOOTER_BULLET_H / 2;
    int16_t bs = (EBUF_SPEED * game_speed) / 100; if (bs < 1) bs = 1;
    // 瞄准弹:按子弹飞到玩家水平位置所需 tick,配出垂直速度,使弹斜飞指向玩家
    const int16_t py   = m->player_y + SHOOTER_PLAYER_H / 2;
    const int16_t dist = m->player_x - cx;                   // 水平距离(>0)
    int16_t ticks = (dist + bs / 2) / bs; if (ticks < 1) ticks = 1;
    const int16_t aim = (py - cy) / ticks;

    if (m->level <= 2) {
        // 基础:3 向扇形(单种)
        spawn_ebullet(m, cx, cy, -2);
        spawn_ebullet(m, cx, cy,  0);
        spawn_ebullet(m, cx, cy,  2);
    } else if (m->level <= 4) {
        // 5 向宽扇 + 一发瞄准弹(两种同时)
        spawn_ebullet(m, cx, cy, -4);
        spawn_ebullet(m, cx, cy, -2);
        spawn_ebullet(m, cx, cy,  0);
        spawn_ebullet(m, cx, cy,  2);
        spawn_ebullet(m, cx, cy,  4);
        spawn_ebullet(m, cx, cy, aim);
    } else {
        // 高等级:7 向宽扇 + 上/下双瞄准(三种同时),弹幕更密更立体
        spawn_ebullet(m, cx, cy, -6);
        spawn_ebullet(m, cx, cy, -4);
        spawn_ebullet(m, cx, cy, -2);
        spawn_ebullet(m, cx, cy,  0);
        spawn_ebullet(m, cx, cy,  2);
        spawn_ebullet(m, cx, cy,  4);
        spawn_ebullet(m, cx, cy,  6);
        spawn_ebullet(m, cx, cy, aim);
        spawn_ebullet(m, cx, cy + 4, aim + 2);   // 下路瞄准(错位)
    }
}

// 在敌人位置生成爆炸(击毁时调用)。池满则丢弃最老的。
static void spawn_explosion(shooter_model_t *m, int16_t x, int16_t y) {
    int slot = -1, oldest = 0, oldest_age = 0;
    for (int i = 0; i < SHOOTER_MAX_EXPLOSIONS; i++) {
        if (!m->explosions[i].active) { slot = i; break; }
        if (m->explosions[i].age >= oldest_age) { oldest_age = m->explosions[i].age; oldest = i; }
    }
    if (slot < 0) slot = oldest;
    m->explosions[slot].x = x;
    m->explosions[slot].y = y;
    m->explosions[slot].age = 0;
    m->explosions[slot].active = true;
}

void shooter_model_init(shooter_model_t *m, uint32_t seed) {
    m->rng = seed;
    shooter_model_reset(m);
}

void shooter_model_reset(shooter_model_t *m) {
    // 玩家守右墙底线:固定在右墙,居中;UP/DOWN 控制其上下移动
    m->player_x = SHOOTER_PF_W - SHOOTER_PLAYER_W - PLAYER_X_OFFSET;
    m->player_y = SHOOTER_PF_H / 2 - SHOOTER_PLAYER_H / 2;
    for (int i = 0; i < SHOOTER_MAX_BULLETS; i++)  m->bullets[i].active = false;
    for (int i = 0; i < SHOOTER_MAX_ENEMIES; i++)  m->enemies[i].active = false;
    for (int i = 0; i < SHOOTER_MAX_EBULLETS; i++) m->ebullets[i].active = false;
    for (int i = 0; i < SHOOTER_MAX_EXPLOSIONS; i++) m->explosions[i].active = false;
    for (int i = 0; i < SHOOTER_MAX_POWERUPS; i++) m->powerups[i].active = false;
    m->boss.active = false;
    m->boss_phase = false;
    m->bullet_mode = BM_NORMAL;
    m->bullet_mode_shots = 0;
    m->bullet_mode_ticks = 0;
    spawn_stars(m);
    m->score = 0;
    m->kills = 0;
    m->lives = 3;
    m->level = 1;
    m->invuln = 0;
    m->state = SHOOTER_PLAYING;
    m->tick = 0;
    m->fire_cd = FIRE_INTERVAL / 2;  // 进场后稍快打出第一发
    m->spawn_cd = SPAWN_BASE / 2;
    m->move_dir = 0;
    m->move_acc = 0;
}

void shooter_model_set_move(shooter_model_t *m, int8_t dir) {
    m->move_dir = dir;
}

bool shooter_model_toggle_pause(shooter_model_t *m) {
    if (m->state == SHOOTER_PLAYING)      { m->state = SHOOTER_PAUSED;  return true; }
    if (m->state == SHOOTER_PAUSED)       { m->state = SHOOTER_PLAYING; return true; }
    return false;
}

shooter_event_t shooter_model_step(shooter_model_t *m) {
    // 星空在任意状态下都缓慢向右滚动(侧滚意境),让暂停/结束画面也有生气。
    for (int i = 0; i < SHOOTER_MAX_STARS; i++) {
        m->star_x[i] += m->star_spd[i];
        if (m->star_x[i] >= SHOOTER_PF_W) {
            m->star_x[i] = 0;
            m->star_y[i] = (int16_t)(rng_next(&m->rng) % SHOOTER_PF_H);
        }
    }
    // 爆炸消散推进(任意状态都演进,让暂停画面也自然收尾)
    for (int i = 0; i < SHOOTER_MAX_EXPLOSIONS; i++) {
        if (!m->explosions[i].active) continue;
        if (++m->explosions[i].age >= SHOOTER_EXP_AGE) m->explosions[i].active = false;
    }

    if (m->state != SHOOTER_PLAYING) return SHOOTER_EVT_NONE;

    m->tick++;
    shooter_event_t evt = SHOOTER_EVT_NONE;
    bool fired = false, killed = false, hit = false, player_hit = false;
    bool level_up = false, pickup = false, boss_killed = false;

    // —— 玩家移动(持续方向,沿右墙上下移动,每 MOVE_EVERY tick 移一步) ——
    // 玩家速度固定(基础步长),不随 game_speed —— game_speed 只影响敌人一方。
    if (m->move_dir != 0) {
        if (m->move_acc == 0) {
            m->player_y = clamp_i16(m->player_y + m->move_dir * PLAYER_MOVE_STEP,
                                    0, SHOOTER_PF_H - SHOOTER_PLAYER_H);
        }
        m->move_acc = (uint8_t)((m->move_acc + 1) % PLAYER_MOVE_EVERY);
    } else {
        m->move_acc = 0;
    }

    // —— 自动开火(速射间隔更短,激光不发射子弹) ——
    if (m->fire_cd > 0) m->fire_cd--;
    if (m->fire_cd == 0) {
        if (m->bullet_mode == BM_LASER) {
            // 激光:不发射子弹,光束连续检测。光束为从玩家(右墙)向左的水平线,
            // 垂直中位 ly。BOSS 每 FIRE_INTERVAL tick 受 1 点伤害。
            if (m->boss_phase && m->boss.active) {
                int16_t ly = m->player_y + SHOOTER_PLAYER_H / 2;
                shooter_boss_t *bs = &m->boss;
                if (bs->y <= ly && (bs->y + SHOOTER_BOSS_H) >= ly) {
                    if (--bs->hp == 0) {
                        bs->active = false;
                        m->boss_phase = false;
                        m->score += 200u;
                        spawn_explosion(m, bs->x + SHOOTER_BOSS_W / 2, bs->y + SHOOTER_BOSS_H / 2);
                        spawn_explosion(m, bs->x + SHOOTER_BOSS_W / 4, bs->y + SHOOTER_BOSS_H / 2);
                        spawn_explosion(m, bs->x + 3 * SHOOTER_BOSS_W / 4, bs->y + SHOOTER_BOSS_H / 2);
                        if (m->level < 9) { m->level++; level_up = true; }
                        m->kills = 0;
                        boss_killed = true;
                    } else {
                        hit = true;
                    }
                }
            }
        } else {
            fire_bullet(m);
            fired = true;
        }
        // 速射间隔 = FIRE_INTERVAL/3;其他模式 = FIRE_INTERVAL
        m->fire_cd = (m->bullet_mode == BM_RAPID) ? (FIRE_INTERVAL / 3) : FIRE_INTERVAL;
        // 特殊模式:递减剩余发射次数,耗尽后恢复普通
        if (m->bullet_mode != BM_NORMAL) {
            if (m->bullet_mode_shots > 0) {
                m->bullet_mode_shots--;
                if (m->bullet_mode_shots == 0) m->bullet_mode = BM_NORMAL;
            }
        }
    }

    // —— 激光:连续光束(水平,从玩家向左延伸),每 tick 即杀死路径上敌人(无视血量) ——
    if (m->bullet_mode == BM_LASER) {
        int16_t ly = m->player_y + SHOOTER_PLAYER_H / 2;
        for (int e = 0; e < SHOOTER_MAX_ENEMIES; e++) {
            shooter_enemy_t *en = &m->enemies[e];
            if (!en->active) continue;
            if (en->y <= ly && (en->y + SHOOTER_ENEMY_H) >= ly) {
                en->active = false;
                m->score += 10u * en->type;
                spawn_explosion(m, en->x + SHOOTER_ENEMY_W / 2,
                                   en->y + SHOOTER_ENEMY_H / 2);
                maybe_drop_powerup(m, en->x, en->y, en->type);
                killed = true;
                m->kills++;
                if (m->kills >= kills_to_boss(m->level) && !m->boss_phase && !m->boss.active) {
                    spawn_boss(m);
                    m->boss_phase = true;
                }
            }
        }
    }

    // —— 特殊武器时长递减(60 秒到期恢复普通) ——
    if (m->bullet_mode != BM_NORMAL) {
        if (m->bullet_mode_ticks > 0) {
            m->bullet_mode_ticks--;
            if (m->bullet_mode_ticks == 0) {
                m->bullet_mode = BM_NORMAL;
                m->bullet_mode_shots = 0;
            }
        }
    }

    // —— 玩家子弹移动(向左飞行,含垂直速度分量与上下墙反弹) ——
    for (int i = 0; i < SHOOTER_MAX_BULLETS; i++) {
        shooter_shot_t *b = &m->bullets[i];
        if (!b->active) continue;
        b->x -= BULLET_SPEED;
        b->y += b->vx;
        if (b->y < 0 || b->y > SHOOTER_PF_H - SHOOTER_BULLET_H) {
            if (b->bounce > 0) {   // 反弹子弹:剩余次数耗尽前反弹
                b->bounce--;
                b->vx = (int16_t)(-b->vx);
                b->y = clamp_i16(b->y, 0, SHOOTER_PF_H - SHOOTER_BULLET_H);
            } else {                // 非反弹子弹:出界即消失
                b->active = false;
                continue;
            }
        }
        if (b->x < 0) b->active = false;
    }

    // —— 刷敌(BOSS 战中停刷普通敌)。密度随等级提升:低等级更慢、高等级又快又密 ——
    if (!m->boss_phase) {
        if (m->spawn_cd > 0) m->spawn_cd--;
        if (m->spawn_cd == 0) {
            // 单次连刷波数:1~3关=1,4~6关=2,7关以上=3 → 等级越高场上越多
            uint16_t waves = 1 + (uint16_t)(m->level / 3);
            if (waves > 3) waves = 3;
            for (uint16_t w = 0; w < waves; w++) spawn_enemy(m);
            // 间隔随等级更快缩短,密度的第二重来源
            int spd = SPAWN_BASE - (int)m->level * 5;
            m->spawn_cd = (uint16_t)(spd < SPAWN_MIN ? SPAWN_MIN : spd);
        }
    }

    // —— 敌人右移 + 开火(BOSS 战中残存敌人继续动作;速度随 game_speed) ——
    int16_t espeed = 1 + (m->level + 1) / 3;
    if (espeed > 4) espeed = 4;
    espeed = (espeed * game_speed) / 100;
    if (espeed < 1) espeed = 1;
    for (int i = 0; i < SHOOTER_MAX_ENEMIES; i++) {
        shooter_enemy_t *e = &m->enemies[i];
        if (!e->active) continue;
        e->x += espeed;
        e->drift++;
        if (e->x > SHOOTER_PF_W) { e->active = false; continue; }
        // 敌弹:等级越高越爱开火(千分之)
        uint32_t chance = (uint32_t)(m->level + 1) * 2u;
        if ((rng_next(&m->rng) % 1000) < chance) enemy_fire(m, e);
    }

    // —— 敌弹/BOSS 弹右移(含垂直速度分量;速度随 game_speed,且始终快于敌机) ——
    for (int i = 0; i < SHOOTER_MAX_EBULLETS; i++) {
        shooter_shot_t *b = &m->ebullets[i];
        if (!b->active) continue;
        int16_t bs = (EBUF_SPEED * game_speed) / 100;
        if (bs < 1) bs = 1;
        b->x += bs;
        b->y += b->vx;
        if (b->x > SHOOTER_PF_W || b->y < 0 || b->y > SHOOTER_PF_H) b->active = false;
    }

    // —— 碰撞:玩家子弹 vs 敌人 ——
    for (int b = 0; b < SHOOTER_MAX_BULLETS; b++) {
        shooter_shot_t *blt = &m->bullets[b];
        if (!blt->active) continue;
        for (int e = 0; e < SHOOTER_MAX_ENEMIES; e++) {
            shooter_enemy_t *en = &m->enemies[e];
            if (!en->active) continue;
            if (rect_hit(blt->x, blt->y, SHOOTER_BULLET_W, SHOOTER_BULLET_H,
                         en->x, en->y, SHOOTER_ENEMY_W, SHOOTER_ENEMY_H)) {
                blt->active = false;
                if (--en->hp == 0) {
                    en->active = false;
                    m->score += 10u * en->type;
                    spawn_explosion(m, en->x + SHOOTER_ENEMY_W / 2,
                                       en->y + SHOOTER_ENEMY_H / 2);
                    maybe_drop_powerup(m, en->x, en->y, en->type);
                    killed = true;
                    m->kills++;
                    // 击杀满本关目标:召唤 BOSS(本关末 BOSS 战)
                    if (m->kills >= kills_to_boss(m->level) && !m->boss_phase && !m->boss.active) {
                        spawn_boss(m);
                        m->boss_phase = true;
                    }
                } else {
                    hit = true;   // 中等/精英敌人:需多发命中
                }
                break;
            }
        }
    }

    // —— BOSS 战:纵向摆动(竖立于左墙) + 周期散弹 + 吃玩家子弹 ——
    if (m->boss_phase && m->boss.active) {
        shooter_boss_t *bs = &m->boss;
        bs->phase++;
        // 三角波纵向摆动(0..64..0 映射到 6..6+AMP),x 固定在左墙
        uint8_t half = bs->phase & 0x7F;
        int16_t pos = (half < 64) ? (int16_t)half : (int16_t)(128 - half);
        bs->y = 6 + pos * BOSS_AMP / 64;
        // 周期散弹(间隔随等级缩短)
        if (bs->fire_cd > 0) bs->fire_cd--;
        else {
            boss_fire(m);
            int16_t cd = BOSS_FIRE_BASE - (int16_t)m->level * 4;
            bs->fire_cd = (cd < 30) ? 30 : (uint8_t)cd;
        }
        // 玩家子弹 vs BOSS
        for (int i = 0; i < SHOOTER_MAX_BULLETS; i++) {
            shooter_shot_t *blt = &m->bullets[i];
            if (!blt->active) continue;
            if (rect_hit(blt->x, blt->y, SHOOTER_BULLET_W, SHOOTER_BULLET_H,
                         bs->x, bs->y, SHOOTER_BOSS_W, SHOOTER_BOSS_H)) {
                blt->active = false;
                if (--bs->hp == 0) {
                    bs->active = false;
                    m->boss_phase = false;
                    m->score += 200u;
                    // 多重爆炸
                    spawn_explosion(m, bs->x + SHOOTER_BOSS_W / 2, bs->y + SHOOTER_BOSS_H / 2);
                    spawn_explosion(m, bs->x + SHOOTER_BOSS_W / 4, bs->y + SHOOTER_BOSS_H / 2);
                    spawn_explosion(m, bs->x + 3 * SHOOTER_BOSS_W / 4, bs->y + SHOOTER_BOSS_H / 2);
                    if (m->level < 9) { m->level++; level_up = true; }
                    m->kills = 0;
                    boss_killed = true;
                    break;
                } else {
                    hit = true;
                }
            }
        }
    }

    // —— 奖励右移(飞向右侧玩家) + 玩家拾取 ——
    for (int i = 0; i < SHOOTER_MAX_POWERUPS; i++) {
        shooter_powerup_t *p = &m->powerups[i];
        if (!p->active) continue;
        p->x += POWERUP_FALL;
        if (p->x > SHOOTER_PF_W) { p->active = false; continue; }
        if (rect_hit(p->x, p->y, POWERUP_W, POWERUP_H,
                     m->player_x, m->player_y, SHOOTER_PLAYER_W, SHOOTER_PLAYER_H)) {
            m->bullet_mode = p->type;   // PU_* 与 BM_* 同值,直接赋
            m->bullet_mode_shots = 100;   // 100 次发射
            m->bullet_mode_ticks = 3000;  // 60 秒(50fps × 60)
            p->active = false;
            pickup = true;
        }
    }

    // —— 碰撞:敌弹 / 敌人 vs 玩家 ——
    if (m->invuln == 0) {
        for (int i = 0; i < SHOOTER_MAX_EBULLETS; i++) {
            shooter_shot_t *eb = &m->ebullets[i];
            if (!eb->active) continue;
            if (rect_hit(eb->x, eb->y, SHOOTER_BULLET_W, SHOOTER_BULLET_H,
                         m->player_x, m->player_y, SHOOTER_PLAYER_W, SHOOTER_PLAYER_H)) {
                eb->active = false;
                player_hit = true;
                break;
            }
        }
        if (!player_hit) {
            for (int i = 0; i < SHOOTER_MAX_ENEMIES; i++) {
                shooter_enemy_t *en = &m->enemies[i];
                if (!en->active) continue;
                if (rect_hit(en->x, en->y, SHOOTER_ENEMY_W, SHOOTER_ENEMY_H,
                             m->player_x, m->player_y, SHOOTER_PLAYER_W, SHOOTER_PLAYER_H)) {
                    en->active = false;
                    player_hit = true;
                    break;
                }
            }
        }
        if (player_hit) {
            m->lives--;
            m->invuln = INVULN_TICKS;
            // 被击中后恢复普通单发子弹
            m->bullet_mode = BM_NORMAL;
            m->bullet_mode_shots = 0;
            m->bullet_mode_ticks = 0;
            if (m->lives == 0) {
                m->state = SHOOTER_GAME_OVER;
            }
        }
    } else {
        m->invuln--;
    }

    // 事件优先级:游戏结束 > BOSS击杀 > 玩家被击中 > 升级 > 拾取 > 击毁 > 命中 > 开火
    if (m->state == SHOOTER_GAME_OVER) evt = SHOOTER_EVT_GAME_OVER;
    else if (boss_killed)  evt = SHOOTER_EVT_BOSS_KILL;
    else if (player_hit)   evt = SHOOTER_EVT_PLAYER_HIT;
    else if (level_up)     evt = SHOOTER_EVT_LEVEL_UP;
    else if (pickup)       evt = SHOOTER_EVT_PICKUP;
    else if (killed)       evt = SHOOTER_EVT_KILL;
    else if (hit)          evt = SHOOTER_EVT_HIT;
    else if (fired)        evt = SHOOTER_EVT_FIRED;
    return evt;
}
