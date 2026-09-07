// main/breakout_model.h —— 反弹球(打砖块)纯逻辑模型(不依赖 LVGL / ESP-IDF 外设)。
// 刻意与渲染分离:可在主机上单测,也方便 demo_breakout.c 每帧从模型状态绘制。
//
// 玩法主题:经典打砖块,但整体旋转 90° 呈"变相横屏"——
//   - 屏幕保持竖屏(240x320 物理屏),游戏区为 180x240 小画布(约 86KB,拉伸铺满)。
//   - 方块固定在【左侧】,反弹板在【右侧】由玩家用 UP/DOWN 上下移动。
//   - 球在区域内弹跳,左侧/上/下边界为实心反弹;球从右侧(越过反弹板)出界则少一命。
//   - 反弹球打中左侧方块,不同颜色方块需要被击中不同次数才能消除。
//   - 方块消除后随机掉落道具:分裂多球 / 10 倍攻击(一次相当于 10 次) / 篮板变宽 / 负面篮板变窄。
#pragma once

#include <stdbool.h>
#include <stdint.h>

// 游戏区逻辑像素(与 demo_breakout.c 的 framebuf 一致,180x240 RGB565 ≈ 86KB)。
#define BREAKOUT_PF_W 180
#define BREAKOUT_PF_H 240

// 反弹板(右侧竖条)。板沿 y 轴移动;其"宽窄"指板沿 y 方向的长短。
#define BREAKOUT_PADDLE_X 166     // 板左侧 x
#define BREAKOUT_PADDLE_W 10      // 板厚(x 方向)
#define BREAKOUT_PADDLE_LEN_DEFAULT 30
#define BREAKOUT_PADDLE_LEN_MIN   16
#define BREAKOUT_PADDLE_LEN_MAX   60
#define BREAKOUT_PADDLE_SPEED     4     // 每 tick 移动 px

// 球
#define BREAKOUT_BALL_R    3      // 半径(绘成 6x6 方块)
#define BREAKOUT_BALL_SPEED 0     // 占位(实际 vx 见模型) 
#define BREAKOUT_MAX_BALLS 3      // 分裂后最多同时 3 球

// 方块墙(左侧竖排·旋转90°:方块长边竖向贴画布长边,整片贴满左侧,带随机空洞呈不规则)
#define BREAKOUT_BLOCK_COLS 7      // 横向深度(列)
#define BREAKOUT_BLOCK_W    8      // 短边(横向深度)
#define BREAKOUT_BLOCK_GAPX 3
#define BREAKOUT_BLOCK_X0   4
#define BREAKOUT_BLOCK_H    13     // 长边(竖向,沿画布长边 240)
#define BREAKOUT_BLOCK_GAPY 1      // 竖向间隔尽量小,容下 16 行
#define BREAKOUT_BLOCK_Y0   4
#define BREAKOUT_BLOCK_ROWS_MAX 16
#define BREAKOUT_MAX_BLOCKS (BREAKOUT_BLOCK_COLS * BREAKOUT_BLOCK_ROWS_MAX) // 112
#define BREAKOUT_BLOCK_HOLE_CHANCE 12   // 不规则:每格(初)有概率留空的百分比(%)
#define BREAKOUT_BLOCK_ROWS_BASE 16      // 第 1 关墙的行数(竖向高度),随等级 +1

// 道具
#define BREAKOUT_MAX_POWERS 4
#define BREAKOUT_POWER_W 8
#define BREAKOUT_POWER_H 8
#define BREAKOUT_POWER_DROP_CHANCE 22   // 方块消除时掉落概率(%)

typedef enum {
    PT_MULTI = 1,   // 球分裂成 3 个
    PT_POWER,       // 攻击力 ×10(300 tick ≈ 6s)
    PT_WIDE,        // 反弹板变宽
    PT_THIN,        // 反弹板变窄(负面)
} breakout_pu_t;

typedef enum {
    BRK_READY = 0,   // 进入页面后的初始界面
    BRK_PLAYING,
    BRK_PAUSED,
    BRK_GAME_OVER,
} brk_state_t;

typedef enum {
    BRK_EVT_NONE = 0,
    BRK_EVT_LAUNCH,     // 球发射
    BRK_EVT_PADDLE,     // 球被反弹板击中
    BRK_EVT_WALL,       // 碰左右上下墙(顶/底/左)
    BRK_EVT_BLOCK_HIT,  // 命中方块但未消除
    BRK_EVT_BLOCK_KILL, // 消除一个方块
    BRK_EVT_LEVEL_UP,   // 清空一关所有方块
    BRK_EVT_LOSE_LIFE,  // 球出界少一命
    BRK_EVT_GAME_OVER,
    BRK_EVT_POWERUP,    // 捡到道具
} brk_event_t;

typedef struct {
    int16_t x, y;         // 左上角
    uint8_t w, h;
    uint8_t hp;           // 当前剩余命中次数
    uint8_t hp_max;       // 初始命中次数(决定颜色)
    bool active;
} brk_block_t;

typedef struct {
    int16_t x, y;         // 球左上角(半径 BREAKOUT_BALL_R)
    int16_t vx, vy;       // 速度 px/tick
    bool active;
} brk_ball_t;

typedef struct {
    int16_t x, y;         // 道具左上角
    int16_t vy;           // 上下漂移速度(±1,增加移动趣味,碰到上下墙反弹)
    uint8_t type;         // breakout_pu_t
    bool active;
} brk_power_t;

typedef struct {
    brk_block_t blocks[BREAKOUT_MAX_BLOCKS];
    brk_ball_t  balls[BREAKOUT_MAX_BALLS];
    brk_power_t powers[BREAKOUT_MAX_POWERS];
    int16_t paddle_y;      // 反弹板顶端(y)
    uint8_t paddle_len;    // 板长(y 方向)
    uint32_t score;
    uint8_t lives;
    uint8_t level;
    uint16_t power_ticks;  // 剩余 10 倍攻击 tick
    int16_t active_balls;  // 当前在场上(active)的球数
    uint16_t launch_cd;    // 球发射/重发前的倒计时(tick)
    int8_t move_dir;      // 反弹板移动方向(-1 上 / 0 停 / +1 下)
    brk_state_t state;
    uint32_t rng;
    uint16_t tick;
} brk_model_t;

void breakout_model_init(brk_model_t *m, uint32_t seed);
void breakout_model_reset(brk_model_t *m);
void breakout_model_set_move(brk_model_t *m, int8_t dir);
bool breakout_model_toggle_pause(brk_model_t *m);
// 推进一个 tick(20ms)。返回本 tick 事件用于音效(多事件取优先级高的一个)。
brk_event_t breakout_model_step(brk_model_t *m);