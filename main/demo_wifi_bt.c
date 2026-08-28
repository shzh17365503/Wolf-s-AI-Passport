// demo_wifi_bt.c —— WiFi 连接 + SNTP 时间同步 + BLE 时间写入 + 状态显示页
//
// WiFi: 自动连接用户 WiFi,连接成功后启动 SNTP 自动同步网络时间(UTC+8)
// BLE:  NimBLE 外设模式,广播 "Wolf.Shi",提供 GATT 时间写入服务
//
// BLE 时间同步协议:
//   1. 手机用 nRF Connect / LightBlue 等 BLE 工具搜索并连接 "Wolf.Shi"
//   2. 找到服务 FFE0,特征 FFE1
//   3. 写入 4 字节 uint32(小端 Unix 时间戳,即 epoch 秒数)
//   4. 设备立即更新系统时间
//
// WiFi 时间同步:
//   设备自动连接 WiFi → SNTP 从 pool.ntp.org 获取 UTC 时间 → 设为系统时间
//   时区已设为 CST-8 (UTC+8,中国标准时间)

#include "demo_wifi_bt.h"
#include "ui_pixel.h"
#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "bsp_display.h"
#include "bsp_button.h"

// WiFi
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"

// SNTP
#include "esp_sntp.h"

// BLE (NimBLE)
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "os/os_mbuf.h"

// FreeRTOS
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <time.h>
#include <sys/time.h>
#include <string.h>

static const char *TAG = "wifi_bt";

// ── 配置 ──────────────────────────────────────────────────────────
#define WIFI_SSID "Netcore-Art.Wolf"
#define WIFI_PASS "warkoper19870609"
#define BLE_NAME  "Wolf.Shi"

// GATT UUID(16-bit 自定义)
#define SVC_UUID  0xFFE0
#define CHR_UUID  0xFFE1

// ── 状态 ──────────────────────────────────────────────────────────
typedef enum { WIFI_OFF, WIFI_CONNECTING, WIFI_CONNECTED, WIFI_FAILED } wifi_st_t;
typedef enum { BLE_OFF, BLE_ADVERTISING, BLE_CONNECTED } ble_st_t;

static wifi_st_t s_wifi_st = WIFI_OFF;
static ble_st_t  s_ble_st  = BLE_OFF;
static char      s_wifi_ip[16] = "";
static bool      s_sntp_synced = false;
static bool      s_bt_time_synced = false;
static bool      s_initialized = false;
static int       s_retry = 0;

// ── UI ────────────────────────────────────────────────────────────
static lv_obj_t *s_scr;
static lv_obj_t *s_wifi_line;
static lv_obj_t *s_wifi_detail;
static lv_obj_t *s_ble_line;
static lv_obj_t *s_ble_detail;
static lv_obj_t *s_ntp_line;
static lv_obj_t *s_time_line;
static lv_obj_t *s_hint;
static esp_timer_handle_t s_timer;

// ══ SNTP ══════════════════════════════════════════════════════════
static void sntp_start(void) {
    if (s_sntp_synced) return;
    ESP_LOGI(TAG, "启动 SNTP 时间同步");
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.nist.gov");
    esp_sntp_init();
}

// ══ WiFi ═════════════════════════════════════════════════════════
static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            esp_wifi_connect();
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_wifi_st = WIFI_FAILED;
            s_retry++;
            if (s_retry <= 5) {
                esp_wifi_connect();
                s_wifi_st = WIFI_CONNECTING;
                ESP_LOGI(TAG, "WiFi 重试 %d", s_retry);
            } else {
                ESP_LOGW(TAG, "WiFi 连接失败,放弃");
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        s_wifi_st = WIFI_CONNECTED;
        snprintf(s_wifi_ip, sizeof(s_wifi_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_retry = 0;
        ESP_LOGI(TAG, "WiFi 已连接 IP:%s", s_wifi_ip);
        sntp_start();
    }
}

static void wifi_start(void) {
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL);

    wifi_config_t wc = {0};
    strncpy((char *)wc.sta.ssid, WIFI_SSID, sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, WIFI_PASS, sizeof(wc.sta.password) - 1);

    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    esp_wifi_start();
    s_wifi_st = WIFI_CONNECTING;
}

// ══ BLE GATT 服务 ════════════════════════════════════════════════
static ble_uuid16_t s_svc_uuid = {.u = {.type = BLE_UUID_TYPE_16}, .value = SVC_UUID};
static ble_uuid16_t s_chr_uuid = {.u = {.type = BLE_UUID_TYPE_16}, .value = CHR_UUID};

// GATT 写入回调:手机写入 4 字节 Unix 时间戳 → 更新系统时间
static int gatt_access(uint16_t conn, uint16_t attr,
                       struct ble_gatt_access_ctxt *ctxt, void *arg) {
    (void)conn; (void)attr; (void)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t buf[8];
        int len = OS_MBUF_PKTLEN(ctxt->om);
        if (len >= 4) {
            os_mbuf_copydata(ctxt->om, 0, 4, buf);
            uint32_t epoch;
            memcpy(&epoch, buf, 4);
            struct timeval tv = { (time_t)epoch, 0 };
            settimeofday(&tv, NULL);
            s_bt_time_synced = true;
            ESP_LOGI(TAG, "BLE 时间同步: epoch=%u", (unsigned)epoch);
        }
    }
    return 0;
}

// 特征列表(必须 static,NimBLE 会持续引用)
static struct ble_gatt_chr_def s_chrs[] = {
    { .uuid = &s_chr_uuid.u, .access_cb = gatt_access, .flags = BLE_GATT_CHR_F_WRITE },
    { .uuid = NULL }  // 结束标记
};

static const struct ble_gatt_svc_def gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = s_chrs,
    },
    { .uuid = NULL }  // 结束标记
};

// ══ BLE GAP 事件 ══════════════════════════════════════════════════
static int gap_event(struct ble_gap_event *ev, void *arg) {
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_ble_st = BLE_CONNECTED;
            ESP_LOGI(TAG, "BLE 已连接");
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "BLE 断开,重新广播");
        s_ble_st = BLE_ADVERTISING;
        break;
    }
    return 0;
}

static void start_advertising(void) {
    struct ble_hs_adv_fields f;
    memset(&f, 0, sizeof(f));
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;

    const char *name = ble_svc_gap_device_name();
    f.name = (uint8_t *)name;
    f.name_len = strlen(name);
    f.name_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&f);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_set_fields rc=%d", rc);
        return;
    }

    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof(p));
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;

    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc == 0) {
        s_ble_st = BLE_ADVERTISING;
        ESP_LOGI(TAG, "BLE 开始广播: %s", name);
    }
}

static void on_sync(void) {
    start_advertising();
}

static void on_reset(int reason) {
    ESP_LOGW(TAG, "BLE reset reason=%d", reason);
}

static void nimble_task(void *param) {
    (void)param;
    nimble_port_run();  // 不会返回
}

static void ble_start(void) {
    ESP_ERROR_CHECK(nimble_port_init());

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;

    ble_svc_gap_device_name_set(BLE_NAME);
    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_gatts_count_cfg(gatt_svcs);
    assert(rc == 0);
    rc = ble_gatts_add_svcs(gatt_svcs);
    assert(rc == 0);

    nimble_port_freertos_init(nimble_task);
}

// ══ 初始化(延迟到进入状态页时才调用,避免开机抢占堆内存)════════
void wifi_bt_init(void) {
    if (s_initialized) return;
    s_initialized = true;

    // NVS (WiFi 需要)
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    // 网络 + 事件循环
    esp_netif_init();
    esp_event_loop_create_default();

    // 时区:UTC+8 (中国标准时间)
    setenv("TZ", "CST-8", 1);
    tzset();

    // WiFi
    wifi_start();

    // BLE
    ble_start();

    ESP_LOGI(TAG, "WiFi+BT 初始化完成");
}

// ══ 状态显示页 ═══════════════════════════════════════════════════
static void status_timer_cb(void *arg) {
    (void)arg;
    if (!s_scr || !bsp_lvgl_lock(100)) return;

    // 检查 SNTP 是否已同步
    if (!s_sntp_synced && sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
        s_sntp_synced = true;
        ESP_LOGI(TAG, "SNTP 时间同步成功");
    }

    // WiFi 状态
    const char *ws;
    switch (s_wifi_st) {
    case WIFI_OFF:        ws = "OFF"; break;
    case WIFI_CONNECTING: ws = "Connecting..."; break;
    case WIFI_CONNECTED:  ws = "Connected"; break;
    case WIFI_FAILED:      ws = "Failed"; break;
    default:              ws = "?";
    }
    lv_label_set_text_fmt(s_wifi_line, "WiFi: %s", ws);
    if (s_wifi_st == WIFI_CONNECTED && s_wifi_ip[0])
        lv_label_set_text_fmt(s_wifi_detail, "IP: %s", s_wifi_ip);
    else
        lv_label_set_text(s_wifi_detail, "SSID: " WIFI_SSID);

    // BLE 状态
    const char *bs;
    switch (s_ble_st) {
    case BLE_OFF:         bs = "Off"; break;
    case BLE_ADVERTISING: bs = "Advertising"; break;
    case BLE_CONNECTED:   bs = "Connected"; break;
    default:              bs = "?";
    }
    lv_label_set_text_fmt(s_ble_line, "BT: %s", bs);
    lv_label_set_text(s_ble_detail, "Name: " BLE_NAME);

    // NTP 状态
    if (s_sntp_synced || s_bt_time_synced) {
        lv_label_set_text(s_ntp_line, "NTP: Synced");
    } else {
        lv_label_set_text(s_ntp_line, "NTP: Waiting...");
    }

    // 当前时间
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    lv_label_set_text_fmt(s_time_line, "%04d-%02d-%02d %02d:%02d",
                          t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                          t.tm_hour, t.tm_min);

    bsp_lvgl_unlock();
}

void demo_wifi_bt_enter(void) {
    // 延迟初始化:只在进入状态页时才启动 WiFi+BLE,避免开机抢占堆内存
    wifi_bt_init();

    s_scr = lv_obj_create(NULL);
    lv_obj_set_size(s_scr, 240, 320);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(0x0D1B2A), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 标题
    lv_obj_t *title = lv_label_create(s_scr);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(title, "WiFi & BT");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    // WiFi 区
    s_wifi_line = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_wifi_line, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_wifi_line, lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_wifi_line, LV_ALIGN_TOP_LEFT, 12, 50);

    s_wifi_detail = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_wifi_detail, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_wifi_detail, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_wifi_detail, LV_ALIGN_TOP_LEFT, 12, 72);

    // BLE 区
    s_ble_line = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_ble_line, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_ble_line, lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_ble_line, LV_ALIGN_TOP_LEFT, 12, 110);

    s_ble_detail = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_ble_detail, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_ble_detail, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_ble_detail, LV_ALIGN_TOP_LEFT, 12, 132);

    // NTP 区
    s_ntp_line = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_ntp_line, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_ntp_line, lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_ntp_line, LV_ALIGN_TOP_LEFT, 12, 170);

    // 时间
    s_time_line = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_time_line, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_time_line, lv_color_hex(0x00FF88), 0);
    lv_obj_align(s_time_line, LV_ALIGN_TOP_LEFT, 12, 195);

    // 提示
    s_hint = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(0x88CCFF), 0);
    lv_label_set_text(s_hint, "Long OK: back");
    lv_obj_align(s_hint, LV_ALIGN_BOTTOM_MID, 0, -10);

    // 状态更新定时器(每 2 秒,降低 LVGL 文本重分配压力)
    const esp_timer_create_args_t timer_args = {
        .callback = status_timer_cb,
        .name = "wifi_bt_status",
    };
    esp_timer_create(&timer_args, &s_timer);
    esp_timer_start_periodic(s_timer, 2000000);  // 2s

    status_timer_cb(NULL);
    lv_screen_load(s_scr);
}

void demo_wifi_bt_exit(void) {
    if (s_timer) {
        esp_timer_stop(s_timer);
        esp_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_scr) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
}

void demo_wifi_bt_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    // 长按 OK 由 main.c 拦截返回,此页仅显示
    (void)btn;
    (void)ev;
}
