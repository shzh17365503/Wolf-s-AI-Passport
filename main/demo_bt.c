// demo_bt.c —— BLE (NimBLE) 时间同步 + 状态显示页(独立模块)
//
// BLE: NimBLE 外设模式,广播 "Wolf.Shi",提供 GATT 时间写入服务
// 进入此页面才启动 BLE,避免开机抢占堆内存
// 所有初始化用软错误处理,失败时不 panic 而是显示错误信息
//
// BLE 时间同步协议:
//   1. 手机用 nRF Connect / LightBlue 等 BLE 工具搜索并连接 "Wolf.Shi"
//   2. 找到服务 FFE0,特征 FFE1
//   3. 写入 4 字节 uint32(小端 Unix 时间戳,即 epoch 秒数)
//   4. 设备立即更新系统时间

#include "demo_bt.h"
#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "bsp_display.h"
#include "bsp_button.h"

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "os/os_mbuf.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <time.h>
#include <sys/time.h>
#include <string.h>

static const char *TAG = "demo_bt";

#define BLE_NAME  "Wolf"
#define SVC_UUID  0xFFE0
#define CHR_UUID  0xFFE1

typedef enum { BLE_ST_OFF, BLE_ST_ADVERTISING, BLE_ST_CONNECTED, BLE_ST_FAILED } ble_st_t;

static ble_st_t s_ble_st = BLE_ST_OFF;
static bool     s_bt_time_synced = false;
static bool     s_ble_inited = false;
static bool     s_base_inited = false;
static uint32_t s_last_sync_epoch = 0;
// 失败诊断:记录失败阶段与错误码,便于在状态页显示
static char s_bt_err[64] = "";

// UI
static lv_obj_t *s_scr;
static lv_obj_t *s_ble_line;
static lv_obj_t *s_ble_detail;
static lv_obj_t *s_time_line;
static lv_obj_t *s_hint;
static lv_obj_t *s_err_line;
static esp_timer_handle_t s_timer;

// ── 共享基础初始化(WiFi 和 BT 模块共用,只执行一次)──────────────
// 注意:这个函数与 demo_wifi.c 中的 base_init 是相同逻辑
// 但因为两个文件分别编译,各自有自己的 static s_base_inited
// 实际上 esp_netif_init() 和 esp_event_loop_create_default() 内部有重复调用保护
static void base_init(void) {
    if (s_base_inited) return;
    s_base_inited = true;

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 擦除重建");
        nvs_flash_erase();
        nvs_flash_init();
    }

    esp_netif_init();
    esp_event_loop_create_default();

    setenv("TZ", "CST-8", 1);
    tzset();

    ESP_LOGI(TAG, "基础初始化完成");
}

// ── GATT 服务定义 ─────────────────────────────────────────────────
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
            s_last_sync_epoch = epoch;
            ESP_LOGI(TAG, "BLE 时间同步: epoch=%u", (unsigned)epoch);
        }
    }
    return 0;
}

static struct ble_gatt_chr_def s_chrs[] = {
    { .uuid = &s_chr_uuid.u, .access_cb = gatt_access, .flags = BLE_GATT_CHR_F_WRITE },
    { .uuid = NULL }
};

static const struct ble_gatt_svc_def gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = s_chrs,
    },
    { .uuid = NULL }
};

// ── BLE GAP 事件 ──────────────────────────────────────────────────
static int gap_event(struct ble_gap_event *ev, void *arg) {
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_ble_st = BLE_ST_CONNECTED;
            ESP_LOGI(TAG, "BLE 已连接");
        } else {
            ESP_LOGW(TAG, "BLE 连接失败 status=%d", ev->connect.status);
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "BLE 断开,重新广播");
        s_ble_st = BLE_ST_ADVERTISING;
        break;
    }
    return 0;
}

static void start_advertising(void) {
    struct ble_hs_adv_fields f;
    memset(&f, 0, sizeof(f));
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;

    // 通告服务 UUID(FFE0),nRF Connect / LightBlue 等工具可直接按服务过滤到本设备,
    // 提高可发现性
    f.uuids16 = &s_svc_uuid;
    f.num_uuids16 = 1;

    const char *name = ble_svc_gap_device_name();
    f.name = (uint8_t *)name;
    f.name_len = strlen(name);
    f.name_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&f);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_set_fields rc=%d", rc);
        snprintf(s_bt_err, sizeof(s_bt_err), "adv_set_fields rc=%d", rc);
        s_ble_st = BLE_ST_FAILED;
        return;
    }

    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof(p));
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    // 广播间隔单位 0.625ms。BLE 4.x 规范规定非定向可连接广播的最小间隔为 20ms(参数值>=0x20)。
    // 之前的 0x18(=15ms)低于规范下限,会导致部分手机蓝牙扫描器无法正常解析/过滤广播包,
    // 出现"状态 Advertising 但手机搜不到"的现象。改为规范内的较快间隔:20ms~40ms,
    // 既能被手机稳定发现,又足够快。
    p.itvl_min = 0x20;   // 32 * 0.625ms = 20ms (规范最小值)
    p.itvl_max = 0x40;   // 64 * 0.625ms = 40ms

    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc == 0) {
        s_ble_st = BLE_ST_ADVERTISING;
        s_bt_err[0] = '\0';
        ESP_LOGI(TAG, "BLE 开始广播: %s", name);
    } else {
        ESP_LOGE(TAG, "adv_start rc=%d", rc);
        snprintf(s_bt_err, sizeof(s_bt_err), "adv_start rc=%d", rc);
        s_ble_st = BLE_ST_FAILED;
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

// ── BLE 初始化(软错误处理,所有失败只记录日志不 panic)──────────
static void ble_start(void) {
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init 失败: %s", esp_err_to_name(err));
        snprintf(s_bt_err, sizeof(s_bt_err), "nimble_port_init %s", esp_err_to_name(err));
        s_ble_st = BLE_ST_FAILED;
        return;
    }

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;

    ble_svc_gap_init();
    ble_svc_gatt_init();

    // 重要:必须把设备名设置放到 ble_svc_gap_init() 之后!
    // ESP-IDF 默认开启 BLE_STATIC_TO_DYNAMIC,此时 ble_svc_gap_init()
    // 内部会调用 ble_svc_gap_init_name() 把设备名重置回 NimBLE 默认值 "nimble"。
    // 若在 init 之前设置名字,最终广播出去的名字会是 "nimble" 而非 "Wolf"。
    ble_svc_gap_device_name_set(BLE_NAME);

    int rc = ble_gatts_count_cfg(gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_count_cfg rc=%d", rc);
        s_ble_st = BLE_ST_FAILED;
        return;
    }
    rc = ble_gatts_add_svcs(gatt_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gatts_add_svcs rc=%d", rc);
        s_ble_st = BLE_ST_FAILED;
        return;
    }

    nimble_port_freertos_init(nimble_task);
    s_ble_inited = true;
    ESP_LOGI(TAG, "BLE 已启动,广播: %s", BLE_NAME);
}

// ── 异步初始化任务 ────────────────────────────────────────────────
static void ble_init_task(void *arg) {
    (void)arg;
    base_init();
    ble_start();
    vTaskDelete(NULL);
}

// ── 状态显示页 ────────────────────────────────────────────────────
static void status_timer_cb(void *arg) {
    (void)arg;
    if (!s_scr || !bsp_lvgl_lock(100)) return;

    const char *bs;
    switch (s_ble_st) {
    case BLE_ST_OFF:         bs = "Off"; break;
    case BLE_ST_ADVERTISING: bs = "Advertising"; break;
    case BLE_ST_CONNECTED:   bs = "Connected"; break;
    case BLE_ST_FAILED:      bs = "Failed"; break;
    default:                 bs = "?";
    }
    lv_label_set_text_fmt(s_ble_line, "BT: %s", bs);
    lv_label_set_text(s_ble_detail, "Name: " BLE_NAME);

    // 失败时显示具体错误信息(辅助定位)
    if (s_ble_st == BLE_ST_FAILED && s_bt_err[0]) {
        lv_obj_remove_flag(s_err_line, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_err_line, s_bt_err);
    } else if (s_err_line) {
        lv_obj_add_flag(s_err_line, LV_OBJ_FLAG_HIDDEN);
    }

    if (s_bt_time_synced) {
        lv_label_set_text_fmt(s_time_line, "Synced: %u", (unsigned)s_last_sync_epoch);
    } else {
        time_t now = time(NULL);
        struct tm t;
        localtime_r(&now, &t);
        lv_label_set_text_fmt(s_time_line, "%04d-%02d-%02d %02d:%02d",
                              t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                              t.tm_hour, t.tm_min);
    }

    bsp_lvgl_unlock();
}

void demo_bt_enter(void) {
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
    lv_label_set_text(title, "Bluetooth");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    s_ble_line = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_ble_line, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_ble_line, lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_ble_line, LV_ALIGN_TOP_LEFT, 12, 50);

    s_ble_detail = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_ble_detail, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_ble_detail, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_ble_detail, LV_ALIGN_TOP_LEFT, 12, 72);

    s_time_line = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_time_line, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_time_line, lv_color_hex(0x00FF88), 0);
    lv_obj_align(s_time_line, LV_ALIGN_TOP_LEFT, 12, 110);

    s_err_line = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_err_line, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_err_line, lv_color_hex(0xFF6666), 0);
    lv_label_set_long_mode(s_err_line, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_err_line, 216);
    lv_obj_align(s_err_line, LV_ALIGN_TOP_LEFT, 12, 135);
    lv_obj_add_flag(s_err_line, LV_OBJ_FLAG_HIDDEN);

    s_hint = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_hint, lv_color_hex(0x88CCFF), 0);
    lv_label_set_text(s_hint, "Long OK: back");
    lv_obj_align(s_hint, LV_ALIGN_BOTTOM_MID, 0, -10);

    // 异步初始化 BLE(不阻塞 LVGL 线程)
    if (!s_ble_inited) {
        xTaskCreate(ble_init_task, "ble_init", 4096, NULL, 5, NULL);
    }

    const esp_timer_create_args_t timer_args = {
        .callback = status_timer_cb,
        .name = "bt_status",
    };
    esp_timer_create(&timer_args, &s_timer);
    esp_timer_start_periodic(s_timer, 2000000);

    status_timer_cb(NULL);
    lv_screen_load(s_scr);
}

void demo_bt_exit(void) {
    if (s_timer) {
        esp_timer_stop(s_timer);
        esp_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_scr) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    // BLE 仍在后台广播(保持可连接)
}

void demo_bt_key(bsp_btn_t btn, bsp_btn_ev_t ev) {
    (void)btn;
    (void)ev;
}
