// main/app.c —— 相框事件循环：引导/显示/设置菜单/删除确认/轮播/息屏（整帧单次刷屏）
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "bsp_display.h"
#include "bsp_button.h"
#include "bsp_battery.h"
#include "frame.h"
#include "photo_store.h"
#include "album.h"
#include "settings.h"
#include "nav.h"
#include "ui.h"
#include "text.h"
#include "text_font.h"
#include "screen_ui.h"
#include "image.h"
#include "wifi_http.h"
#include "audio_config.h"
#include "audio_catalog.h"
#include "audio_player.h"
#include "music_controls.h"

uint16_t *g_band;    /* 分带缓冲 40KB:仅在相册运行时堆分配 */
int g_band_top;      /* 当前条带绝对起始行 */

esp_err_t frame_alloc(void)
{
    if (g_band) return ESP_OK;          /* 已分配,重复进入时复用 */
    g_band = (uint16_t *)calloc(AFC_BAND_PIXELS, sizeof(uint16_t));
    return g_band ? ESP_OK : ESP_ERR_NO_MEM;
}

void frame_free(void)
{
    free(g_band);
    g_band = NULL;
}

void band_begin(int band_index)
{
    g_band_top = band_index * AFC_BAND_H;
}

extern char g_ssid[32];

typedef enum {
    EV_UP, EV_DOWN, EV_OK, EV_UP_LONG, EV_DOWN_LONG, EV_OK_LONG,
    EV_UP_DOUBLE, EV_DOWN_DOUBLE, EV_OK_DOUBLE
} app_ev_t;
typedef enum { MODE_GUIDE, MODE_SHOW, MODE_SETTINGS, MODE_CONFIRM, MODE_MUSIC } app_mode_t;

static QueueHandle_t s_evq;
static album_t s_album;
static settings_state_t s_settings;
static app_mode_t s_mode = MODE_SHOW;
static int s_guide_sel = 0;   /* 引导页光标:当前选中菜单项索引(仅"设置") */
static int64_t s_notice_until = 0;   /* 提示横幅的显示截止时间(微秒)，0 表示无提示 */
static uint32_t s_display_generation;
static bool s_screen_awake = true;
static bool s_music_command_failed;
static bool s_exit = false;            /* demo 退出请求:置位后 app_run 返回 */

static const char *ROT_NAMES[AFC_ROTATE_COUNT] = {"5S", "10S", "15S", "30S", "1M", "5M", "15M"};
static const char *SLP_NAMES[AFC_SLEEP_COUNT]  = {"OFF", "15S", "30S", "1M", "5M", "15M", "30M"};
static const char *MUSIC_MODE_NAMES[] = {"LOOP", "ONE", "RAND"};
enum {
    C_BG      = 0x1082,
    C_PANEL   = 0x2124,
    C_MUTED   = 0xAD55,
    C_TEXT    = 0xFFFF,
    C_DANGER  = 0xF986,
};

/* ---- 分带渲染原语:所有绘制都相对当前条带 g_band_top 裁剪/偏移 ---- */
void band_pixel(int x, int y, uint16_t c)
{
    if (x < 0 || x >= AFC_LCD_W) return;
    if (y < g_band_top || y >= g_band_top + AFC_BAND_H) return;
    g_band[(y - g_band_top) * AFC_LCD_W + x] = c;
}

void band_fill(int x0, int y0, int x1, int y1, uint16_t c)
{
    int yl = y0 < g_band_top ? g_band_top : y0;
    int yh = y1 > g_band_top + AFC_BAND_H ? g_band_top + AFC_BAND_H : y1;
    if (yl < 0) yl = 0;
    if (yh > AFC_LCD_H) yh = AFC_LCD_H;
    if (x0 < 0) x0 = 0;
    if (x1 > AFC_LCD_W) x1 = AFC_LCD_W;
    for (int y = yl; y < yh; y++)
        for (int x = x0; x < x1; x++)
            g_band[(y - g_band_top) * AFC_LCD_W + x] = c;
}

void band_clear(uint16_t c)
{
    for (int i = 0; i < AFC_BAND_PIXELS; i++) g_band[i] = c;
}

void band_text(int x, int y, const char *s, uint16_t fg)
{
    /* text_draw 逐像素裁剪:传相对当前条带的 y 与条带高度即可,跨带文本自动分段 */
    text_draw(g_band, AFC_LCD_W, AFC_BAND_H, x, y - g_band_top, s, fg, 0x0000);
}

void band_center(int y, const char *s, uint16_t fg)
{
    int w = text_width(s);
    int x = (AFC_LCD_W - w) / 2;
    if (x < 0) x = 0;
    band_text(x, y, s, fg);
}

void band_flush(void)
{
    esp_lcd_panel_draw_bitmap(bsp_display_panel(), 0, g_band_top,
                              AFC_LCD_W, g_band_top + AFC_BAND_H, g_band);
    /* draw_bitmap 为异步 DMA 传输,返回后 DMA 仍在读取 g_band。发送 ST7789
     * NOP(0x00)指令:esp_lcd_panel_io_tx_param 会阻塞等待所有排队的分带颜色
     * 传输完成后再发命令,确保复用 g_band 不会覆盖正在传输的数据。 */
    esp_lcd_panel_io_tx_param(bsp_display_io(), 0x00, NULL, 0);
}

static void render_guide(void)
{
    for (int b = 0; b < AFC_BAND_COUNT; b++) {
        band_begin(b);
        screen_ui_render_guide(g_ssid, s_guide_sel == 0);
        band_flush();
    }
}

static void render_media_error(void)
{
    for (int b = 0; b < AFC_BAND_COUNT; b++) {
        band_begin(b);
        band_clear(C_BG);
        band_center(132, "MEDIA ERROR", C_DANGER);
        band_center(164, "DELETE RETRY", C_MUTED);
        band_flush();
    }
}

/* 内存受限下不支持 FGA 动画(需要整帧 150KB 缓冲),自动跳到最近的静态照片 */
static bool show_skip_animations(void)
{
    media_info_t info;
    for (uint32_t guard = 0; guard < (uint32_t)s_album.count; guard++) {
        if (photo_store_get_info((uint32_t)s_album.current, &info) &&
            info.type == MEDIA_PHOTO)
            return true;
        album_handle(&s_album, ALBUM_EV_NEXT);   /* 非照片项则继续往下走 */
    }
    return false;
}

static void show_current_internal(bool reset_retry)
{
    (void)reset_retry;
    s_display_generation = photo_store_generation();
    if (s_album.count <= 0 || s_album.current < 0) {
        s_mode = MODE_GUIDE;
        s_guide_sel = 0;
        render_guide();
        return;
    }

    if (!show_skip_animations()) {
        s_mode = MODE_GUIDE;
        s_guide_sel = 0;
        render_guide();
        return;
    }

    media_info_t info;
    uint32_t generation;
    if (!photo_store_item_snapshot((uint32_t)s_album.current, &info, &generation)) {
        uint32_t count = photo_store_count();
        ESP_LOGE("app", "media snapshot failed at %d", (int)s_album.current);
        album_set_count(&s_album, (int32_t)count);
        s_display_generation = photo_store_generation();
        if (count == 0) { s_mode = MODE_GUIDE; s_guide_sel = 0; render_guide(); }
        else render_media_error();
        return;
    }
    s_display_generation = generation;

    esp_err_t err = image_show(bsp_display_panel(), (uint32_t)s_album.current);
    if (err != ESP_OK) {
        ESP_LOGE("app", "photo open failed at %d: %s", (int)s_album.current,
                 esp_err_to_name(err));
        render_media_error();
    }
}

static void show_current(void)
{
    show_current_internal(true);
}

/* 在照片上叠加一条底部提示横幅，短暂显示后自动消失 */
static void show_rotate_notice(void)
{
    show_current();
    const afc_config_t *cfg = photo_store_config();
    for (int b = 0; b < AFC_BAND_COUNT; b++) {
        band_begin(b);
        screen_ui_render_notice(s_album.rotating, ROT_NAMES[cfg->rotate]);
        band_flush();
    }
    s_notice_until = esp_timer_get_time() + 1800000;
}

static uint32_t storage_percent(void)
{
    uint32_t total = 0, free = 0;
    if (photo_store_space(&total, &free) != ESP_OK || total == 0) return 0;
    if (free > total) free = total;
    uint64_t used = (uint64_t)(total - free) * 100u + total / 2u;
    uint32_t percent = (uint32_t)(used / total);
    return percent > 100 ? 100 : percent;
}

static void render_settings(void)
{
    const afc_config_t *cfg = photo_store_config();
    screen_ui_settings_t view = {
        .selected = settings_item(&s_settings),
        .editing = settings_editing(&s_settings),
        .about_open = settings_about_open(&s_settings),
        .battery_percent = bsp_battery_soc_est(),
        .brightness = cfg->brightness,
        .sleep_name = SLP_NAMES[cfg->sleep],
        .rotate_name = ROT_NAMES[cfg->rotate],
        .storage_percent = storage_percent(),
        .music_volume = audio_config_get()->volume,
        .music_mode_name = MUSIC_MODE_NAMES[audio_config_get()->mode],
        .music_screen_off = audio_config_get()->screen_off_play,
    };
    for (int b = 0; b < AFC_BAND_COUNT; b++) {
        band_begin(b);
        screen_ui_render_settings(&view);
        band_flush();
    }
}

static void render_music(void)
{
    audio_player_state_t state = audio_player_state();
    uint32_t count = audio_catalog_count();
    const char *mode_name = "LOOP";
    if ((unsigned)state.mode < sizeof(MUSIC_MODE_NAMES) / sizeof(MUSIC_MODE_NAMES[0]))
        mode_name = MUSIC_MODE_NAMES[state.mode];
    screen_ui_music_t view = {
        .playing = state.playing,
        .current_index = state.current_index,
        .track_count = count,
        .volume = state.volume,
        .mode_name = mode_name,
        .error = s_music_command_failed || state.error[0] != '\0',
    };
    for (int b = 0; b < AFC_BAND_COUNT; b++) {
        band_begin(b);
        screen_ui_render_music(&view);
        band_flush();
    }
}

static void handle_music_control(music_controls_event_t event)
{
    music_controls_command_t command = music_controls_handle(event);
    if (command == MUSIC_CONTROLS_CMD_EXIT) {
        s_mode = MODE_SHOW;
        show_current();
        return;
    }

    audio_player_cmd_type_t type;
    if (command == MUSIC_CONTROLS_CMD_PREV) type = AUDIO_PLAYER_CMD_PREV;
    else if (command == MUSIC_CONTROLS_CMD_NEXT) type = AUDIO_PLAYER_CMD_NEXT;
    else if (command == MUSIC_CONTROLS_CMD_TOGGLE) type = AUDIO_PLAYER_CMD_TOGGLE;
    else return;
    s_music_command_failed = audio_player_command(
        &(audio_player_cmd_t){ .type = type }) != ESP_OK;
    render_music();
}

static void render_confirm(void)
{
    for (int b = 0; b < AFC_BAND_COUNT; b++) {
        band_begin(b);
        band_clear(C_BG);
        band_fill(18, 92, AFC_LCD_W - 18, 202, C_PANEL);
        band_center(112, "删除照片", C_DANGER);
        band_center(146, "OK确认", C_TEXT);
        band_center(172, "DOWN取消", C_MUTED);
        band_flush();
    }
}

static void change_value(int32_t delta)
{
    afc_config_t *cfg = (afc_config_t *)photo_store_config();
    settings_item_t it = settings_item(&s_settings);
    if (it == SETTINGS_BRIGHTNESS) {
        int32_t v = (int32_t)cfg->brightness + delta * AFC_BRIGHTNESS_STEP;
        if (v < AFC_BRIGHTNESS_MIN) v = AFC_BRIGHTNESS_MIN;
        if (v > AFC_BRIGHTNESS_MAX) v = AFC_BRIGHTNESS_MAX;
        cfg->brightness = (uint8_t)v;
        bsp_display_backlight(cfg->brightness);
    } else if (it == SETTINGS_SLEEP) {
        cfg->sleep = (afc_sleep_t)nav_cycle(cfg->sleep, 0, AFC_SLEEP_COUNT - 1, delta);
    } else if (it == SETTINGS_ROTATE) {
        cfg->rotate = (afc_rotate_t)nav_cycle(cfg->rotate, 0, AFC_ROTATE_COUNT - 1, delta);
    } else if (it == SETTINGS_AUDIO_VOLUME) {
        audio_config_t audio = *audio_config_get();
        int32_t v = (int32_t)audio.volume + delta * 5;
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        audio.volume = (uint8_t)v;
        audio_config_save(&audio);
        audio_player_command(&(audio_player_cmd_t){ .type = AUDIO_PLAYER_CMD_SET_VOLUME, .volume = audio.volume });
        return;
    } else if (it == SETTINGS_AUDIO_MODE) {
        audio_config_t audio = *audio_config_get();
        audio.mode = (audio_mode_t)nav_cycle(audio.mode, AUDIO_MODE_LOOP, AUDIO_MODE_RANDOM, delta);
        audio_config_save(&audio);
        audio_player_command(&(audio_player_cmd_t){ .type = AUDIO_PLAYER_CMD_SET_MODE, .mode = audio.mode });
        return;
    } else if (it == SETTINGS_AUDIO_SCREEN_OFF) {
        audio_config_t audio = *audio_config_get();
        audio.screen_off_play = !audio.screen_off_play;
        audio_config_save(&audio);
        return;
    }
    photo_store_set_config(cfg);
}

static void on_key(bsp_btn_t btn, bsp_btn_ev_t ev, void *user)
{
    (void)user;
    app_ev_t e;
    if (ev == BSP_BTN_CLICK) {
        if (btn == BSP_BTN_UP) e = EV_UP;
        else if (btn == BSP_BTN_DOWN) e = EV_DOWN;
        else if (btn == BSP_BTN_OK) e = EV_OK;
        else return;
    } else if (ev == BSP_BTN_LONG) {
        if (btn == BSP_BTN_UP) e = EV_UP_LONG;
        else if (btn == BSP_BTN_DOWN) e = EV_DOWN_LONG;
        else if (btn == BSP_BTN_OK) e = EV_OK_LONG;
        else return;
    } else if (ev == BSP_BTN_DOUBLE) {
        if (btn == BSP_BTN_UP) e = EV_UP_DOUBLE;
        else if (btn == BSP_BTN_DOWN) e = EV_DOWN_DOUBLE;
        else if (btn == BSP_BTN_OK) e = EV_OK_DOUBLE;
        else return;
    } else {
        return;
    }
    xQueueSend(s_evq, &e, 0);
}

/* demo 封装入口:由 demo_albums_key 把按键转发进来(不复用 bsp_button 回调) */
void app_post_button(bsp_btn_t btn, bsp_btn_ev_t ev)
{
    if (!s_evq) return;
    on_key(btn, ev, NULL);
}

/* demo 退出:置位停止标志,app_run 会在下一次循环迭代时返回 */
void app_request_exit(void)
{
    s_exit = true;
}

void app_init(void)
{
    afc_config_t *cfg = (afc_config_t *)photo_store_config();
    s_mode = MODE_SHOW;
    s_guide_sel = 0;
    s_exit = false;
    settings_init(&s_settings);
    album_init(&s_album, (int32_t)photo_store_count());
    s_display_generation = photo_store_generation();
    s_screen_awake = true;
    s_music_command_failed = false;
    if (s_evq) vQueueDelete(s_evq);   /* 重复进入时重建队列,避免残留旧事件 */
    s_evq = xQueueCreate(8, sizeof(app_ev_t));
    bsp_display_backlight(cfg->brightness);
}

void app_boot_screen(void)
{
    show_current();   /* 在慢速 WiFi 初始化前先刷一屏，避免花屏 */
}

void app_run(void)
{
    show_current();
    int64_t last_key = esp_timer_get_time();
    int64_t last_advance = last_key;

    for (;;) {
        if (s_exit) {                 /* demo 退出请求:结束事件循环 */
            break;
        }
        app_ev_t e;
        if (xQueueReceive(s_evq, &e, pdMS_TO_TICKS(200)) == pdTRUE) {
            last_key = esp_timer_get_time();
            last_advance = last_key;
            bool waking = !s_screen_awake;
            s_screen_awake = true;
            bsp_display_backlight(photo_store_config()->brightness);   /* 唤醒 */
            if (waking) {
                if (s_mode == MODE_SHOW) {
                    s_notice_until = 0;
                    show_current();
                } else if (s_mode == MODE_GUIDE) {
                    render_guide();
                } else if (s_mode == MODE_MUSIC) {
                    render_music();
                }
            }

            switch (s_mode) {
            case MODE_GUIDE:
                /* 引导页:上/下移动光标(目前仅"设置"一项),短按 OK 进入设置,
                 * 长按 OK 返回首页由 main 全局逻辑处理。 */
                if (e == EV_UP) { s_guide_sel = 0; render_guide(); }
                else if (e == EV_DOWN) { s_guide_sel = 0; render_guide(); }
                else if (e == EV_OK) {
                    if (s_guide_sel == 0) {
                        s_mode = MODE_SETTINGS;
                        settings_init(&s_settings);
                        render_settings();
                    }
                }
                break;

            case MODE_SHOW:
                if (e == EV_UP) { album_handle(&s_album, ALBUM_EV_NEXT); show_current(); }
                else if (e == EV_DOWN) { album_handle(&s_album, ALBUM_EV_PREV); show_current(); }
                else if (e == EV_OK) {
                    if (s_album.count > 0) {
                        album_handle(&s_album, ALBUM_EV_TOGGLE_ROTATE);
                        show_rotate_notice();
                    }
                }
                else if (e == EV_UP_LONG) { s_mode = MODE_SETTINGS; settings_init(&s_settings); render_settings(); }
                else if (e == EV_DOWN_LONG) { s_mode = MODE_CONFIRM; render_confirm(); }
                else if (e == EV_OK_DOUBLE) { audio_player_command(&(audio_player_cmd_t){ .type = AUDIO_PLAYER_CMD_TOGGLE }); }
                else if (e == EV_UP_DOUBLE) { audio_player_command(&(audio_player_cmd_t){ .type = AUDIO_PLAYER_CMD_NEXT }); }
                else if (e == EV_DOWN_DOUBLE) { audio_player_command(&(audio_player_cmd_t){ .type = AUDIO_PLAYER_CMD_PREV }); }
                break;

            case MODE_SETTINGS:
                if (settings_editing(&s_settings)) {
                    if (e == EV_UP) { change_value(+1); render_settings(); }
                    else if (e == EV_DOWN) { change_value(-1); render_settings(); }
                    else if (e == EV_OK) { settings_handle(&s_settings, SETTINGS_EV_OK); render_settings(); }
                    else if (e == EV_UP_LONG || e == EV_DOWN_LONG) {
                        settings_handle(&s_settings, SETTINGS_EV_BACK);
                        render_settings();
                    }
                } else {
                    if (e == EV_UP) { settings_handle(&s_settings, SETTINGS_EV_UP); render_settings(); }
                    else if (e == EV_DOWN) { settings_handle(&s_settings, SETTINGS_EV_DOWN); render_settings(); }
                    else if (e == EV_OK) {
                        if (settings_item(&s_settings) == SETTINGS_AUDIO_PLAYER) {
                            s_music_command_failed = false;
                            s_mode = MODE_MUSIC;
                            render_music();
                        }
                        else if (settings_handle(&s_settings, SETTINGS_EV_OK)) { s_mode = MODE_SHOW; show_current(); }
                        else render_settings();
                    }
                    else if (e == EV_UP_LONG || e == EV_DOWN_LONG) {
                        if (settings_about_open(&s_settings)) {
                            settings_handle(&s_settings, SETTINGS_EV_BACK);
                            render_settings();
                        } else {
                            s_mode = MODE_SHOW;
                            show_current();
                        }
                    }
                }
                break;

            case MODE_CONFIRM:
                if (e == EV_OK) {
                    if (s_album.count > 0) {
                        photo_store_delete((uint32_t)s_album.current);
                        album_set_count(&s_album, (int32_t)photo_store_count());
                    }
                    s_mode = MODE_SHOW;
                    show_current();
                } else if (e == EV_DOWN) {
                    s_mode = MODE_SHOW;
                    show_current();
                }
                break;

            case MODE_MUSIC:
                if (e == EV_UP) handle_music_control(MUSIC_CONTROLS_EV_UP);
                else if (e == EV_DOWN) handle_music_control(MUSIC_CONTROLS_EV_DOWN);
                else if (e == EV_OK) handle_music_control(MUSIC_CONTROLS_EV_OK);
                else if (e == EV_UP_LONG)
                    handle_music_control(MUSIC_CONTROLS_EV_BACK);
                break;
            }
            continue;
        }

        /* 无事件：同步照片数量 + 轮播推进 + 息屏（显示/引导模式） */
        if (s_mode == MODE_SHOW || s_mode == MODE_GUIDE) {
            uint32_t cnt = photo_store_count();
            if ((int32_t)cnt != s_album.count) {
                int32_t old_count = s_album.count;
                ESP_LOGI("app", "count changed %d -> %lu", (int)s_album.count, (unsigned long)cnt);
                album_set_count(&s_album, (int32_t)cnt);
                if (old_count <= 0 || (int32_t)cnt < old_count) {
                    s_notice_until = 0;
                    show_current();
                }
            }
            const afc_config_t *cfg = photo_store_config();
            int64_t now = esp_timer_get_time();
            uint32_t generation = photo_store_generation();
            if (generation != s_display_generation) {
                s_notice_until = 0;
                show_current();
            }
            if (s_notice_until && now >= s_notice_until) {
                s_notice_until = 0;
                show_current();
            }
            uint32_t rot_s = afc_rotate_seconds(cfg->rotate);
            if (s_screen_awake && s_album.rotating && rot_s > 0 &&
                now - last_advance >= (int64_t)rot_s * 1000000LL) {
                album_handle(&s_album, ALBUM_EV_TICK);
                show_current();
                last_advance = now;
            }
            uint32_t sleep_s = afc_sleep_seconds(cfg->sleep);
            if (s_screen_awake && sleep_s > 0 &&
                now - last_key >= (int64_t)sleep_s * 1000000LL) {
                if (!audio_config_get()->screen_off_play)
                    audio_player_command(&(audio_player_cmd_t){ .type = AUDIO_PLAYER_CMD_PAUSE });
                s_screen_awake = false;
                bsp_display_backlight(0);   /* 息屏：只关屏幕背光，WiFi 保持开启以便随时连接 */
            }
        } else if (s_mode == MODE_MUSIC) {
            int64_t now = esp_timer_get_time();
            uint32_t sleep_s = afc_sleep_seconds(photo_store_config()->sleep);
            if (music_controls_should_sleep(s_screen_awake, sleep_s, now, last_key)) {
                if (!audio_config_get()->screen_off_play)
                    audio_player_command(&(audio_player_cmd_t){ .type = AUDIO_PLAYER_CMD_PAUSE });
                s_screen_awake = false;
                bsp_display_backlight(0);
                continue;
            }
            if (!s_screen_awake) continue;
            static audio_player_state_t last_state;
            static uint32_t last_count = UINT32_MAX;
            audio_player_state_t state = audio_player_state();
            uint32_t count = audio_catalog_count();
            if (count != last_count || !audio_player_state_equal(&state, &last_state)) {
                last_state = state;
                last_count = count;
                render_music();
            }
        }
    }
}
