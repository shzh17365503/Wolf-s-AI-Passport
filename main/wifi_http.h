// main/wifi_http.h —— SoftAP 热点 + HTTP 服务
#pragma once
#include <stdbool.h>
#include "esp_err.h"

extern char g_ssid[32];

esp_err_t wifi_http_start(void);