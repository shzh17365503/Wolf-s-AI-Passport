#include "breakout_model.h"
#include <stdio.h>

// 简单的宿主模拟:验证反弹球游戏逻辑可推进、不卡死、能消块、能升降级。
static void run_one(uint32_t seed) {
    brk_model_t m;
    breakout_model_init(&m, seed);
    m.state = BRK_PLAYING;
    int prev_level = m.level;
    brk_event_t last = BRK_EVT_NONE;
    int max_level = 1;
    int blocks_start = 0;
    {
        int n = 0; for (int i = 0; i < BREAKOUT_MAX_BLOCKS; i++) if (m.blocks[i].active) n++;
        blocks_start = n;
    }
    int hits = 0, kills = 0, pad = 0, wall = 0, launch = 0, pows = 0;
    for (int tk = 0; tk < 20000; tk++) {
        // 完美防守 + 上偏:反弹板中心放在球心下方 len/4 处,
        // 让命中点 in 球心之上 → vv<0(向上),球回头撞向上方方块,验证能消块/通关。
        int target = BREAKOUT_PF_H / 2;
        for (int i = 0; i < BREAKOUT_MAX_BALLS; i++) {
            if (m.balls[i].active) { target = m.balls[i].y + BREAKOUT_BALL_R; break; }
        }
        int pc = target + m.paddle_len / 3;            // 板中心 = 球心 + len/3 → off=-len/3,保证 vv<0 向上
        int top = pc - m.paddle_len / 2;
        if (top < 0) top = 0;
        if (top > BREAKOUT_PF_H - m.paddle_len) top = BREAKOUT_PF_H - m.paddle_len;
        m.paddle_y = (int16_t)top;
        breakout_model_set_move(&m, 0);

        brk_event_t ev = breakout_model_step(&m);
        if (ev == BRK_EVT_BLOCK_HIT) hits++;
        else if (ev == BRK_EVT_BLOCK_KILL) kills++;
        else if (ev == BRK_EVT_PADDLE) pad++;
        else if (ev == BRK_EVT_WALL) wall++;
        else if (ev == BRK_EVT_LAUNCH) launch++;
        else if (ev == BRK_EVT_POWERUP) pows++;
        if (ev != BRK_EVT_NONE) last = ev;
        if (m.level > max_level) max_level = m.level;
        if (m.state == BRK_GAME_OVER) break;
        for (int i = 0; i < BREAKOUT_MAX_BALLS; i++) {
            if (!m.balls[i].active) continue;
            if (m.balls[i].x < -20 || m.balls[i].x > BREAKOUT_PF_W + 40 ||
                m.balls[i].y < -20 || m.balls[i].y > BREAKOUT_PF_H + 40) {
                printf("FAIL ball out-of-bounds seed=%lu ball=%d (%d,%d)\n",
                       (unsigned long)seed, i, m.balls[i].x, m.balls[i].y);
                return;
            }
        }
    }
    (void)prev_level;
    printf("seed=%lu blocks0=%d level=%d score=%lu lives=%u last=%d state=%d "
           "hits=%d kills=%d pad=%d wall=%d launch=%d pows=%d\n",
           (unsigned long)seed, blocks_start, m.level, (unsigned long)m.score,
           (unsigned)m.lives, (int)last, (int)m.state,
           hits, kills, pad, wall, launch, pows);
}

int main(void) {
    for (uint32_t seed = 1; seed <= 12; seed++) run_one(seed * 7919u);
    return 0;
}