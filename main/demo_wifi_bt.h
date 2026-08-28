#pragma once
#include "bsp_button.h"

// 初始化 WiFi+BLE(在 app_main 中调用,后台运行)
void wifi_bt_init(void);

// 状态显示页
void demo_wifi_bt_enter(void);
void demo_wifi_bt_exit(void);
void demo_wifi_bt_key(bsp_btn_t btn, bsp_btn_ev_t ev);
