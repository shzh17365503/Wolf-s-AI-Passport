// main/badge_web.h —— 电子工牌 SoftAP 热点 + HTTP 后台
#pragma once
#include "esp_err.h"

// 启动 SoftAP(FoloToy-Badge @ 192.168.5.1) + HTTP 配置后台
esp_err_t badge_web_start(void);

// 工牌配置后台的访问地址，用于日志/提示
const char *badge_web_url(void);