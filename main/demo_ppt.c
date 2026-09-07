// main/demo_ppt.c —— PPT Remote(BLE HID 键盘遥控器)
//
// 移植自 https://github.com/YeatsLiao/ai-passport-ppt(main.c + ble_hid.c),
// 蓝牙连接沿用该仓库的 ble_hid.c(Bluedroid + esp_hid)。控制电脑 PPT:
//   上键 短按 → Left Arrow(上一页)
//   下键 短按 → Right Arrow(下一页)
//   OK   短按 → 开始放映(F5 / macOS Cmd+Shift+Return / Keynote Opt+Cmd+P,自动兼容)
//
// 与裸机仓库的差异(因集成进菜单固件):
//   - OK 长按由 main.c 全局拦截用于"返回首页",故此处无法再用它发 Escape;
//     退出放映在电脑上按 ESC 即可,计时器随离开本页/再次进入重置。
//   - 本固件按键回调运行在已持有 LVGL 锁的 on_key 语境,故不再手动加锁;
//     HID 发送(含 120ms 组合键延时)通过队列交给独立工作线程执行,避免卡顿 UI。
//   - 上键长按武装 + 3 秒内下键长按 → 清除 BLE 配对并重启(沿用仓库逻辑)。
#include "demo.h"

#include "ble_hid.h"
#include "bsp_battery.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include <stdio.h>

#define HID_KEY_LEFT_ARROW  0x50
#define HID_KEY_RIGHT_ARROW 0x4F

#define RESET_ARM_WINDOW_MS 3000

static const char *TAG = "ppt";

// ── UI 对象 ───────────────────────────────────────────────────────
static lv_obj_t *s_scr;
static lv_obj_t *s_action_label;   // 当前操作反馈
static lv_obj_t *s_conn_label;     // 连接状态
static lv_obj_t *s_battery_label;  // 电量(右上角)
static lv_obj_t *s_timer_label;    // 演讲计时器
static lv_timer_t *s_status_timer; // 状态刷新(500ms)
static lv_timer_t *s_pres_timer;   // 演讲计时(1000ms)

// ── 演讲计时器状态 ────────────────────────────────────────────────
static bool s_pres_running = false;
static uint32_t s_pres_seconds = 0;
static bool s_ble_inited = false;

// ── 蓝牙配对重置(两步组合:上键长按武装 → 3 秒内下键长按触发)──
static TickType_t s_reset_arm_tick = 0;

// ── HID 动作队列(工作线程异步发送,避免阻塞已加锁的 LVGL 回调)──
typedef enum { ACT_PREV, ACT_NEXT, ACT_START, ACT_RESET_BOND } ppt_act_t;
static QueueHandle_t s_act_q;
static TaskHandle_t s_worker;
static volatile bool s_worker_on;

/* ── 退出后的安全重启(5 秒宽限)──────────────────────────────────────
 * PPT Remote 初始化了 BLE(Bluedroid + 控制器),常驻协议栈占 ESP32-C3 大量稀缺
 * 堆内存;退出后若保留,后续游戏(打飞机/反弹球等)可能因画布 180x240x2≈84KB 分配
 * 失败而黑屏/显示异常。手动逐项回收 BLE 栈不可靠且易与后续初始化冲突。
 * 故套用相册逻辑:退出时启动 5 秒倒计时,期间再进入 PPT Remote 则取消;满 5 秒
 * 仍不返回则整机重启(esp_restart),彻底还原内存与全局状态,保证回到桌面后再进
 * 任何游戏/应用画面都正常。 */
#define PPT_RESTART_DELAY_US (5000000LL)  /* 5 秒 */
static int64_t     s_restart_deadline = 0;  /* 0=无待重启;>0=截止时刻(esp_timer) */
static TaskHandle_t s_rt_task = NULL;

static void ppt_restart_task(void *arg)
{
    (void)arg;
    for (;;) {
        int64_t deadline = s_restart_deadline;
        if (deadline == 0) break;                     /* 已被再次进入取消 */
        if (esp_timer_get_time() >= deadline) break;  /* 宽限期满 */
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (s_restart_deadline != 0)
        esp_restart();   /* 整机重启,彻底释放 BLE 常驻资源,还原全局状态 */
    s_restart_deadline = 0;
    s_rt_task = NULL;
    vTaskDelete(NULL);
}

// ── 状态刷新(500ms,运行在 LVGL 任务)─────────────────────────────
static void status_tick(lv_timer_t *timer)
{
    (void)timer;

    // 用可靠的电量估算:CW2017 原生 SOC 未校准时常报 0 或不可读,
    // soc_est() 在其异常时自动回退到电池电压估算(与首页/牛来一致)。
    int soc = bsp_battery_soc_est();
    if (soc >= 0 && soc <= 100) {
        char buf[16];
        snprintf(buf, sizeof(buf), "BAT %d%%", soc);
        lv_label_set_text(s_battery_label, buf);
    } else {
        lv_label_set_text(s_battery_label, "BAT --");
    }

    if (ble_hid_is_connected()) {
        char peer[20];
        char buf[48];
        if (ble_hid_get_peer_str(peer, sizeof(peer))) {
            snprintf(buf, sizeof(buf), "Connected\n%s", peer);
        } else {
            snprintf(buf, sizeof(buf), "Connected");
        }
        lv_label_set_text(s_conn_label, buf);
        lv_obj_set_style_text_color(s_conn_label, lv_color_hex(0x00FF00), 0);
    } else {
        lv_label_set_text(s_conn_label, "Pair with\nPPT-Remote");
        lv_obj_set_style_text_color(s_conn_label, lv_color_hex(0xFFAA00), 0);
    }
}

// ── 演讲计时(1000ms,运行在 LVGL 任务)────────────────────────────
static void pres_tick(lv_timer_t *timer)
{
    (void)timer;
    if (!s_pres_running) return;

    s_pres_seconds++;
    uint32_t h = s_pres_seconds / 3600;
    uint32_t m = (s_pres_seconds % 3600) / 60;
    uint32_t s = s_pres_seconds % 60;

    char buf[16];
    if (h > 0) {
        snprintf(buf, sizeof(buf), "%02lu:%02lu:%02lu",
                 (unsigned long)h, (unsigned long)m, (unsigned long)s);
    } else {
        snprintf(buf, sizeof(buf), "%02lu:%02lu",
                 (unsigned long)m, (unsigned long)s);
    }
    lv_label_set_text(s_timer_label, buf);
}

static void timer_reset_display(void)
{
    s_pres_seconds = 0;
    lv_label_set_text(s_timer_label, "00:00");
}

static void set_action(const char *txt, uint32_t rgb)
{
    lv_label_set_text(s_action_label, txt);
    lv_obj_set_style_text_color(s_action_label, lv_color_hex(rgb), 0);
}

static void key_queue_send(ppt_act_t a)
{
    if (s_act_q) xQueueSend(s_act_q, &a, 0);
}

// ── HID 发送工作线程(不碰 LVGL)──────────────────────────────────
static void worker_task(void *arg)
{
    (void)arg;
    ppt_act_t a;
    while (s_worker_on) {
        if (xQueueReceive(s_act_q, &a, portMAX_DELAY)) {
            switch (a) {
            case ACT_PREV:  ble_hid_key_press(HID_KEY_LEFT_ARROW);  break;
            case ACT_NEXT:  ble_hid_key_press(HID_KEY_RIGHT_ARROW); break;
            case ACT_START: ble_hid_press_start_slideshow();        break;
            case ACT_RESET_BOND:
                vTaskDelay(pdMS_TO_TICKS(500));        // 留出屏幕刷新时间
                ble_hid_reset_bonding();
                break;
            }
        }
    }
    vTaskDelete(NULL);
}

// ── demo 接口 ─────────────────────────────────────────────────────
void demo_ppt_enter(void)
{
    /* 取消待执行中的倒计时重启(5 秒宽限期内再次进入 PPT Remote) */
    s_restart_deadline = 0;
    /* 若重启任务刚好在收尾,等待其自行退出,避免与下方 BLE 初始化抢占同一批子模块 */
    while (s_rt_task) vTaskDelay(pdMS_TO_TICKS(10));

    // BLE 初始化只做一次(控制器/Bluedroid 全局),后续进入仅重新广播
    if (!s_ble_inited) {
        if (ble_hid_init() != ESP_OK) {
            ESP_LOGE(TAG, "BLE HID init failed");
        } else {
            s_ble_inited = true;
            ESP_LOGI(TAG, "BLE HID ready: pair 'PPT-Remote' in PC Bluetooth");
        }
    } else {
        ble_hid_init(); // 内部守卫:仅重新开启广播
    }

    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 电量(右上角)
    s_battery_label = lv_label_create(s_scr);
    lv_label_set_text(s_battery_label, "BAT --");
    lv_obj_set_style_text_color(s_battery_label, lv_color_hex(0x00CCFF), 0);
    lv_obj_set_style_text_font(s_battery_label, &lv_font_montserrat_14, 0);
    lv_obj_align(s_battery_label, LV_ALIGN_TOP_RIGHT, -8, 8);

    // 标题
    lv_obj_t *title = lv_label_create(s_scr);
    lv_label_set_text(title, "PPT Remote");
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_20, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 19);

    // 顶部图标:放映屏幕(圆角矩形外框)+ 播放三角(表示"开始放映")
    lv_obj_t *icon = lv_obj_create(s_scr);
    lv_obj_set_size(icon, 58, 42);
    lv_obj_set_style_bg_color(icon, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(icon, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(icon, 2, 0);
    lv_obj_set_style_border_color(icon, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_radius(icon, 5, 0);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 48);
    lv_obj_t *tri = lv_label_create(icon);
    lv_label_set_text(tri, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_color(tri, lv_color_hex(0xFFC107), 0);
    lv_obj_set_style_text_font(tri, &lv_font_montserrat_22, 0);
    lv_obj_center(tri);

    // 连接状态
    s_conn_label = lv_label_create(s_scr);
    lv_label_set_text(s_conn_label, "Pair with\nPPT-Remote");
    lv_obj_set_style_text_color(s_conn_label, lv_color_hex(0xFFAA00), 0);
    lv_obj_set_style_text_font(s_conn_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_conn_label, 220);
    lv_obj_set_style_text_align(s_conn_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_conn_label, LV_ALIGN_CENTER, 0, -52);

    // 演讲计时器
    s_timer_label = lv_label_create(s_scr);
    lv_label_set_text(s_timer_label, "00:00");
    lv_obj_set_style_text_color(s_timer_label, lv_color_hex(0x00FFAA), 0);
    lv_obj_set_style_text_font(s_timer_label, &lv_font_montserrat_20, 0);
    lv_obj_set_width(s_timer_label, 220);
    lv_obj_set_style_text_align(s_timer_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_timer_label, LV_ALIGN_CENTER, 0, -10);

    // 操作提示
    lv_obj_t *hint = lv_label_create(s_scr);
    lv_label_set_text(hint, "UP: Prev   DOWN: Next\nOK: Start\nHOLD OK: Home");
    lv_obj_set_style_text_color(hint, lv_color_hex(0x888888), 0);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_width(hint, 220);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 40);

    // 操作反馈
    s_action_label = lv_label_create(s_scr);
    lv_label_set_text(s_action_label, "Ready");
    lv_obj_set_style_text_color(s_action_label, lv_color_hex(0x00FF00), 0);
    lv_obj_set_style_text_font(s_action_label, &lv_font_montserrat_14, 0);
    lv_obj_set_width(s_action_label, 220);
    lv_obj_set_style_text_align(s_action_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_action_label, LV_ALIGN_BOTTOM_MID, 0, -30);

    s_status_timer = lv_timer_create(status_tick, 500, NULL);
    s_pres_timer = lv_timer_create(pres_tick, 1000, NULL);

    lv_screen_load(s_scr);

    // 启动 HID 工作线程
    if (!s_act_q) s_act_q = xQueueCreate(4, sizeof(ppt_act_t));
    s_worker_on = true;
    xTaskCreate(worker_task, "ppt_hid", 2048, NULL, 5, &s_worker);
}

void demo_ppt_exit(void)
{
    // 停用广播(HID 主机仍在,沉默等待再次进入)
    ble_hid_stop();
    s_worker_on = false;
    if (s_worker) {
        // 发一个空动作促使在 portMAX_DELAY 上等队列的线程醒来退出
        ppt_act_t a = ACT_PREV;
        if (s_act_q) xQueueSend(s_act_q, &a, 0);
        vTaskDelay(pdMS_TO_TICKS(100));
        s_worker = NULL;
    }

    if (s_status_timer) { lv_timer_delete(s_status_timer); s_status_timer = NULL; }
    if (s_pres_timer)   { lv_timer_delete(s_pres_timer);   s_pres_timer   = NULL; }
    if (s_scr)          { lv_obj_delete(s_scr);            s_scr          = NULL; }
    s_action_label = s_conn_label = s_battery_label = s_timer_label = NULL;
    s_pres_running = false;
    s_pres_seconds = 0;

    /* 安排 5 秒倒计时重启。BLE 常驻协议栈占大量内存,由系统重启统一回收,
     * 保证后续进入任何游戏/应用画面正常;期间再进入 PPT Remote 则取消。 */
    s_restart_deadline = esp_timer_get_time() + PPT_RESTART_DELAY_US;
    if (!s_rt_task)
        xTaskCreate(ppt_restart_task, "ppt_rt", 4096, NULL, 3, &s_rt_task);
}

void demo_ppt_key(bsp_btn_t btn, bsp_btn_ev_t ev)
{
    // 本回调由 main 的 on_key 在已持有 LVGL 锁的语境调用,不要再加锁
    switch (btn) {
    case BSP_BTN_UP:
        if (ev == BSP_BTN_CLICK) {
            set_action("<< Prev", 0x00FF00);
            key_queue_send(ACT_PREV);
        } else if (ev == BSP_BTN_LONG) {
            s_reset_arm_tick = xTaskGetTickCount();
            set_action("RESET: hold DOWN", 0xFFAA00);
        }
        break;

    case BSP_BTN_DOWN:
        if (ev == BSP_BTN_CLICK) {
            set_action("Next >>", 0x00FF00);
            key_queue_send(ACT_NEXT);
        } else if (ev == BSP_BTN_LONG) {
            if (s_reset_arm_tick != 0 &&
                (xTaskGetTickCount() - s_reset_arm_tick) <= pdMS_TO_TICKS(RESET_ARM_WINDOW_MS)) {
                set_action("RESETTING...", 0xFF4444);
                key_queue_send(ACT_RESET_BOND);
            }
            s_reset_arm_tick = 0;
        }
        break;

    case BSP_BTN_OK:
        s_reset_arm_tick = 0;
        if (ev == BSP_BTN_CLICK) {
            key_queue_send(ACT_START);
            if (!s_pres_running) {
                s_pres_running = true;
                s_pres_seconds = 0;
                timer_reset_display();
            }
            set_action("START", 0x00FF00);
        }
        // OK 长按已被 main 全局拦截用于返回首页,此处收不到
        break;
    }
}