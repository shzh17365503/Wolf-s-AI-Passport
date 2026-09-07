// main/wifi_http.h —— SoftAP 热点 + HTTP 服务
#pragma once
#include <stdbool.h>
#include "esp_err.h"

extern char g_ssid[32];

esp_err_t wifi_http_start(void);

// 开机早期调用:从 NVS 恢复上次同步的时区(TZ 环境变量)。配合主菜单的
// wifi_http_restore_time(),使相册退出触发的 esp_restart 软重启后 localtime
// 显示仍正确,不再东八区差 8 小时。
void wifi_http_restore_tz(void);

// 开机早期调用:从 NVS 恢复上次同步的 epoch(若比当前时钟新)。无可用保存值时静默跳过。
void wifi_http_restore_time(void);