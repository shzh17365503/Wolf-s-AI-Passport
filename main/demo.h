// main/demo.h —— 每个演示页实现的统一接口。
// 新增一个演示页 = 实现这三个函数 + 在 main.c 的 DEMOS[] 里加一行。
#pragma once

#include "bsp_button.h"

typedef struct {
    const char *name;
    void (*enter)(void);                          // 建自己的屏并载入
    void (*exit)(void);                           // 删屏、停定时器、释放资源
    void (*key)(bsp_btn_t btn, bsp_btn_ev_t ev);  // 收按键(长按确定已被 main 拦截)
} demo_entry_t;

// 各演示页(定义在各自的 .c 里)
void demo_display_enter(void); void demo_display_exit(void);
void demo_display_key(bsp_btn_t btn, bsp_btn_ev_t ev);

void demo_button_enter(void);  void demo_button_exit(void);
void demo_button_key(bsp_btn_t btn, bsp_btn_ev_t ev);

void demo_audio_enter(void);   void demo_audio_exit(void);
void demo_audio_key(bsp_btn_t btn, bsp_btn_ev_t ev);

void demo_battery_enter(void); void demo_battery_exit(void);
void demo_battery_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === 打飞机游戏 ===
void demo_shooter_enter(void); void demo_shooter_exit(void);
void demo_shooter_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === 反弹球(打砖块)===
void demo_breakout_enter(void); void demo_breakout_exit(void);
void demo_breakout_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === 设置时间 ===
void demo_settime_enter(void); void demo_settime_exit(void);
void demo_settime_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === 退休计算器(上海) ===
void demo_retire_calc_enter(void); void demo_retire_calc_exit(void);
void demo_retire_calc_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === 井字棋(Tic-Tac-Toe,VS CPU / 双人) ===
void demo_ttt_enter(void); void demo_ttt_exit(void);
void demo_ttt_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === 五子棋(Gomoku,VS CPU / 双人) ===
void demo_gomoku_enter(void); void demo_gomoku_exit(void);
void demo_gomoku_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === 黑白棋(Reversi/Othello,VS CPU / 双人) ===
void demo_reversi_enter(void); void demo_reversi_exit(void);
void demo_reversi_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === 分贝检测仪(Sound Meter) ===
void demo_soundmeter_enter(void); void demo_soundmeter_exit(void);
void demo_soundmeter_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === PPT Remote(BLE HID 键盘遥控器) ===
void demo_ppt_enter(void); void demo_ppt_exit(void);
void demo_ppt_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === 电子工牌(Badge:3 张工牌 + SoftAP 后台) ===
void demo_badge_enter(void); void demo_badge_exit(void);
void demo_badge_key(bsp_btn_t btn, bsp_btn_ev_t ev);

// === 相册(照片上传/浏览/轮播/设置 + SoftAP 后台 192.168.4.1) ===
void demo_albums_enter(void); void demo_albums_exit(void);
void demo_albums_key(bsp_btn_t btn, bsp_btn_ev_t ev);
