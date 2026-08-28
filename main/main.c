// main/main.c —— Wolf.Shi: 新首页(时间/电量/Token/双卡片) + 二级菜单。
//
// 按键语义(全局统一):
//   上/下 短按   首页=切换选中项;菜单中=移动选中项;演示页中=该页自定义
//   确定  短按   首页=进入选中项;菜单中=进入选中项;演示页中=该页自定义
//   确定  长按   演示页中=返回首页;二级菜单中=返回首页
#include "bsp_i2c.h"
#include "bsp_display.h"
#include "bsp_button.h"
#include "bsp_audio.h"
#include "bsp_battery.h"
#include "bsp_pins.h"
#include "demo.h"
#include "ui_pixel.h"
#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/rtc_io.h"
#include <time.h>
#include <sys/time.h>

static const char *TAG = "main";

// ── 演示页注册表 ──────────────────────────────────────────────────
static const demo_entry_t DEMOS[] = {
    { "Display", demo_display_enter, demo_display_exit, demo_display_key },
    { "Button",  demo_button_enter,  demo_button_exit,  demo_button_key  },
    { "Audio",   demo_audio_enter,   demo_audio_exit,   demo_audio_key   },
    { "Battery", demo_battery_enter, demo_battery_exit, demo_battery_key },
    { "Shooter", demo_shooter_enter, demo_shooter_exit, demo_shooter_key },
    { "Set Time", demo_settime_enter, demo_settime_exit, demo_settime_key },
    { "WiFi",    demo_wifi_enter,    demo_wifi_exit,    demo_wifi_key    },
    { "BT",      demo_bt_enter,      demo_bt_exit,      demo_bt_key      },
    { "Niu Lai", demo_niulai_enter, demo_niulai_exit, demo_niulai_key },
    { "RetireCalc", demo_retire_calc_enter, demo_retire_calc_exit, demo_retire_calc_key },
    { "Breakout", demo_breakout_enter, demo_breakout_exit, demo_breakout_key },
};
#define DEMO_COUNT (sizeof(DEMOS) / sizeof(DEMOS[0]))
static bool s_ok[DEMO_COUNT];

// ── 二级菜单分组 ──────────────────────────────────────────────────
static const int SETTINGS_IDX[] = {0, 1, 2, 3, 5, 6, 7};
static const int GAMES_IDX[]    = {4, 8, 9, 10};
#define SETTINGS_COUNT ((int)(sizeof(SETTINGS_IDX) / sizeof(SETTINGS_IDX[0])))
#define GAMES_COUNT    ((int)(sizeof(GAMES_IDX) / sizeof(GAMES_IDX[0])))

// 首页双卡片:左下=GAMES,右下=SETTINGS
typedef enum { HOME_GAMES = 0, HOME_SETTINGS } home_sel_t;

// ── 首页 UI 元素 ──────────────────────────────────────────────────
// 马卡龙配色(柔和粉彩,配深色底保证可读)
#define MC_MINT   0x8FE8C8   // 薄荷绿
#define MC_LAV    0xC7B8EA   // 淡紫
#define MC_PEACH  0xFFC7A5   // 蜜桃
#define MC_CREAM  0xFFF5D1   // 奶油
#define MC_PINK   0xFFC1CC   // 樱粉

static lv_obj_t *s_home_scr;
static lv_obj_t *s_time_label;
static lv_obj_t *s_weekday_label;
static lv_obj_t *s_batt_label;
static lv_obj_t *s_logo_label;      // 名字 Wolf.Shi(右侧)
static lv_obj_t *s_homepage_label;  // HomePage(名字下方)
static lv_obj_t *s_avatar;          // 卡通头像(左侧)
static lv_obj_t *s_cards[2];      // GAMES / SETTINGS
static lv_obj_t *s_card_rows[2];  // 卡片文字
static lv_obj_t *s_card_icons[2]; // 卡片图标
static home_sel_t s_home_sel = HOME_GAMES;

// ── 二级菜单状态 ──────────────────────────────────────────────────
typedef enum { LVL_HOME, LVL_SUB } menu_lvl_t;
static menu_lvl_t s_level = LVL_HOME;
static int  s_sub_sel  = 0;
static int  s_active   = -1;
static bool s_sub_is_settings;

static lv_obj_t *s_sub_scr;
static lv_obj_t *s_sub_cards[8];
static lv_obj_t *s_sub_rows[8];

// ── 时间更新 ──────────────────────────────────────────────────────
static void update_time(void) {
    if (!s_time_label || !s_weekday_label) return;
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    static const char *wd[] = {"SUN","MON","TUE","WED","THU","FRI","SAT"};
    lv_label_set_text_fmt(s_time_label, "%02d:%02d", t.tm_hour, t.tm_min);
    lv_label_set_text(s_weekday_label, wd[t.tm_wday]);
}

static void update_battery(void) {
    if (!s_batt_label) return;
    int soc = bsp_battery_soc_est();
    if (soc < 0) lv_label_set_text(s_batt_label, "--%");   // 读不到(芯片/电压都无),如实显示
    else         lv_label_set_text_fmt(s_batt_label, "%d%%", soc);
}

// ── 首页构建 ──────────────────────────────────────────────────────
static void home_refresh(void) {
    update_time();
    update_battery();
    for (int i = 0; i < 2; i++) {
        ui_pixel_set_selected(s_cards[i], (int)s_home_sel == i, true);
    }
}

static void home_build(void) {
    if (s_home_scr) { lv_obj_delete(s_home_scr); s_home_scr = NULL; }

    // 深色背景
    s_home_scr = lv_obj_create(NULL);
    lv_obj_set_size(s_home_scr, 240, 320);
    lv_obj_set_style_bg_color(s_home_scr, lv_color_hex(0x0D1B2A), 0);
    lv_obj_set_style_bg_opa(s_home_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_home_scr, 0, 0);
    lv_obj_set_style_border_width(s_home_scr, 0, 0);
    lv_obj_clear_flag(s_home_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 顶栏(小字号 + 马卡龙配色):时间(左,薄荷绿) + 星期(时间旁,淡紫) + 电量(右,蜜桃)
    s_time_label = lv_label_create(s_home_scr);
    lv_obj_set_style_text_font(s_time_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_time_label, lv_color_hex(MC_MINT), 0);
    lv_obj_align(s_time_label, LV_ALIGN_TOP_LEFT, 10, 4);

    s_weekday_label = lv_label_create(s_home_scr);
    lv_obj_set_style_text_font(s_weekday_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_weekday_label, lv_color_hex(MC_LAV), 0);
    lv_obj_align(s_weekday_label, LV_ALIGN_TOP_LEFT, 60, 7);

    // 电量:百分比(右侧,蜜桃)
    s_batt_label = lv_label_create(s_home_scr);
    lv_obj_set_style_text_font(s_batt_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_batt_label, lv_color_hex(MC_PEACH), 0);
    lv_obj_align(s_batt_label, LV_ALIGN_TOP_RIGHT, -8, 4);

    // 头像(左侧,AI 科技感卡通机器人) + 名字 Wolf.Shi(右侧) + HomePage
    s_avatar = ui_pixel_avatar_create(s_home_scr, 20, 74);

    s_logo_label = lv_label_create(s_home_scr);
    lv_label_set_text(s_logo_label, "Wolf.Shi");
    lv_obj_set_style_text_font(s_logo_label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_logo_label, lv_color_hex(MC_CREAM), 0);
    lv_obj_align(s_logo_label, LV_ALIGN_TOP_RIGHT, -16, 76);

    s_homepage_label = lv_label_create(s_home_scr);
    lv_label_set_text(s_homepage_label, "www.wolfshi.ltd");
    lv_obj_set_style_text_font(s_homepage_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_homepage_label, lv_color_hex(MC_PINK), 0);
    lv_obj_align(s_homepage_label, LV_ALIGN_TOP_RIGHT, -16, 106);

    // 双卡片:GAMES(左下) / SETTINGS(右下),居中排列
    // 卡片 100x80,内容区(扣除 border4+pad7=22)有 58px 高,足够分隔图标和文字
    // GAMES - 左下
    s_cards[0] = ui_pixel_panel_create(s_home_scr, 20, 230, 100, 80, 0x1A3A5C);
    s_card_icons[0] = lv_label_create(s_cards[0]);
    lv_label_set_text(s_card_icons[0], LV_SYMBOL_PLAY);
    lv_obj_set_style_text_font(s_card_icons[0], &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_card_icons[0], lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_card_icons[0], LV_ALIGN_TOP_MID, 0, 2);
    s_card_rows[0] = lv_label_create(s_cards[0]);
    lv_label_set_text(s_card_rows[0], "GAMES");
    lv_obj_set_style_text_font(s_card_rows[0], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_card_rows[0], lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_card_rows[0], LV_ALIGN_BOTTOM_MID, 0, -2);

    // SETTINGS - 右下
    s_cards[1] = ui_pixel_panel_create(s_home_scr, 130, 230, 100, 80, 0x1A3A5C);
    s_card_icons[1] = lv_label_create(s_cards[1]);
    lv_label_set_text(s_card_icons[1], LV_SYMBOL_SETTINGS);
    lv_obj_set_style_text_font(s_card_icons[1], &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_card_icons[1], lv_color_hex(0x88CCFF), 0);
    lv_obj_align(s_card_icons[1], LV_ALIGN_TOP_MID, 0, 2);
    s_card_rows[1] = lv_label_create(s_cards[1]);
    lv_label_set_text(s_card_rows[1], "SETTING");
    lv_obj_set_style_text_font(s_card_rows[1], &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_card_rows[1], lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_card_rows[1], LV_ALIGN_BOTTOM_MID, 0, -2);

    home_refresh();
    lv_screen_load(s_home_scr);
}

// ── 二级菜单构建 ──────────────────────────────────────────────────
static const int *sub_list(int *count) {
    if (s_sub_is_settings) { *count = SETTINGS_COUNT; return SETTINGS_IDX; }
    else                   { *count = GAMES_COUNT;    return GAMES_IDX; }
}

static void sub_refresh(void) {
    int count;
    const int *idx = sub_list(&count);
    for (int i = 0; i < count; i++) {
        int d = idx[i];
        lv_label_set_text_fmt(s_sub_rows[i], "%s%s",
                              DEMOS[d].name, s_ok[d] ? "" : " [FAIL]");
        ui_pixel_set_selected(s_sub_cards[i], i == s_sub_sel, s_ok[d]);
    }
    // 光标跟随滚动:选中项不在可见区时自动滚动
    if (s_sub_cards[s_sub_sel]) {
        lv_obj_scroll_to_view(s_sub_cards[s_sub_sel], LV_ANIM_OFF);
    }
}

static void sub_build(void) {
    if (s_sub_scr) { lv_obj_delete(s_sub_scr); s_sub_scr = NULL; }
    for (int i = 0; i < 8; i++) { s_sub_cards[i] = NULL; s_sub_rows[i] = NULL; }

    const char *title = s_sub_is_settings ? "Settings" : "Games";
    s_sub_scr = lv_obj_create(NULL);
    lv_obj_set_size(s_sub_scr, 240, 320);
    lv_obj_set_style_bg_color(s_sub_scr, lv_color_hex(0x0D1B2A), 0);
    lv_obj_set_style_bg_opa(s_sub_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_sub_scr, 0, 0);
    lv_obj_set_style_border_width(s_sub_scr, 0, 0);
    // 允许纵向滚动(设置项超过屏幕高度时),隐藏滚动条
    lv_obj_set_scrollbar_mode(s_sub_scr, LV_SCROLLBAR_MODE_OFF);

    // 标题
    lv_obj_t *title_lbl = lv_label_create(s_sub_scr);
    lv_obj_set_style_text_font(title_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(title_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(title_lbl, title);
    lv_obj_align(title_lbl, LV_ALIGN_TOP_MID, 0, 10);

    int count;
    sub_list(&count);
    for (int i = 0; i < count; i++) {
        int x = 12;
        int y = 50 + i * 60;
        s_sub_cards[i] = ui_pixel_panel_create(s_sub_scr, x, y, 216, 50, 0x1A3A5C);
        s_sub_rows[i] = lv_label_create(s_sub_cards[i]);
        lv_obj_set_style_text_font(s_sub_rows[i], &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(s_sub_rows[i], lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(s_sub_rows[i]);
    }

    sub_refresh();
    lv_screen_load(s_sub_scr);
}

// ── 定时更新(时间/电量) ───────────────────────────────────────────
static esp_timer_handle_t s_update_timer;

static void update_timer_cb(void *arg) {
    (void)arg;
    if (!bsp_lvgl_lock(100)) return;
    if (s_level == LVL_HOME) {
        update_time();
        update_battery();
    }
    bsp_lvgl_unlock();
}

// ── 按键回调 ──────────────────────────────────────────────────────
static void on_key(bsp_btn_t btn, bsp_btn_ev_t ev, void *user) {
    (void)user;
    if (!bsp_lvgl_lock(500)) return;

    if (s_active >= 0) {
        // 演示页:长按 OK 返回首页
        if (btn == BSP_BTN_OK && ev == BSP_BTN_LONG) {
            DEMOS[s_active].exit();
            s_active = -1;
            s_level = LVL_HOME;
            home_build();
        } else {
            DEMOS[s_active].key(btn, ev);
        }
    } else if (s_level == LVL_SUB && btn == BSP_BTN_OK && ev == BSP_BTN_LONG) {
        // 二级菜单:长按 OK 返回首页
        s_level = LVL_HOME;
        home_build();
    } else if (ev == BSP_BTN_CLICK) {
        if (s_level == LVL_HOME) {
            // 首页导航:双卡片切换
            if (btn == BSP_BTN_UP || btn == BSP_BTN_DOWN) {
                s_home_sel = (home_sel_t)(!s_home_sel);
                home_refresh();
            } else if (btn == BSP_BTN_OK) {
                if (s_home_sel == HOME_GAMES) {
                    s_sub_is_settings = false;
                    s_sub_sel = 0;
                    s_level = LVL_SUB;
                    sub_build();
                } else {
                    s_sub_is_settings = true;
                    s_sub_sel = 0;
                    s_level = LVL_SUB;
                    sub_build();
                }
            }
        } else {
            // 二级菜单
            int count;
            const int *idx = sub_list(&count);
            if (btn == BSP_BTN_UP) {
                s_sub_sel = (s_sub_sel + count - 1) % count;
                sub_refresh();
            } else if (btn == BSP_BTN_DOWN) {
                s_sub_sel = (s_sub_sel + 1) % count;
                sub_refresh();
            } else if (btn == BSP_BTN_OK) {
                int d = idx[s_sub_sel];
                if (s_ok[d]) {
                    s_active = d;
                    lv_obj_delete(s_sub_scr);
                    s_sub_scr = NULL;
                    DEMOS[s_active].enter();
                }
            }
        }
    }
    bsp_lvgl_unlock();
}

void app_main(void) {
    ESP_LOGI(TAG, "Wolf.Shi 启动");

    bsp_i2c_init();
    bsp_i2c_scan();

    if (bsp_display_init() != ESP_OK || !bsp_lvgl_init()) {
        ESP_LOGE(TAG, "显示/LVGL 初始化失败");
        return;
    }
    bsp_display_backlight(100);

    s_ok[0] = true;
    s_ok[1] = (bsp_button_init(on_key, NULL) == ESP_OK);
    s_ok[2] = (bsp_audio_init() == ESP_OK);
    s_ok[3] = (bsp_battery_init() == ESP_OK);
    s_ok[4] = true;   // Shooter
    s_ok[5] = true;   // Set Time
    s_ok[6] = true;   // WiFi
    s_ok[7] = true;   // BT
    s_ok[8] = true;   // Niu Lai
    s_ok[9] = true;   // RetireCalc
    s_ok[10] = true;  // Breakout

    // 设默认时间(如无 RTC)
    {
        time_t t = time(NULL);
        if (t < 1700000000) {
            struct tm tm = {0};
            tm.tm_year = 124;  // 2024
            tm.tm_mon = 7;
            tm.tm_mday = 15;
            tm.tm_hour = 14;
            tm.tm_min = 0;
            time_t new_t = mktime(&tm);
            struct timeval tv = { new_t, 0 };
            settimeofday(&tv, NULL);
        }
    }

    if (bsp_lvgl_lock(1000)) { home_build(); bsp_lvgl_unlock(); }

    // WiFi/BT 改为延迟初始化:进入「WiFi/BT」状态页时才启动,避免开机抢占堆内存导致 LVGL 渲染失败
    // (见 demo_wifi_bt_enter() 中的 wifi_bt_init() 调用)

    // 定时更新时间/电量(每 2 秒)
    const esp_timer_create_args_t timer_args = {
        .callback = update_timer_cb,
        .name = "home_update",
    };
    esp_timer_create(&timer_args, &s_update_timer);
    esp_timer_start_periodic(s_update_timer, 2000000);  // 2s

    ESP_LOGI(TAG, "就绪:Display=%d Button=%d Audio=%d Battery=%d Shooter=%d SetTime=%d WiFi=%d BT=%d NiuLai=%d RetireCalc=%d Breakout=%d",
             s_ok[0], s_ok[1], s_ok[2], s_ok[3], s_ok[4], s_ok[5], s_ok[6], s_ok[7], s_ok[8], s_ok[9], s_ok[10]);
}
