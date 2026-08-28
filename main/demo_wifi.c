// demo_wifi.c —— WiFi 连接 + SNTP 时间同步 + 状态显示页(独立模块)
//
// WiFi: 自动连接用户 WiFi,连接成功后启动 SNTP 自动同步网络时间(UTC+8)
// 进入此页面才启动 WiFi,避免开机抢占堆内存
// 所有初始化用软错误处理,失败时不 panic 而是显示错误信息

#include "demo_wifi.h"
#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "bsp_display.h"
#include "bsp_button.h"

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "esp_sntp.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <time.h>
#include <sys/time.h>
#include <string.h>

static const char *TAG = "demo_wifi";

#define WIFI_SSID "Netcore-Art.Wolf"
#define WIFI_PASS "warkoper19870609"

typedef enum { WIFI_ST_OFF, WIFI_ST_CONNECTING, WIFI_ST_CONNECTED, WIFI_ST_FAILED } wifi_st_t;

static wifi_st_t s_wifi_st = WIFI_ST_OFF;
static char      s_wifi_ip[16] = "";
static bool      s_sntp_synced = false;
static bool      s_wifi_inited = false;
static bool      s_base_inited = false;
static int       s_retry = 0;

// UI
static lv_obj_t *s_scr;
static lv_obj_t *s_wifi_line;
static lv_obj_t *s_wifi_detail;
static lv_obj_t *s_ntp_line;
static lv_obj_t *s_time_line;
static lv_obj_t *s_hint;
static esp_timer_handle_t s_timer;

// ── 共享基础初始化(WiFi 和 BT 模块共用,只执行一次)──────────────
// 声明在 demo_bt.c 中也用,这里定义为一个可被外部调用的函数
static void base_init(void) {
    if (s_base_inited) return;
    s_base_inited = true;

    // NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 擦除重建");
        nvs_flash_erase();
        nvs_flash_init();
    }

    // 网络 + 事件循环
    esp_netif_init();
    esp_event_loop_create_default();

    // 时区:UTC+8
    setenv("TZ", "CST-8", 1);
    tzset();

    ESP_LOGI(TAG, "基础初始化完成(NVS+netif+event loop+TZ)");
}

// ── SNTP ──────────────────────────────────────────────────────────
static void sntp_start(void) {
    if (s_sntp_synced) return;
    ESP_LOGI(TAG, "启动 SNTP");
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.nist.gov");
    esp_sntp_init();
}

// ── WiFi 事件 ─────────────────────────────────────────────────────
static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            esp_wifi_connect();
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_wifi_st = WIFI_ST_FAILED;
            s_retry++;
            if (s_retry <= 5) {
                esp_wifi_connect();
                s_wifi_st = WIFI_ST_CONNECTING;
                ESP_LOGI(TAG, "WiFi 重试 %d", s_retry);
            } else {
                ESP_LOGW(TAG, "WiFi 连接失败,放弃");
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        s_wifi_st = WIFI_ST_CONNECTED;
        snprintf(s_wifi_ip, sizeof(s_wifi_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_retry = 0;
        ESP_LOGI(TAG, "WiFi 已连接 IP:%s", s_wifi_ip);
        sntp_start();
    }
}

// ── WiFi 初始化(软错误处理,不 panic)──────────────────────────────
static void wifi_start(void) {
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init 失败: %s", esp_err_to_name(err));
        s_wifi_st = WIFI_ST_FAILED;
        return;
    }

    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL);

    wifi_config_t wc = {0};
    strncpy((char *)wc.sta.ssid, WIFI_SSID, sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, WIFI_PASS, sizeof(wc.sta.password) - 1);

    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start 失败: %s", esp_err_to_name(err));
        s_wifi_st = WIFI_ST_FAILED;
        return;
    }
    s_wifi_st = WIFI_ST_CONNECTING;
    s_wifi_inited = true;
    ESP_LOGI(TAG, "WiFi 已启动,正在连接 %s ...", WIFI_SSID);
}

// ── 异步初始化任务(不阻塞 LVGL 线程)──────────────────────────────
static void wifi_init_task(void *arg) {
    (void)arg;
    base_init();
    wifi_start();
    vTaskDelete(NULL);
}

// ── 状态显示页 ────────────────────────────────────────────────────
static void status_timer_cb(void *arg) {
    (void)arg;
    if (!s_scr || !bsp_lvgl_lock(100)) return;

    if (!s_sntp_synced && sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
        s_sntp_synced = true;
        ESP_LOGI(TAG, "SNTP 同步成功");
    }

    const char *ws;
    switch (s_wifi_st) {
    case WIFI_ST_OFF:        ws = "Off"; break;
    case WIFI_ST_CONNECTING: ws = "Connecting..."; break;
    case WIFI_ST_CONNECTED:  ws = "Connected"; break;
    case WIFI_ST_FAILED:     ws = "Failed"; break;
    default:                 ws = "?";
    }
    lv_label_set_text_fmt(s_wifi_line, "WiFi: %s", ws);
    if (s_wifi_st == WIFI_ST_CONNECTED && s_wifi_ip[0])
        lv_label_set_text_fmt(s_wifi_detail, "IP: %s", s_wifi_ip);
    else
        lv_label_set_text(s_wifi_detail, "SSID: " WIFI_SSID);

    if (s_sntp_synced)
        lv_label_set_text(s_ntp_line, "NTP: Synced");
    else
        lv_label_set_text(s_ntp_line, "NTP: Waiting...");

    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    lv_label_set_text_fmt(s_time_line, "%04d-%02d-%02d %02d:%02d",
                          t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                          t.tm_hour, t.tm_min);

    bsp_lvgl_unlock();
}

void demo_wifi_enter(void) {
    s_scr = lv_obj_create(NULL);
    lv_obj_set_size(s_scr, 240, 320);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(0x0D1B2A), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(s_scr);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(title, "WiFi");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    s_wifi_line = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_wifi_line, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_wifi_line, lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_wifi_line, LV_ALIGN_TOP_LEFT, 12, 50);

    s_wifi_detail = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_wifi_detail, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_wifi_detail, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_wifi_detail, LV_ALIGN_TOP_LEFT, 12, 72);

    s_ntp_line = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_ntp_line, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_ntp_line, lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_ntp_line, LV_ALIGN_TOP_LEFT, 12, 110);

    s_time_line = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_time_line, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_time_line, lv_color_hex(0x00FF88), 0);
    lv_obj_align(s_time_line, LV_ALIGN_TOP_LEFT, 12, 140);

    s_hint = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(0x88CCFF), 0);
    lv_label_set_text(s_hint, "Long OK: back");
    lv_obj_align(s_hint, LV_ALIGN_BOTTOM_MID, 0, -10);

    // 异步初始化 WiFi(不阻塞 LVGL 线程)
    if (!s_wifi_inited) {
        xTaskCreate(wifi_init_task, "wifi_init", 4096, NULL, 5, NULL);
    }

    const esp_timer_create_args_t timer_args = {
        .callback = status_timer_cb,
        .name = "wifi_status",
    };
    esp_timer_create(&timer_args, &s_timer);
    esp_timer_start_periodic(s_timer, 2000000);

    status_timer_cb(NULL);
    lv_screen_load(s_scr);
}

void demo_wifi_exit(void) {
    if (s_timer) {
        esp_timer_stop(s_timer);
        esp_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_scr) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    // WiFi 仍在后台运行(保持连接)
}

void demo_wifi_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    (void)btn;
    (void)ev;
}
