// main/shooter_model.h —— 打飞机游戏的纯逻辑模型(不依赖 LVGL / ESP-IDF 外设)。
// 刻意与渲染分离:可在主机上单测,也方便 demo_shooter.c 每帧从模型状态绘制。
#pragma once

#include <stdbool.h>
#include <stdint.h>

// 游戏区逻辑像素尺寸(与 demo_shooter.c 的 framebuf 一致,实际 180x240):
// 180x240 小缓冲(约 86KB)在 C3 上内存充足;渲染后再经 lv_image 拉伸铺满
// 240x320 物理屏(1.5 倍放大,较旧的 120x160 的 2 倍放大更小、视野更开阔,
// 可拉开玩家与敌人之间的距离)。
// 逻辑保持“变相横屏”:屏幕不做显示旋转,竖屏物理方向,但游戏逻辑横向——
// 敌人从左往右飞、玩家守右边底线、玩家子弹右→左、所有贴图旋转 90°。
#define SHOOTER_PF_W 180
#define SHOOTER_PF_H 240

// 以下实体宽度/高度均为【旋转 90° 后】在竖屏物理坐标里的尺寸:
//   - 玩家 11×9 sprite 逆时针转 90° → 9×11
//   - 敌人 11×8 sprite 逆时针转 90° → 8×11
//   - 玩家子弹 2×5 → 5×2(横向飞行)
#define SHOOTER_PLAYER_W 9
#define SHOOTER_PLAYER_H 11

#define SHOOTER_BULLET_W 5
#define SHOOTER_BULLET_H 2

#define SHOOTER_ENEMY_W 8
#define SHOOTER_ENEMY_H 11

// BOSS 32×20 sprite 旋转 90° → 20×32(竖立于左墙,纵向摆动)。
#define SHOOTER_BOSS_W 20
#define SHOOTER_BOSS_H 32
#define SHOOTER_BOSS_HP 5

// 实体池上限:C3 无 PSRAM,用定长数组避免运行期分配。
#define SHOOTER_MAX_BULLETS  12
#define SHOOTER_MAX_ENEMIES   10
#define SHOOTER_MAX_EBULLETS  16   // 高等级 BOSS 弹幕一发自 9 发,须在敌弹池内容纳
#define SHOOTER_MAX_STARS     24
#define SHOOTER_MAX_EXPLOSIONS 8
#define SHOOTER_MAX_POWERUPS   4
#define SHOOTER_EXP_AGE       12   // 爆炸持续 tick(约 240ms)

typedef enum {
    SHOOTER_READY = 0,   // 进入页面后短暂就绪(本实现直接进入 PLAYING,保留以备扩展)
    SHOOTER_PLAYING,
    SHOOTER_PAUSED,
    SHOOTER_GAME_OVER,
} shooter_state_t;

// step 一次返回的事件,用于触发音效。多事件在同一 tick 合并时按优先级取一个。
typedef enum {
    SHOOTER_EVT_NONE = 0,
    SHOOTER_EVT_FIRED,      // 玩家开火
    SHOOTER_EVT_HIT,        // 命中敌人但未击毁
    SHOOTER_EVT_KILL,       // 击毁敌人
    SHOOTER_EVT_PLAYER_HIT, // 玩家被击中
    SHOOTER_EVT_GAME_OVER,
    SHOOTER_EVT_LEVEL_UP,
    SHOOTER_EVT_BOSS_KILL,   // 击杀 BOSS(进下一关)
    SHOOTER_EVT_PICKUP,      // 拾取奖励
} shooter_event_t;

// 奖励类型(掉落物)与子弹模式(玩家持有)。一一对应。
// S=散弹 B=反弹 T=三向 R=速射 L=激光
typedef enum { PU_NONE = 0, PU_SHOTGUN, PU_BOUNCE, PU_TRIPLE, PU_RAPID, PU_LASER } shooter_pu_t;
typedef enum { BM_NORMAL = 0, BM_SHOTGUN, BM_BOUNCE, BM_TRIPLE, BM_RAPID, BM_LASER } shooter_bm_t;
#define SHOOTER_BM_COUNT 6   // BM_NORMAL..BM_LASER

typedef struct {
    int16_t x, y;
    int16_t vx;      // 垂直速度分量(子弹横向飞行时的上下偏移;散弹/三向/反弹用)
    int8_t bounce;   // 反弹剩余次数,-1 表示不反弹
    bool active;
} shooter_shot_t;

typedef struct {
    int16_t x, y;
    uint8_t type;   // 1..3,决定颜色/血量/分值
    uint8_t hp;
    uint8_t drift;  // 水平摆动相位
    bool active;
} shooter_enemy_t;

typedef struct {
    int16_t x, y;      // 爆炸中心
    uint8_t age;        // 0..SHOOTER_EXP_AGE
    bool active;
} shooter_exp_t;

typedef struct {
    int16_t x, y;
    uint8_t type;       // PU_SHOTGUN/BOUNCE/TRIPLE
    bool active;
} shooter_powerup_t;

typedef struct {
    int16_t x, y;
    uint8_t hp;
    uint8_t fire_cd;
    uint8_t phase;      // 移动相位(正弦摆动)
    bool active;
} shooter_boss_t;

typedef struct {
    int16_t player_x;
    int16_t player_y;          // 固定在底部
    shooter_shot_t bullets[SHOOTER_MAX_BULLETS];
    shooter_enemy_t enemies[SHOOTER_MAX_ENEMIES];
    shooter_shot_t ebullets[SHOOTER_MAX_EBULLETS];
    shooter_exp_t explosions[SHOOTER_MAX_EXPLOSIONS];
    shooter_powerup_t powerups[SHOOTER_MAX_POWERUPS];
    shooter_boss_t boss;
    uint8_t bullet_mode;     // 当前子弹模式 BM_*
    uint8_t bullet_mode_shots;  // 剩余发射次数(0=普通模式/不计数)
    uint16_t bullet_mode_ticks; // 剩余持续 tick(50fps,3000=60s)
    bool boss_phase;         // true=本关 BOSS 战中,停刷普通敌
    int16_t star_x[SHOOTER_MAX_STARS];
    int16_t star_y[SHOOTER_MAX_STARS];
    uint8_t star_spd[SHOOTER_MAX_STARS];
    uint32_t score;
    uint16_t kills;
    uint8_t lives;
    uint8_t level;
    uint8_t invuln;            // 被击中后的无敌帧(tick)
    shooter_state_t state;
    uint32_t rng;
    uint16_t tick;
    uint16_t fire_cd;          // 下次自动开火倒计时
    uint16_t spawn_cd;         // 下次刷敌倒计时
    int8_t move_dir;           // -1 左 / 0 停 / +1 右(由按键持有方向驱动)
    uint8_t move_acc;          // 持续移动的累积,控制重复移动节奏
} shooter_model_t;

void shooter_model_init(shooter_model_t *m, uint32_t seed);
void shooter_model_reset(shooter_model_t *m);
// 设置当前持有的移动方向(-1/0/+1)。在按键 PRESS/CLICK 时由 demo 层调用。
void shooter_model_set_move(shooter_model_t *m, int8_t dir);
bool shooter_model_toggle_pause(shooter_model_t *m);
// 推进一个 tick(20ms)。返回本 tick 的事件用于音效。
shooter_event_t shooter_model_step(shooter_model_t *m);
