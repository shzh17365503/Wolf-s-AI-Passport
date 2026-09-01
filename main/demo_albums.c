// main/demo_albums.c —— 相册演示页(照搬 folotoy_gallery 的相框 + SoftAP + 后台)
//
// 进入此页:在独立任务里初始化 相册存储(photo_store, FAT) → 音频 → app 事件循环,
// 并拉起参考项目的 SoftAP 热点 + HTTP 后台(wifi_http)。手机连上热点后访问
// http://192.168.4.1 上传/删除照片、浏览后台页面,逻辑与 folotoy_gallery 完全一致。
// 相册所有界面(引导/浏览/设置/删除确认/音乐/轮播/息屏)都由 app.c 的原始帧缓冲渲染。
//
// 注意:相册用原始帧缓冲直接驱动 LCD 面板,而此时 LVGL 后台也在刷新同一个面板,
// 会与该页互相争抢 SPI/面板并卡死 LVGL(其 mutex 被占用导致 main 的按键回调
// bsp_lvgl_lock 超时 → 所有按键失灵)。因此进入相册时先 lvgl_port_stop() 暂停
// LVGL 刷新,独占面板,退出相册时再 lvgl_port_resume() 恢复。
//
// 按键:无照片(引导页)时 上/下 移动光标、短按 OK 进入设置,长按 OK 返回首页
// (main 拦截);有照片时 上/下 切照片,OK 轮播开关,长按 上 进设置,长按 下 删除
// 确认,双击 OK/上/下 控制音乐播放。
//
// 说明:热点 + HTTP 后台在本页首次进入时启动一次并保持;退出本页只停止 app 事件
// 循环任务(释放原始帧缓冲渲染),不关闭已连手机的后台上传。

#include "demo_albums.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "photo_store.h"
#include "audio_catalog.h"
#include "audio_config.h"
#include "audio_player.h"
#include "wifi_http.h"
#include "frame.h"

/* app.c 提供的封装接口(未使用 bsp_button 回调,由本页转发按键) */
void app_init(void);
void app_boot_screen(void);
void app_run(void);
void app_post_button(bsp_btn_t btn, bsp_btn_ev_t ev);
void app_request_exit(void);

static const char *TAG = "albums";

#define APF_TASK_STACK 16384

static bool        s_sys_ready = false;  /* 存储/音频/WiFi 已初始化(仅需一次) */
static TaskHandle_t s_task = NULL;

/* ── 相册退出后的安全重启(5 秒宽限)──────────────────────────────────────
 * 相册常驻的 WiFi 热点/音频/FAT 占用 ESP32-C3 大量稀缺堆内存;退出相册后若保留
 * 这些常驻子系统,后续游戏(如打飞机/反弹球)可能因画布 180x240x2≈84KB 分配失败
 * 而黑屏/死机。手动逐项回收(esp_wifi_deinit/卸载FAT/停播放器)不可靠且易与后台
 * 冲突。因此在退出相册时启动 5 秒倒计时:若期间用户又进入相册,则取消;满 5 秒仍
 * 未返回,则整机重启(esp_restart)。系统级重启会彻底还原全部资源与全局状态,比
 * 逐个手动释放更干净,确保回到桌面后再进任何游戏/应用画面都正常。 */
#define ALBUMS_RESTART_DELAY_US (5000000LL)   /* 5 秒 */
static int64_t        s_restart_deadline = 0;   /* 0=无待重启;>0=截亥时刻(esp_timer) */
static TaskHandle_t   s_rt_task = NULL;

static void albums_restart_task(void *arg)
{
    (void)arg;
    for (;;) {
        int64_t deadline = s_restart_deadline;
        if (deadline == 0) break;                       /* 已被新进入取消 */
        if (esp_timer_get_time() >= deadline) break;    /* 宽限期满 */
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (s_restart_deadline != 0)
        esp_restart();   /* 整机重启,彻底释放相册常驻资源,还原全局状态 */
    s_restart_deadline = 0;
    s_rt_task = NULL;
    vTaskDelete(NULL);
}

static void albums_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "albums_task start highwater=%u freeheap=%u",
             (unsigned)uxTaskGetStackHighWaterMark(NULL),
             (unsigned)esp_get_free_heap_size());

    /* 尽早分配条带缓冲(此时堆最空闲 173KB):40KB 几乎必定成功,再进入 WiFi 初始化 */
    if (frame_alloc() != ESP_OK) {
        ESP_LOGE(TAG, "frame alloc fail freeheap=%u", (unsigned)esp_get_free_heap_size());
        s_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    /* 相册独占原始帧缓冲渲染 LCD:暂停 LVGL 后台刷新,避免争抢 SPI/面板导致
     * LVGL 卡死而让 main 的按键回调(bsp_lvgl_lock)超时。 */
    lvgl_port_stop();

    /* 系统级初始化仅做一次:相册存储 + 音频 + 热点后台 */
    if (!s_sys_ready) {
        s_sys_ready = true;
        if (photo_store_init() != ESP_OK)
            ESP_LOGE(TAG, "photo_store init fail");
        if (audio_catalog_init() != ESP_OK)
            ESP_LOGW(TAG, "audio catalog unavailable");
        audio_config_t audio_cfg;
        if (audio_config_load(&audio_cfg) != ESP_OK)
            ESP_LOGW(TAG, "audio config default");
        audio_config_clamp(&audio_cfg, audio_catalog_count());
        audio_config_save(&audio_cfg);
        if (audio_player_init() != ESP_OK) {
            ESP_LOGW(TAG, "audio player unavailable");
        } else {
            audio_player_command(&(audio_player_cmd_t){ .type = AUDIO_PLAYER_CMD_SET_VOLUME, .volume = audio_cfg.volume });
            audio_player_command(&(audio_player_cmd_t){ .type = AUDIO_PLAYER_CMD_SET_MODE, .mode = audio_cfg.mode });
            if (audio_cfg.current_index >= 0)
                audio_player_command(&(audio_player_cmd_t){ .type = AUDIO_PLAYER_CMD_SET_TRACK, .index = audio_cfg.current_index });
        }
        if (wifi_http_start() != ESP_OK)
            ESP_LOGW(TAG, "wifi hotspot start fail");
    }

    /* 每次进入相册,重建 app 状态并运行事件循环 */
    app_init();
    ESP_LOGI(TAG, "hotspot ready: %s @ http://192.168.4.1", g_ssid);
    app_boot_screen();
    app_run();   /* 阻塞直到 app_request_exit() */
    frame_free();   /* 退出相册,归还 40KB 堆内存 */

    /* 恢复 LVGL 后台刷新,回到首页后由 main 的 force_whole_redraw() 强制整屏重绘,
     * 抹平面板上残留的相册画面。此处不要再调用 lv_obj_invalidate/lv_refr_now:
     * 相册直接写屏绕过 LVGL,第二次进出相册时 lvgl 状态紊乱,该处会死锁自旋,
     * 导致 task_wdt 触发、IDLE 被饿死而整机假死,且阻塞下方重启任务的创建。 */
    lvgl_port_resume();

    ESP_LOGI(TAG, "albums_task exit highwater=%u freeheap=%u",
             (unsigned)uxTaskGetStackHighWaterMark(NULL),
             (unsigned)esp_get_free_heap_size());

    /* 安排 5 秒倒计时重启相册常驻资源(WiFi/音频/FAT)由系统重启统一还原;
     * 期间再进入相册则取消。 */
    s_restart_deadline = esp_timer_get_time() + ALBUMS_RESTART_DELAY_US;
    if (!s_rt_task)
        xTaskCreate(albums_restart_task, "albums_rt", APF_TASK_STACK, NULL, 3, &s_rt_task);

    s_task = NULL;
    vTaskDelete(NULL);
}

void demo_albums_enter(void)
{
    if (s_task) return;   /* 已运行中,防重入 */

    /* 取消待执行中的倒计时重启(5 秒宽限期内再次进入相册) */
    s_restart_deadline = 0;
    /* 若重启任务刚好在收尾(宽限期已被改写,它即将自删),等待其结束,避免与新初始化抢占同一批子模块 */
    while (s_rt_task) vTaskDelay(pdMS_TO_TICKS(10));

    xTaskCreate(albums_task, "albums", APF_TASK_STACK, NULL, 5, &s_task);
}

void demo_albums_exit(void)
{
    if (!s_task) return;
    app_request_exit();   /* 让 app_run 返回,任务自行退出;热点/后台保持 */
}

void demo_albums_key(bsp_btn_t btn, bsp_btn_ev_t ev)
{
    if (!s_task) return;
    ESP_LOGI(TAG, "demo_albums_key btn=%d ev=%d", (int)btn, (int)ev);
    app_post_button(btn, ev);   /* 直接转发给 app 事件循环 */
}